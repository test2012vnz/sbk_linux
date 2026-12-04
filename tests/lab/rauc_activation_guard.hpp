#pragma once

#include "rauc_install_guard.hpp"
#include "rauc_reader_inventory.hpp"
#include "rauc_activation_recovery.hpp"
#include <sbk_edge/update/config_branch_activation.hpp>
#include <algorithm>
#include <limits>
#include <memory>

namespace sbk::edge::rauc_activation_guard {
using namespace boot_effect_lab;
namespace activation = rauc_activation_record;
namespace install = rauc_install_record;
namespace journal = rauc_install_journal;
namespace guard = rauc_install_guard;
namespace nor = rauc_install_nor;
namespace slots = rauc_install_support;
namespace readers = root_journal_readers;
namespace inventory = root_reader_inventory;
namespace source = root_reader_source;
namespace recovery = rauc_activation_recovery;
struct ConfigGateOptions {
    bool required{};
    update::ConfigBranchActivationGate* gate{};
    unsigned protocol{readers::activation_protocol}; // Explicit W build still requires actual image floor2.
    int dispatch_directory{-1},dispatch_lease{-1};
};
inline std::string logical_slot(const platform::linux::NorBootPolicy& policy,std::string_view bootname) {
    const auto slot=std::find_if(policy.slots.begin(),policy.slots.end(),[&](const auto& value){return value.bootname==bootname;});
    need(slot!=policy.slots.end(),"config activation logical slot binding");return slot->id;
}

inline Map expected_state(const install::Intent& installed, std::string_view operation, const Map& before) {
    need(install::valid(installed) && install::record::hex(operation, 32), "activation identity");
    const slots::SlotRoles roles{installed.source};
    need(slots::target_disabled(before, roles), "activation disabled candidate and live source required");
    auto after = before;
    after.at("BOOT_ORDER") = std::string(roles.target().name) + ' ' + roles.source().name;
    after.at(roles.target().counter) = std::to_string(activation::trial_attempts);
    after["SBK_TRIAL_GENERATION"] = std::to_string(installed.generation);
    after["SBK_TRIAL_OP"] = operation;
    after["SBK_TRIAL_BOOT"] = installed.boot;
    return after;
}

inline std::string script(const install::Intent& installed, std::string_view operation) {
    const slots::SlotRoles roles{installed.source};
    need(install::valid(installed) && install::record::hex(operation, 32), "activation script identity");
    return "BOOT_ORDER " + std::string(roles.target().name) + ' ' + roles.source().name + '\n' +
           roles.target().counter + ' ' + std::to_string(activation::trial_attempts) + '\n' +
           "SBK_TRIAL_GENERATION " + std::to_string(installed.generation) + '\n' +
           "SBK_TRIAL_OP " + std::string(operation) + '\n' + "SBK_TRIAL_BOOT " + installed.boot + '\n';
}

inline std::string proposal(const install::Intent& installed, std::string_view operation, std::string_view before,
                            std::string_view proposed_environment) {
    need(before.size() == SBK_LAB_ERASE_BYTES && proposed_environment.size() == SBK_LAB_ENV_BYTES &&
         variables(proposed_environment) == expected_state(installed, operation, variables(before)), "activation proposal scope");
    std::string result(before);
    result.replace(0, SBK_LAB_ENV_BYTES, proposed_environment);
    return result;
}

inline void inspect_boot(int directory,int lease,const platform::linux::NorBootPolicy& policy,ConfigGateOptions config={});
inline void activate(int directory, int lease, const platform::linux::NorBootPolicy& policy,ConfigGateOptions config = {}) {
    need(config.required==(config.gate!=nullptr),"config activation requires an explicit live provider");
    const bool reserved_dispatch=config.dispatch_directory>=0&&config.dispatch_lease>=0;
    need((config.dispatch_directory>=0)==(config.dispatch_lease>=0)&&(!config.required||reserved_dispatch),"COW dispatch capacity root required");
    need(config.protocol==1||config.protocol==2,"activation writer protocol");
    rauc_effect_peer::lab_image();
    need(::geteuid() == 0 && ::getegid() == 0, "activation Root only");
    const journal::Journal owner(directory, lease, journal::DisarmPolicy::required,0,0,{},journal::FallbackPolicy::supported);
    const auto history = owner.snapshot();
    const auto& latest = history.latest;
    need(latest && latest->receipt && !latest->receipt->recovered && latest->receipt->outcome == install::Readback::installed,
         "activation requires verified installed generation");
    const auto& installed = latest->intent;
    const auto boot=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
    if(history.latest_activation&&boot!=history.latest_activation->intent.boot){inspect_boot(directory,lease,policy,config);return;}
    const slots::SlotRoles roles{installed.source};
    Clock clock;
    const auto check_devices = [&] {
        const auto observed = platform::linux::capture_linux_nor_boot(policy, window(clock));
        need(observed.boot && guard::boot_matches(observed.boot->facts(), roles, installed.boot) &&
             slots::matches_root(observed.boot->facts(), policy, roles, slots::identity(roles.source()), slots::identity(roles.target())),
             "activation native source and target scope");
    };
    check_devices();
    const auto before = environment();
    need(slots::device_hash(roles.source().device, installed.image_bytes) == installed.source_sha256 &&
         slots::device_hash(roles.target().device, installed.image_bytes) == installed.candidate_sha256,
         "activation installed images or NOR changed");
    const auto order=variables(before).at("BOOT_ORDER");
    const auto observed=order==std::string(roles.target().name)+' '+roles.source().name?nor::activation_stamp(before,roles):nor::stamp(before,roles);
    auto decision=recovery::choose(history,owner.activation_draft(),boot,installed.source,observed);
    if(decision.action==recovery::Action::observe){inspect_boot(directory,lease,policy,config);return;}
    if(decision.action==recovery::Action::discard_partial){
        owner.abandon_partial_activation(boot,installed.source,observed,decision.draft_sha256);
        std::cout<<Json{{"event","uboot_activation_draft_abandoned"},{"sha256",decision.draft_sha256},{"effect_dispatches",0}}.dump()<<'\n'<<std::flush;
        decision={recovery::Action::fresh,{}, {}};
    }
    const auto protocol=decision.intent?decision.intent->version:config.protocol;
    need(!config.required||protocol==2,"COW activation requires dispatch protocol2");
    need(!reserved_dispatch||protocol==2,"dispatch capacity requires protocol2");
    auto source_root = source::readonly_slot(roles.current_index());
    auto target_root = source::readonly_slot(1U - roles.current_index());
    const source::FileView current(source_root.get(), 0, 0), candidate(target_root.get(), 0, 0);
    need(!reserved_dispatch||(current.dispatch_capacity_supported()&&candidate.dispatch_capacity_supported()),"activation capacity-aware backend pair required");
    const auto facts = inventory::capture(directory, lease, {}, 0, 0, inventory::FormatSet::fallback_install);
    const std::array<std::optional<readers::Support>, 3> supports{candidate.support(), current.support(), current.support()};
    need(readers::assess(supports, facts.facts).decision == readers::Decision::compatible &&
         facts.install && recovery::reader_floor(current.install_support(),candidate.install_support(),facts.install,protocol,true),
         "activation actual reader and writer floor");
    std::array<unsigned char, 16> nonce{};
    if(decision.intent){nonce=recovery::nonce(decision.intent->operation);}
    else{need(::RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) == 1, "activation operation entropy");}
    const auto operation = hs(nonce);
    std::optional<activation::Intent> intent;
    std::string expected;
    std::shared_ptr<const update::ConfigBranchActivationPermit> config_permit;
    std::unique_ptr<journal::Journal::DispatchReservation> dispatch_capacity;
    const auto check = [&] {
        current.check(); candidate.check(); check_devices();
        if(config_permit){need(config.gate->check(*config_permit,window(clock))==update::BranchActivationError::none,"config activation proof changed");}
    };
    const auto result = guard::write_guarded(lease, policy, roles, installed.boot, nonce, before, script(installed, operation),
        [&](const sbk_lab_guard_request& request, const auto& native_boot) {
            need(inventory::capture(directory, lease, {}, 0, 0, inventory::FormatSet::fallback_install).sha256 == facts.sha256,
                 "activation inventory changed before intent");
            expected = proposal(installed, operation, before, {reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)});
            intent = activation::bind(latest->bytes, install::encode_receipt(*latest->receipt), operation, nor::activation_stamp(expected, roles),protocol);
            need(!decision.intent||*decision.intent==*intent,"activation retry immutable intent changed");
            const auto prepared=owner.prepare_activation(*intent,nor::stamp(before,roles));
            need(prepared==(decision.action==recovery::Action::retry_intent?journal::Begin::already_recorded:journal::Begin::published),
                 "activation intent durability/recovery state");
            if(reserved_dispatch){dispatch_capacity=owner.reserve_activation_dispatch(installed.generation,config.dispatch_directory,config.dispatch_lease);}
            if(config.required){
                const update::ConfigBranchActivationBinding binding{hs(native_boot.boot),logical_slot(policy,roles.source().name),logical_slot(policy,roles.target().name),
                    intent->operation,installed.job,installed.release_sha256,installed.generation,install::record::sha(latest->bytes),
                    install::record::sha(install::encode_receipt(*latest->receipt)),install::record::sha(activation::encode(*intent)),installed.job};
                const auto result=config.gate->prepare(binding,window(clock));
                need(result.error==update::BranchActivationError::none&&result.permit,"config metadata/Manager/reader reservation gate");
                config_permit=result.permit;
            }
        }, check,[&]{return config_permit?config_permit->deadline_ms():std::numeric_limits<std::int64_t>::max();},[&]{
            if(protocol==2){need(owner.prepare_activation_dispatch(installed.generation,dispatch_capacity.get())==journal::Begin::published,"activation dispatch already possible; observe only");}
        },decision.intent.has_value());
    need(intent.has_value(), "activation writer has no intent");
    const auto readback = result.sector == before ? nor::stamp(result.sector, roles) : nor::activation_stamp(result.sector, roles);
    const auto receipt = owner.complete_activation(installed.generation, installed.boot, installed.source, readback, true, result.exit != 0,dispatch_capacity.get());
    need(result.exit == 0 && result.sector == expected && receipt.outcome == activation::Readback::activated,
         "activation writer result; inspect durable journal");
    std::cout << Json{{"event", "uboot_generation_activated"}, {"receipt", Json::parse(activation::encode(receipt))},
                      {"production_admission", false}, {"full_app_health", false}}.dump() << '\n' << std::flush;
}

inline void inspect_boot(int directory,int lease,const platform::linux::NorBootPolicy& policy,ConfigGateOptions config) {
    const bool reserved_dispatch=config.dispatch_directory>=0&&config.dispatch_lease>=0;
    need((config.dispatch_directory>=0)==(config.dispatch_lease>=0)&&(!config.required||reserved_dispatch),"COW recovery dispatch root required");
    rauc_effect_peer::lab_image();
    need(::geteuid() == 0 && ::getegid() == 0, "generation boot inspection Root only");
    const journal::Journal owner(directory, lease, journal::DisarmPolicy::required,0,0,{},journal::FallbackPolicy::supported);
    const auto history = owner.snapshot();
    const auto& installed = history.latest;
    const auto& active = history.latest_activation;
    need(installed && installed->receipt && active, "generation boot has no installed activation");
    const auto& intent = installed->intent;
    const slots::SlotRoles original{intent.source};
    Clock clock;
    const auto observed = platform::linux::capture_linux_nor_boot(policy, window(clock));
    need(observed.boot != nullptr, "generation boot source");
    const auto running = slots::roles(observed.boot->facts().current_bootname);
    need(running && slots::matches_root(observed.boot->facts(), policy, *running,
         slots::identity(running->source()), slots::identity(running->target())), "generation boot devices");
    const auto boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
    need(guard::boot_matches(observed.boot->facts(), *running, boot) &&
         slots::device_hash(original.source().device, intent.image_bytes) == intent.source_sha256 &&
         slots::device_hash(original.target().device, intent.image_bytes) == intent.candidate_sha256,
         "generation boot image pair");
    auto reader_current_root=source::readonly_slot(running->current_index());auto reader_other_root=source::readonly_slot(1U-running->current_index());
    const source::FileView reader_current(reader_current_root.get(),0,0),reader_other(reader_other_root.get(),0,0);
    need(!reserved_dispatch||(active->intent.version==2&&reader_current.dispatch_capacity_supported()&&reader_other.dispatch_capacity_supported()),
        "recovery capacity-aware backend pair required");
    const auto actual_inventory=inventory::capture(directory,lease,{},0,0,inventory::FormatSet::fallback_install);
    need(recovery::reader_floor(reader_current.install_support(),reader_other.install_support(),actual_inventory.install,active->intent.version,false),
        "activation recovery actual reader floor");
    const auto sector = environment();
    const auto order = variables(sector).at("BOOT_ORDER");
    const bool activated_order = order == std::string(original.target().name) + ' ' + original.source().name;
    const auto stamp = activated_order ? nor::activation_stamp(sector, original) : nor::stamp(sector, original);
    const auto reconciled = activation::observe(active->bytes, boot, running->running, stamp, true, true);
    need(reconciled.has_value(), "generation boot activation lineage mismatch");
    need(!active->receipt || active->receipt->outcome == reconciled->outcome, "generation boot conflicts with published activation");
    const auto fresh_window = window(clock);
    const auto fresh = platform::linux::capture_linux_nor_boot(policy, fresh_window);
    need(fresh.boot && guard::boot_matches(fresh.boot->facts(), *running, boot) && environment() == sector &&
         fresh.boot->check(fresh_window) == platform::linux::ReleaseFilesError::none, "generation boot observation changed");
    reader_current.check();reader_other.check();
    const bool prepared=active->intent.version==2&&!active->receipt&&!history.staging&&boot==active->intent.boot&&
        running->running==active->intent.source&&stamp==active->intent.before;
    std::unique_ptr<journal::Journal::DispatchReservation> dispatch_capacity;
    if(reserved_dispatch){dispatch_capacity=owner.reopen_activation_dispatch(intent.generation,config.dispatch_directory,config.dispatch_lease);}
    if (!active->receipt&&!prepared) {
        if(dispatch_capacity&&!dispatch_capacity->published()){
            need(reconciled->outcome==activation::Readback::unchanged,"activation without witness cannot be recovered as effect");
            need(owner.prepare_activation_dispatch(intent.generation,dispatch_capacity.get())==journal::Begin::published,"no-effect recovery existing witness");
        }
        need(fresh.boot->check(window(clock))==platform::linux::ReleaseFilesError::none&&environment()==sector,"generation recovery readback changed");
        (void)owner.complete_activation(intent.generation,boot,running->running,stamp,true,true,dispatch_capacity.get());
    }
    const auto phase = prepared?"prepared":reconciled->outcome == activation::Readback::unchanged ? "not_activated" :
        boot == active->intent.boot ? "activated" : running->running == intent.target ? "trial" : "fallback";
    std::cout << Json{{"event", "uboot_generation_boot"}, {"generation", intent.generation}, {"phase", phase},
        {"boot", boot}, {"slot", slots::endpoints[running->current_index()].name}, {"source_sha256", intent.source_sha256},
        {"candidate_sha256", intent.candidate_sha256}, {"nor", install::nor_json(stamp)},
        {"activation_intent_sha256", install::record::sha(active->bytes)}, {"recovered_receipt", !active->receipt.has_value()&&!prepared},
        {"effect_dispatches", 0}, {"production_admission", false}, {"full_app_health", false}}.dump() << '\n' << std::flush;
}
}  // namespace sbk::edge::rauc_activation_guard
