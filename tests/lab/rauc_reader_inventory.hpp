#pragma once
#include "rauc_reader_source.hpp"
#include "rauc_install_policy.hpp"
#include "rauc_install_journal.hpp"
#include "rauc_health_plan_record.hpp"
#include "rauc_fixed_health_slots.hpp"
#include <algorithm>
#include <dirent.h>
#include <functional>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <vector>
#include <sys/file.h>

namespace sbk::edge::root_reader_inventory {
namespace source = root_reader_source;
namespace r = root_journal_readers;
namespace record = boot_effect_record;
namespace install = rauc_install_journal;
using namespace boot_effect_lab;
using Files = std::map<std::string,std::string>;
using FileIdentities = std::map<std::string,platform::FileNodeId>;
using Pending = std::function<void(const Json&)>;
enum class FormatSet { legacy, install_model, guarded_install, fallback_install };
struct Snapshot {
    std::vector<r::Observed> facts;
    std::string sha256;
    std::size_t entries{};
    std::optional<r::InstallFacts> install;
    std::optional<std::string> checkpoint_sha256;
    unsigned checkpoint_version{};
    std::uint32_t checkpoint_generation{};
    std::optional<std::string> health_checkpoint_sha256;
    std::uint64_t health_checkpoint_revision{};
    std::uint32_t latest_generation{};
    bool last_good_staging{};
    bool health_staging{};
};
static_assert(r::install_formats[0] == rauc_install_record::intent_format &&
              r::install_formats[1] == rauc_install_record::receipt_format &&
              r::install_formats[2] == rauc_disarm_record::intent_format &&
              r::install_formats[3] == rauc_disarm_record::receipt_format &&
              r::install_formats[4] == rauc_activation_record::intent_format &&
              r::install_formats[5] == rauc_activation_record::receipt_format &&
              r::install_formats[6] == rauc_last_good_record::format &&
              r::install_formats[7] == rauc_health_plan_record::format &&
              r::install_formats[8] == rauc_fallback_record::format);

inline rauc_health_plan_record::Plan plan_from_files(const Files& files, const std::string& operation,
                                                    FormatSet formats = FormatSet::guarded_install,
                                                    std::optional<rauc_record_publication::HealthCheckpointView> health = {}) {
    namespace plans = rauc_health_plan_record;
    const auto& bytes = files.at("health-plan-" + operation + ".json");
    const auto plan = plans::decode(bytes);
    need(plan && plan->expected.operation == operation && plans::encode(*plan) == bytes, "inventory health plan");
    const auto generation = plan->expected.generation;
    const auto installed = files.at(install::Leaf{generation, install::Kind::intent}.name());
    const auto installed_receipt = files.at(install::Leaf{generation, install::Kind::receipt}.name());
    const auto active = files.at(install::Leaf{generation, install::Kind::activation_intent}.name());
    const auto active_receipt = rauc_activation_record::decode_receipt(files.at(install::Leaf{generation, install::Kind::activation_receipt}.name()));
    need(active_receipt && active_receipt->outcome == rauc_activation_record::Readback::activated && rauc_activation_record::matches(active, *active_receipt) &&
         plans::bound(*plan, {installed, installed_receipt, active, files.at("healthy-" + operation + "-intent.json"), {}}), "inventory plan evidence");
    const bool anchored=health&&health->boundary.witnesses().contains("health-plan-"+operation+".json");
    if(anchored){
        need(health->boundary.witnesses().at("health-plan-"+operation+".json")==bytes&&
             plans::matches_completed(*plan,health->boundary.state().latest_good->value),"inventory checkpoint health plan");
    }
    if (plan->expected.revision > 1 && !anchored) {
        const auto& previous = files.at(install::Leaf{generation, install::Kind::last_good, plan->expected.revision - 1U}.name());
        const auto leaf = rauc_fallback_record::name(generation, plan->expected.boot);
        const auto& intent = files.at("healthy-" + operation + "-intent.json");
        if (formats == FormatSet::fallback_install && files.contains(leaf)) {
            const auto observation = rauc_fallback_record::decode(files.at(leaf));
            need(observation.has_value(), "inventory plan fallback observation");
            const auto reference = install::fallback_reference(*observation, [&](const std::string& name) { return files.at(name); });
            need(plans::follows(*plan, previous, intent, observation, reference.evidence()), "inventory plan fallback predecessor");
        } else { need(plans::follows(*plan, previous, intent), "inventory plan predecessor"); }
    }
    return *plan;
}
inline std::string compact(std::string boot) { need(record::uuid(boot),"inventory boot"); std::erase(boot,'-'); return boot; }
inline unsigned gc_version(const Json& value) {
    record::exact(value,{"format","version","files"}); const auto version=record::integer(value.at("version"),2);
    need(value.at("format")=="sbk.edge.native-health-gc" && (version==1 || version==2),"inventory GC version");
    const auto& files=value.at("files"); need(files.is_array() && !files.empty() && files.size()<=12,"inventory GC bounds");
    std::set<std::string> seen; bool outcome{};
    for (const auto& item:files) {
        record::exact(item,{"name","sha256","boot","operation"}); const auto name=item.at("name").get<std::string>(), boot=item.at("boot").get<std::string>();
        need(seen.insert(name).second && record::hex(item.at("sha256").get<std::string>(),64) && record::uuid(boot),"inventory GC entry");
        if (item.at("operation").is_null()) { need(name=="health-admission-"+compact(boot)+".json","inventory GC admission"); }
        else {
            const auto operation=item.at("operation").get<std::string>(); need(record::hex(operation,32),"inventory GC operation");
            const auto prefix="healthy-"+operation+'-'; const bool is_outcome=name==prefix+"outcome.json";
            need(name==prefix+"intent.json" || name==prefix+"receipt.json" || (version==2 && is_outcome),"inventory GC filename"); outcome=outcome||is_outcome;
        }
    }
    need(version!=2 || outcome,"inventory GC2 must contain outcome"); return static_cast<unsigned>(version);
}
inline bool checkpoint_sessions_pending(const Files& files) {
    namespace fixed=rauc_fixed_health_slots;
    struct Session {rauc_install_record::Intent installed;fixed::Payloads rows{};};
    std::map<std::string,rauc_install_record::Intent> installations;
    for(const auto& [name,bytes]:files){
        if(!name.starts_with("install-")||!name.ends_with("-intent.json")){continue;}
        const auto value=rauc_install_record::decode_intent(bytes);
        need(value&&installations.emplace(value->job,*value).second,"health checkpoint session installation");
    }
    std::map<std::string,Session> sessions;
    std::map<std::string,std::string> operations;
    for(const auto& [name,bytes]:files){
        if(fixed::role(name)!=fixed::Role::admission){continue;}
        const auto value=source::json(bytes);
        const auto proof=fixed::channel::decode_confirmation_response(value.at("admission").get<std::string>());
        need(proof&&proof->observation,"health checkpoint session admission");
        const auto found=installations.find(hs(proof->observation->binding.job));
        need(found!=installations.end(),"health checkpoint session job");
        const auto admitted=fixed::admission(bytes,found->second);
        need(name=="health-admission-"+admitted.boot+".json"&&sessions.emplace(admitted.boot,Session{found->second,{}}).second,
             "health checkpoint session boot");
        sessions.at(admitted.boot).rows[fixed::position(0,fixed::Role::admission)]=bytes;
    }
    for(const auto& [name,bytes]:files){
        if(fixed::role(name)!=fixed::Role::intent){continue;}
        const auto value=record::parse(bytes,record::Kind::intent);
        need(value&&value->at("version")==5,"health checkpoint session intent");
        const auto boot=fixed::compact_boot(*value),operation=value->at("operation").get<std::string>();
        need(sessions.contains(boot)&&operations.emplace(operation,boot).second,"health checkpoint session intent owner");
        auto& target=sessions.at(boot).rows[fixed::position(0,fixed::Role::intent)];
        need(target.empty(),"health checkpoint duplicate intent boot");target=bytes;
    }
    for(const auto& [name,bytes]:files){
        const auto kind=fixed::role(name);
        if(!kind||*kind==fixed::Role::admission||*kind==fixed::Role::intent||name.ends_with(".next")){continue;}
        std::string operation;
        if(*kind==fixed::Role::good){const auto value=rauc_last_good_record::decode(bytes);need(value.has_value(),"health checkpoint session last-good");operation=value->operation;}
        else{operation=name.substr(*kind==fixed::Role::plan?12U:8U,32);}
        need(operations.contains(operation),"health checkpoint orphan session role");
        auto& target=sessions.at(operations.at(operation)).rows[fixed::position(0,*kind)];
        need(target.empty(),"health checkpoint duplicate session role");target=bytes;
    }
    bool pending{};
    for(const auto& [boot,session]:sessions){
        (void)boot;(void)fixed::inspect(session.rows,session.installed);
        const auto row=[&](fixed::Role kind){return session.rows[fixed::position(0,kind)];};
        pending=pending||row(fixed::Role::intent).empty()||
            (row(fixed::Role::receipt).empty()&&row(fixed::Role::outcome).empty())||
            (!row(fixed::Role::receipt).empty()&&row(fixed::Role::good).empty());
    }
    return pending;
}
inline Snapshot classify(const Files& files,const Pending& pending={},FormatSet formats=FormatSet::legacy,
                         std::optional<rauc_record_publication::CheckpointView> checkpoint={},
                         std::optional<rauc_record_publication::HealthCheckpointView> health={},
                         install::State* rolling_state=nullptr) {
    need(files.size()<=256 && files.contains("owner.lock") && files.at("owner.lock").empty(),"inventory exact owner lock");
    need(!rolling_state||(formats==FormatSet::fallback_install&&health&&!checkpoint),"inventory rolling replay scope");
    Snapshot out; for (const auto id:r::formats) { out.facts.push_back({std::string(id),{}}); }
    const auto add=[&](std::size_t index,unsigned version) {
        auto& range=out.facts[index].present; if (!range) { range=r::Range{version,version}; }
        else { range->minimum=std::min(range->minimum,version); range->maximum=std::max(range->maximum,version); }
    };
    static const std::regex admission("health-admission-([0-9a-f]{32})\\.json");
    static const std::regex health_record("healthy-([0-9a-f]{32})-(intent|receipt|outcome)\\.json"), stage("healthy-([0-9a-f]{32})-outcome\\.next");
    static const std::regex legacy("(rauc|recovery)-([0-9a-f]{32})-(intent|receipt)\\.json");
    Json digest=Json::array();
    if(checkpoint){
        need(formats==FormatSet::fallback_install&&rauc_install_record::sha256(checkpoint->sha256),"inventory checkpoint reader floor");
        out.checkpoint_sha256=checkpoint->sha256;
        out.checkpoint_version=checkpoint->version;
        out.checkpoint_generation=checkpoint->generation;
        digest.push_back({{"lineage_checkpoint_sha256",*out.checkpoint_sha256}});
    }
    if(health){
        need(formats==FormatSet::fallback_install&&(!checkpoint||health->boundary.state().latest->intent.generation>checkpoint->generation),
             "inventory health checkpoint reader floor");
        for(const auto& [name,bytes]:health->boundary.witnesses()){
            need(files.contains(name)&&files.at(name)==bytes,"inventory health checkpoint witness changed");
        }
        out.health_checkpoint_sha256=health->boundary.sha256();out.health_checkpoint_revision=health->boundary.revision();
        digest.push_back({{"health_checkpoint_sha256",*out.health_checkpoint_sha256},{"revision",out.health_checkpoint_revision}});
    }
    bool health_pending{}, plans_present{}; unsigned health_stages{};
    const bool fallback = formats == FormatSet::fallback_install;
    const bool guarded = formats == FormatSet::guarded_install || fallback;
    install::HistoryIndex generations(guarded ? install::DisarmPolicy::required : install::DisarmPolicy::model_only,
        fallback ? install::FallbackPolicy::supported : install::FallbackPolicy::reject);
    for (const auto& [name,bytes]:files) {
        need(name.size()<=128 && bytes.size()<=4096,"inventory file bound"); digest.push_back(Json{{"name",name},{"sha256",record::sha(bytes)}});
        // The rolling publisher counts every non-witness entry for quota,
        // including names which carry no installation journal semantics.
        if(rolling_state&&!health->boundary.witnesses().contains(name)){generations.add(name);}
        if (name=="owner.lock") { continue; }
        if (name.starts_with("health-plan-")) {
            need(guarded && name.size() == 49, "inventory planned health mode");
            const auto operation = name.substr(12,32);
            need(record::hex(operation,32) && (name=="health-plan-"+operation+".json" || name=="health-plan-"+operation+".next"), "inventory plan filename");
            plans_present=true;
            if (name.ends_with(".next")) {
                need(!files.contains("health-plan-"+operation+".json") && files.contains("healthy-"+operation+"-intent.json"), "inventory plan staging");
                const auto intent=record::parse(files.at("healthy-"+operation+"-intent.json"),record::Kind::intent);
                need(intent && intent->at("version")==5 && !files.contains("healthy-"+operation+"-receipt.json") &&
                     !files.contains("healthy-"+operation+"-outcome.json"),"inventory ungranted plan stage");
                const auto plan=rauc_health_plan_record::decode(bytes);
                need(plan ? plan->expected.operation==operation && plan->expected.health_intent_sha256==record::sha(files.at("healthy-"+operation+"-intent.json")) :
                            Json::parse(bytes,nullptr,false).is_discarded(), "inventory plan stage format");
                ++health_stages; health_pending=true;
            } else { (void)plan_from_files(files,operation,formats,health); }
            continue;
        }
        if (guarded && name.starts_with("healthy-") && name.ends_with(".next") && !std::regex_match(name,stage)) {
            const auto operation=name.substr(8,32), prefix="healthy-"+operation+'-';
            need(record::hex(operation,32) && (name==prefix+"intent.next" || name==prefix+"receipt.next"),"inventory scoped staging name");
            const bool is_intent=name==prefix+"intent.next";
            need(!files.contains(prefix+(is_intent?"intent.json":"receipt.json")) && !files.contains(prefix+"outcome.json"),"inventory scoped staging conflict");
            const auto decoded=record::parse(bytes,is_intent?record::Kind::intent:record::Kind::receipt);
            need(decoded ? decoded->at("version")==5 && decoded->at("operation")==operation : Json::parse(bytes,nullptr,false).is_discarded(),"inventory scoped stage protocol");
            if (is_intent) { need(!files.contains("health-plan-"+operation+".json") && !files.contains("health-plan-"+operation+".next"),"intent stage precedes plan"); }
            else {
                const auto plan=plan_from_files(files,operation,formats,health);
                need(rauc_health_plan_record::expected_receipt(files.at(prefix+"intent.json")).starts_with(bytes),"receipt stage binding");
                (void)plan;
            }
            ++health_stages; health_pending=true; add(is_intent?1U:2U,5); continue;
        }
        if (name.starts_with("fallback-")) {
            need(fallback, "inventory fallback observation requires explicit reader");
            if(!rolling_state&&(!health||!health->boundary.witnesses().contains(name))){generations.add(name);} continue;
        }
        if (name.starts_with("install-") || name.starts_with("disarm-") || name.starts_with("activation-") || name.starts_with("last-good-")) {
            need(formats!=FormatSet::legacy,"inventory install generation requires explicit reader");
            if(!rolling_state&&(!health||!health->boundary.witnesses().contains(name))){generations.add(name);}
            continue;
        }
        if (name=="signed-install-receipt.json") {
            const auto receipt=rauc_install_lab::receipt(bytes); need(receipt.has_value(),"inventory signed receipt"); add(5,receipt->at("version").get<unsigned>()); continue;
        }
        if (name=="health-gc.json" || name=="health-gc.next.json") {
            need(!(files.contains("health-gc.json") && files.contains("health-gc.next.json")),"inventory conflicting GC");
            add(3,gc_version(source::json(bytes))); continue; // Unknown partial GC origin is not absence.
        }
        std::smatch match;
        if (std::regex_match(name,match,admission)) {
            const auto value=source::json(bytes); record::exact(value,{"format","version","native_sha256","admission"});
            need(value.at("format")==std::string(r::formats[0]) && record::integer(value.at("version"),1)==1 && record::hex(value.at("native_sha256").get<std::string>(),64),"inventory admission");
            const auto raw=value.at("admission").get<std::string>(); const auto decoded=update::development::decode_confirmation_response(raw);
            need(decoded && decoded->method==update::development::ConfirmationMethod::inspect && decoded->observation && decoded->observation->phase==update::BackendPhase::trial &&
                update::development::encode_confirmation_response(*decoded)==raw && hs(decoded->observation->binding.boot)==match[1].str(),"inventory admission binding");
            add(0,1); continue;
        }
        if (std::regex_match(name,match,stage)) {
            const auto prefix="healthy-"+match[1].str()+'-';
            need(pending && files.contains(prefix+"intent.json") && !files.contains(prefix+"receipt.json") && !files.contains(prefix+"outcome.json") &&
                !files.contains("health-gc.json") && !files.contains("health-gc.next.json"),"inventory staging authority");
            const auto intent=record::parse(files.at(prefix+"intent.json"),record::Kind::intent);
            if (guarded && intent && intent->at("version")==5) {
                const auto decoded=record::parse(bytes,record::Kind::no_effect);
            const auto plan=files.contains("health-plan-"+match[1].str()+".json") ? std::optional(plan_from_files(files,match[1].str(),formats,health)) : std::nullopt;
                need(decoded ? rauc_health_plan_record::matches_no_effect(files.at(prefix+"intent.json"),plan,*decoded) : Json::parse(bytes,nullptr,false).is_discarded(),"planned outcome staging");
                ++health_stages; health_pending=true; add(4,2); continue;
            }
            need(intent && intent->at("version")==4 && intent->at("operation")==match[1].str(),"inventory staging intent");
            const auto complete=Json::parse(bytes,nullptr,false);
            if (!complete.is_discarded()) {
                const auto outcome=record::parse(bytes,record::Kind::no_effect);
                need(outcome && record::same_no_effect(files.at(prefix+"intent.json"),*outcome),"inventory unknown complete staging");
            }
            pending(*intent); add(4,1); continue; // Owner proves same native images/boot/admission/preimage before recovery.
        }
        const bool healthy=std::regex_match(name,match,health_record);
        const auto kind=name.ends_with("-outcome.json") ? record::Kind::no_effect : name.ends_with("-intent.json") ? record::Kind::intent : record::Kind::receipt;
        const auto value=record::parse(bytes,kind); need(value.has_value(),"inventory record decode");
        if (healthy) { need((value->at("version")== (kind==record::Kind::no_effect ? 1 : 4) ||
                            (guarded && value->at("version")== (kind==record::Kind::no_effect ? 2 : 5))) && value->at("operation")==match[1].str(),"inventory health binding"); }
        else { need(std::regex_match(name,match,legacy) && value->at("version")!=4 && value->at("operation")==match[2].str(),"inventory unknown filename"); }
        add(kind==record::Kind::intent ? 1U : kind==record::Kind::receipt ? 2U : 4U,value->at("version").get<unsigned>());
    }
    if (formats!=FormatSet::legacy) {
        const auto read=[&](const std::string& name) -> const std::string& { return files.at(name); };
        auto history=health?generations.verify_after_health_checkpoint(health->boundary,read):
            checkpoint?generations.verify_after_checkpoint(checkpoint->boundary,read):generations.verify(read);
        auto& facts=out.install.emplace();
        facts.guarded=guarded;
        if (std::any_of(files.begin(),files.end(),[](const auto& entry) { return entry.first.starts_with("fallback-"); })) { facts.present[8]=r::Range{1,1}; }
        if (history.latest) {
            out.latest_generation=history.latest->intent.generation;
            facts.present[0]=r::Range{1,1};
            facts.pending=!history.latest->receipt || (guarded && !history.latest_good);
        }
        if (history.has_receipts()) { facts.present[1]=r::Range{1,1}; }
        if (history.latest_disarm) {
            facts.present[2]=r::Range{1,1};
            if (history.latest || history.latest_disarm->receipt) { facts.present[3]=r::Range{1,1}; }
            const auto disarm_generation=history.latest_disarm->intent.generation;
            facts.pending=facts.pending || disarm_generation>out.latest_generation;
            out.latest_generation=disarm_generation;
        }
        if (history.activation_present) { facts.present[4]=r::Range{history.activation_min_version,history.activation_max_version}; }
        if(history.staging&&history.staging->kind==install::Kind::activation_intent){
            const auto& raw=files.at(history.staging->name(true));const auto intent=rauc_activation_record::decode_intent(raw);
            if(intent){
                need(history.latest&&history.latest->receipt&&rauc_activation_record::bound(*intent,history.latest->bytes,
                    files.at(install::Leaf{intent->generation,install::Kind::receipt}.name())),"inventory activation draft binding");
                auto& range=facts.present[4];if(range){range->minimum=std::min(range->minimum,intent->version);range->maximum=std::max(range->maximum,intent->version);}
                else{range=r::Range{intent->version,intent->version};}
            }else{need(Json::parse(raw,nullptr,false).is_discarded(),"inventory complete unknown activation draft");}
        }
        if (history.activation_receipt_present) { facts.present[5]=r::Range{1,1}; }
        if (history.latest_activation) {
            facts.pending=facts.pending || !history.latest_good;
        }
        if (history.good_present) { facts.present[6]=r::Range{1,1}; }
        if (plans_present) { facts.present[7]=r::Range{1,1}; }
        for (const auto& [name,bytes]:files) {
            if (!name.starts_with("healthy-") || !name.ends_with("-intent.json")) { continue; }
            const auto intent=record::parse(bytes,record::Kind::intent);
            if (!intent || intent->at("version")!=5) { continue; }
            const auto operation=intent->at("operation").get<std::string>(), prefix="healthy-"+operation+'-';
            const auto plan=files.contains("health-plan-"+operation+".json") ? std::optional(plan_from_files(files,operation,formats,health)) : std::nullopt;
            const bool receipt=files.contains(prefix+"receipt.json"), outcome=files.contains(prefix+"outcome.json");
            need(!(receipt && outcome),"planned health terminal conflict");
            if (outcome) {
                const auto done=record::parse(files.at(prefix+"outcome.json"),record::Kind::no_effect);
                need(done && rauc_health_plan_record::matches_no_effect(bytes,plan,*done),"planned health outcome binding");
            } else if (receipt) {
                need(plan && record::sha(files.at(prefix+"receipt.json"))==plan->expected.health_receipt_sha256,"planned receipt exact bytes");
                const auto proof_name=install::Leaf{plan->expected.generation,install::Kind::last_good,plan->expected.revision}.name();
                if (!files.contains(proof_name)) { health_pending=true; }
                else {
                    const auto proof=rauc_last_good_record::decode(files.at(proof_name));
                    need(proof && rauc_health_plan_record::matches_completed(*plan,*proof),"planned last-good binding");
                }
            } else { health_pending=true; }
        }
        need(health_stages+(history.staging?1U:0U)<=1,"one serial health/install staging transaction");
        const bool sessions_pending=health&&checkpoint_sessions_pending(files);
        facts.pending=facts.pending||health_pending||history.fallback_pending||sessions_pending;
        facts.staging=history.staging.has_value()||health_stages>0;
        out.last_good_staging=history.staging && history.staging->kind==install::Kind::last_good;
        out.health_staging=health_stages>0;
        if(rolling_state){*rolling_state=std::move(history);}
    }
    out.entries=files.size(); out.sha256=record::sha(digest.dump()); return out;
}
inline Files capture_files(int directory,int lease,unsigned uid=0,unsigned gid=0,FileIdentities* identities=nullptr) {
    const auto root=source::stat(directory), held=source::stat(lease); struct stat named{};
    need(S_ISDIR(root.st_mode) && root.st_uid==uid && root.st_gid==gid && (root.st_mode&07777)==0700 &&
        !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW) && source::same(held,named) && S_ISREG(held.st_mode) &&
        held.st_uid==uid && held.st_gid==gid && held.st_nlink==1 && (held.st_mode&07777)==0600 && !::flock(lease,LOCK_EX|LOCK_NB),"inventory owner lease");
    const int scan=::openat(directory,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC); need(scan>=0,"inventory directory");
    struct Close { void operator()(DIR* dir) const { (void)::closedir(dir); } };
    std::unique_ptr<DIR,Close> entries(::fdopendir(scan)); if (!entries) { (void)::close(scan); need(false,"inventory directory stream"); }
    Files files;
    for (;;) {
        errno=0; const auto* entry=::readdir(entries.get()); if (!entry) { need(errno==0,"inventory directory read"); break; }
        const std::string name(entry->d_name); if (name=="." || name=="..") { continue; }
        need(files.size()<256 && name.size()<=128 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.")==name.npos,"inventory bounded filename");
        const auto file=source::open_file(directory,name.c_str()); const auto before=source::stat(file.get());
        need(S_ISREG(before.st_mode) && before.st_uid==uid && before.st_gid==gid && before.st_nlink==1 && (before.st_mode&07777)==0600 &&
            before.st_size>=0 && before.st_size<=4096,"inventory protected file");
        std::string bytes(static_cast<std::size_t>(before.st_size),'\0');
        need(source::read_at(file.get(),0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()}) && source::same(before,source::stat(file.get())) &&
            !::fstatat(directory,name.c_str(),&named,AT_SYMLINK_NOFOLLOW) && source::same(before,named),"inventory file changed");
        need(files.emplace(name,std::move(bytes)).second,"inventory duplicate filename");
        if(identities){need(identities->emplace(name,platform::FileNodeId{static_cast<std::uint64_t>(before.st_dev),
            static_cast<std::uint64_t>(before.st_ino)}).second,"inventory duplicate file identity name");}
    }
    return files;
}
inline Snapshot capture(int directory,int lease,const Pending& pending={},unsigned uid=0,unsigned gid=0,FormatSet formats=FormatSet::legacy,
                        rauc_record_publication::Publisher* publication=nullptr) {
    auto files=capture_files(directory,lease,uid,gid);
    if(publication&&publication->logical_storage()){
        publication->check_owner(directory,lease,uid,gid);
        for(auto& [name,bytes]:publication->logical_records()){
            need(files.size()<256&&files.emplace(name,std::move(bytes)).second,"inventory duplicate logical record");
        }
    }
    return classify(files,pending,formats,publication?publication->committed_checkpoint():std::nullopt,
                    publication?publication->committed_health_checkpoint():std::nullopt);
}
} // namespace sbk::edge::root_reader_inventory
