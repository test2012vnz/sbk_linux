#pragma once

#include "rauc_install_journal.hpp"
#include "rauc_install_nor.hpp"
#include "rauc_health_plan_journal.hpp"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::rauc_generation_source {
namespace install = rauc_install_record;
namespace activation = rauc_activation_record;
namespace journal = rauc_install_journal;
namespace record = boot_effect_record;
namespace slots = rauc_install_support;
using namespace boot_effect_lab;

struct View {
    install::Intent installed;
    std::string install_sha256, receipt_sha256, activation_sha256, activation_operation;
    std::optional<rauc_fallback_record::Record> fallback_observation{};
    bool recovery_only{};
    bool preconfirm_fallback{};
    bool source_fallback_readback{};

    bool promotes_source() const { return fallback_observation.has_value() || preconfirm_fallback; }
    bool proves_source_fallback(install::Slot running) const {
        return running == installed.source && (promotes_source() || source_fallback_readback);
    }
    bool historical_target_terminal(const rauc_health_plan_record::Plan& plan,
                                    const rauc_health_plan_record::Observation& actual) const {
        const auto& expected=plan.expected;
        if (!proves_source_fallback(actual.running) || expected.running!=installed.target ||
            expected.boot==actual.boot || expected.generation!=installed.generation ||
            expected.install_sha256!=install_sha256 || expected.activation_sha256!=activation_sha256) { return false; }
        const auto result=rauc_health_plan_record::classify(plan,actual,true);
        return result==rauc_health_plan_record::Readback::historical_confirmed ||
               result==rauc_health_plan_record::Readback::no_effect;
    }

    std::array<std::string, 2> images() const {
        return installed.source == install::Slot::a ? std::array{installed.source_sha256, installed.candidate_sha256} :
                                                    std::array{installed.candidate_sha256, installed.source_sha256};
    }
    Json binding() const {
        need(!recovery_only,"generation must finish historical recovery before admission");
        Json value{{"generation", installed.generation}, {"job", installed.job}, {"release_sha256", installed.release_sha256},
                {"source_slot", install::slot_name(installed.source)}, {"target_slot", install::slot_name(installed.target)},
                {"install_sha256", install_sha256}, {"receipt_sha256", receipt_sha256}, {"activation_sha256", activation_sha256},
                {"activation_operation", activation_operation}};
        if (fallback_observation) { value["fallback_observation_sha256"]=record::sha(rauc_fallback_record::encode(*fallback_observation)); }
        return value;
    }
};

inline View bind(const journal::Entry& installed, const journal::ActivationEntry& active) {
    need(installed.receipt && active.receipt && !installed.receipt->recovered &&
         install::decode_intent(installed.bytes) == installed.intent && activation::decode_intent(active.bytes) == active.intent &&
         installed.receipt->outcome == install::Readback::installed &&
         active.receipt->outcome == activation::Readback::activated &&
         activation::bound(active.intent, installed.bytes, install::encode_receipt(*installed.receipt)) &&
         activation::matches(active.bytes, *active.receipt), "generation health requires installed and activated readback");
    return {installed.intent, record::sha(installed.bytes), record::sha(install::encode_receipt(*installed.receipt)), record::sha(active.bytes), active.intent.operation};
}

inline bool matches_markers(const View& view, const Map& state) {
    const auto matches = [&](const char* key, const std::string& expected) {
        const auto item = state.find(key);
        return item != state.end() && item->second == expected;
    };
    return matches("SBK_TRIAL_GENERATION", std::to_string(view.installed.generation)) &&
           matches("SBK_TRIAL_OP", view.activation_operation) && matches("SBK_TRIAL_BOOT", view.installed.boot);
}

inline bool health_binding(const View& view, const Json& receipt, std::string_view boot, install::Slot running,
                            record::Kind kind = record::Kind::receipt) {
    try {
        const auto parsed = record::parse(receipt.dump(), kind);
        if (!parsed || parsed->at("version") < 4 || parsed->at("boot") != boot ||
            parsed->at("action") != (running == install::Slot::a ? "rauc-healthy-A" : "rauc-healthy-B")) { return false; }
        const auto admission = update::development::decode_confirmation_response(parsed->at("context").at("admission").get<std::string>());
        if (!admission || !admission->observation) { return false; }
        const auto& binding = admission->observation->binding;
        auto compact = std::string(boot);
        std::erase(compact, '-');
        const auto index = running == install::Slot::a ? 0U : 1U;
        return hs(binding.job) == view.installed.job && hs(binding.boot) == compact &&
            binding.slot == install::slot_name(running) && hs(binding.release) == view.images()[index];
    } catch (...) { return false; }
}

inline std::string read(int directory, const std::string& name, unsigned uid, unsigned gid) {
    namespace fs = root_reader_source;
    const auto file = fs::open_file(directory,name.c_str()); const auto before = fs::stat(file.get()); struct stat named{};
    need(S_ISREG(before.st_mode) && before.st_uid==uid && before.st_gid==gid && before.st_nlink==1 &&
         (before.st_mode&07777)==0600 && before.st_size>0 && before.st_size<=4096,"generation protected record");
    std::string bytes(static_cast<std::size_t>(before.st_size),'\0');
    need(fs::read_at(file.get(),0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()}) &&
         fs::same(before,fs::stat(file.get())) && !::fstatat(directory,name.c_str(),&named,AT_SYMLINK_NOFOLLOW) &&
         fs::same(before,named),"generation record changed");
    return bytes;
}

// Component capture from an owned measurement. NativeSource supplies live boot,
// native device scope and actual NOR; this helper alone grants no authority.
inline View capture_sector(int directory, int lease, std::string_view boot, install::Slot running,
                           std::string_view sector, unsigned uid=0, unsigned gid=0,
                           std::shared_ptr<rauc_record_publication::Publisher> publication={}) {
    need(record::uuid(boot) && install::valid_slot(running) && sector.size()==SBK_LAB_ERASE_BYTES,"generation measurement scope");
    const journal::Journal owner(directory, lease, journal::DisarmPolicy::required, uid, gid, {}, journal::FallbackPolicy::supported,publication);
    const auto history = owner.snapshot();
    const auto& installed = history.latest;
    const auto& active = history.latest_activation;
    const auto& last_good = history.latest_good;
    need(installed && active && boot != installed->intent.boot, "generation health requires a new boot");
    auto view = bind(*installed, *active);
    const slots::SlotRoles original{view.installed.source};
    const auto state = variables(sector);
    const auto mapped=publication?publication->logical_records():rauc_record_publication::Records{};
    const auto raw=[&](const std::string& leaf){
        const auto found=mapped.find(leaf);
        return found==mapped.end()?read(directory,leaf,uid,gid):found->second;
    };
    const auto exists=[&](const std::string& leaf){
        struct stat named{};
        const bool physical=!::fstatat(directory,leaf.c_str(),&named,AT_SYMLINK_NOFOLLOW);
        need(physical||errno==ENOENT,"generation journal lookup");
        const bool logical=mapped.contains(leaf);
        need(!physical||!logical,"generation journal duplicate record");
        return physical||logical;
    };
    const auto observation_name=rauc_fallback_record::name(view.installed.generation,boot);
    if (exists(observation_name)) {
        const auto value=rauc_fallback_record::decode(raw(observation_name));
        need(value && value->boot==boot && value->running==running && value->generation==view.installed.generation &&
             rauc_fallback_record::encode(*value)==raw(observation_name),"generation immutable observation binding");
        const auto health=publication?publication->committed_health_checkpoint():std::nullopt;
        const bool anchored=health&&health->boundary.witnesses().contains(observation_name);
        if(anchored){
            const auto& completed=health->boundary.state().latest_good->value;
            need(health->boundary.witnesses().at(observation_name)==raw(observation_name)&&completed.boot==value->boot&&
                 completed.running==value->running&&completed.previous_sha256==value->previous_sha256,
                 "generation checkpoint observation references");
        }else{
            const auto reference=journal::fallback_reference(*value,raw);
            need(rauc_fallback_record::bound(*value,reference.evidence()),"generation observation references");
        }
        view.fallback_observation=*value;
    } else {
        if (last_good && last_good->value.running!=running) {
            const auto prefix="healthy-"+last_good->value.operation+'-';
            const auto receipt=raw(journal::Leaf{view.installed.generation,journal::Kind::receipt}.name());
            const auto intent=raw(prefix+"intent.json"), health_receipt=raw(prefix+"receipt.json");
            view.fallback_observation=rauc_install_nor::observe_fallback(
                {last_good->bytes,{installed->bytes,receipt,active->bytes,intent,health_receipt}},sector,std::string(boot),running);
        }
    }
    if (view.fallback_observation && view.fallback_observation->before.sector_sha256==record::sha(sector)) { return view; }
    if (state.contains("SBK_HEALTH_OP") && record::hex(state.at("SBK_HEALTH_OP"),32)) {
        const auto leaf = rauc_health_plan_journal::name(state.at("SBK_HEALTH_OP"));
        if (exists(leaf)) {
            const auto parsed=rauc_health_plan_record::decode(raw(leaf));
            need(parsed.has_value(),"generation health plan decode");
            if (parsed->expected.generation==view.installed.generation) {
                const auto plan=rauc_health_plan_journal::Journal(directory,lease,uid,gid,{},journal::FallbackPolicy::supported,
                    publication.get()).load(state.at("SBK_HEALTH_OP"));
                need(plan.has_value(),"generation health plan binding");
                const auto images=view.images(); const auto index=plan->expected.running==install::Slot::a?0U:1U;
                rauc_health_plan_record::Observation actual{std::string(boot),running,images[index],images[1U-index],
                    rauc_install_nor::health_preimage_stamp(sector,{plan->expected.running}),{}};
                try { actual.confirmed=rauc_install_nor::stamp(sector,{plan->expected.running}); } catch (const std::runtime_error&) {}
                if (state.contains("SBK_HEALTH_OP")) { actual.marker_operation=state.at("SBK_HEALTH_OP"); }
                if (state.contains("SBK_HEALTH_BOOT")) { actual.marker_boot=state.at("SBK_HEALTH_BOOT"); }
                actual.historical_confirmed=rauc_install_nor::historical_health_stamp(*plan,sector,boot,running);
                const auto result=rauc_health_plan_record::classify(*plan,actual,true);
                if (view.fallback_observation) {
                    need(result==rauc_health_plan_record::Readback::confirmed && plan->expected.boot==boot &&
                         plan->expected.running==running,"generation observation after-effect readback");
                    return view;
                }
                if (result!=rauc_health_plan_record::Readback::unresolved) {
                    view.recovery_only=result==rauc_health_plan_record::Readback::historical_confirmed ||
                        (last_good && last_good->value.running!=running);
                    if (running==view.installed.source) {
                        // Resume source health from its durable exhausted-trial preimage, or
                        // recover the earlier target confirmation before observing fallback.
                        view.source_fallback_readback=result==rauc_health_plan_record::Readback::historical_confirmed ||
                            (result==rauc_health_plan_record::Readback::confirmed &&
                             activation::classify(active->intent,boot,running,plan->before)==activation::Readback::activated);
                    }
                    return view;
                }
            }
        }
    }
    need(!view.fallback_observation,"generation fallback changed without its prepared health readback");
    if (last_good && last_good->value.running==running) {
        const auto current = rauc_install_nor::stamp(sector, {running});
        if (rauc_last_good_record::matches_boot(last_good->value, boot, running, current)) { return view; }
    }
    const auto active_order = std::string(original.target().name) + ' ' + original.source().name;
    const auto observed = state.at("BOOT_ORDER") == active_order ? rauc_install_nor::activation_stamp(sector, original) :
                                                                 rauc_install_nor::stamp(sector, original);
    const auto outcome = activation::observe(active->bytes, boot, running, observed, true, true);
    need(!outcome || outcome->outcome == activation::Readback::activated, "generation health activation contradicted");
    // The activated candidate exhausted its trial without ever becoming good.
    // classify() already pins its exact markers/stable NOR and proves that the
    // original source consumed a boot attempt. This is not a previous health
    // receipt and must not fabricate a post-confirm fallback observation.
    if (outcome && !last_good && running == view.installed.source &&
        state.at("BOOT_ORDER") == active_order && observed.target_attempts == 0 && matches_markers(view, state)) {
        view.preconfirm_fallback = true;
    }
    if (!outcome) {
        // Same-boot restart after the health writer has already changed NOR.
        // The Owner separately compares native_digest and exact admission.
        need(state.contains("SBK_HEALTH_OP") && state.contains("SBK_HEALTH_BOOT") && state.at("SBK_HEALTH_BOOT") == boot &&
             matches_markers(view, state), "generation health boot lineage");
        const auto prefix = "healthy-" + state.at("SBK_HEALTH_OP") + '-';
        const bool has_receipt=exists(prefix+"receipt.json");
        const auto kind = has_receipt ? record::Kind::receipt : record::Kind::intent;
        const auto evidence = record::parse(raw(prefix + (has_receipt ? "receipt.json" : "intent.json")),kind);
        need(evidence && health_binding(view, *evidence, boot, running, kind) && evidence->at("after") == record::sha(sector),
             "generation health resume readback");
    }
    return view;
}

inline View capture(int directory, int lease, std::string_view boot, install::Slot running,
                    std::shared_ptr<rauc_record_publication::Publisher> publication={}) {
    return capture_sector(directory,lease,boot,running,environment(),0,0,std::move(publication));
}
}  // namespace sbk::edge::rauc_generation_source
