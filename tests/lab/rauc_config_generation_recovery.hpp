#pragma once

#include "rauc_activation_guard.hpp"
#include "rauc_config_branch_writer.hpp"
#include "rauc_config_installed_reference.hpp"

namespace sbk::edge::rauc_config_generation_recovery {
using namespace boot_effect_lab;
namespace launch=rauc_config_branch_writer;
namespace native=platform::linux;
namespace install=rauc_install_record;
namespace disarm=rauc_disarm_record;
namespace journal=rauc_install_journal;
namespace slots=rauc_install_support;
namespace inventory=root_reader_inventory;
namespace development=update::development;

inline install::Intent restore_disarm_plan(const disarm::Intent& recorded,const Json& settings,std::string_view policy_sha,
        std::string_view named_inventory,const install::Observation& observed) {
    need(settings.at("version")==4&&observed.running==recorded.source&&observed.image_bytes==settings.at("image_bytes"),
         "COW disarm recovery source scope");
    return {recorded.generation,settings.at("job").get<std::string>(),settings.at("release_sha256").get<std::string>(),
        recorded.boot,recorded.source,install::read_slot(slots::SlotRoles{recorded.source}.target().name),observed.image_bytes,
        settings.at("bundle_sha256").get<std::string>(),std::string(policy_sha),std::string(named_inventory),
        observed.source_sha256,observed.target_sha256,settings.at("image_sha256").get<std::string>(),recorded.after};
}

inline Json recover_install(const journal::Journal& owner,const install::Intent& planned,const install::Observation& readback,
                            const std::function<void(journal::Kind)>& recheck) {
    const auto state=owner.snapshot();
    need(!state.latest_activation||state.latest_activation->intent.generation!=planned.generation,"COW activation has its own recovery");
    Json report{{"event","config_generation_recovery"},{"job",planned.job},{"generation",planned.generation},
                {"boot",readback.boot},{"effect_dispatches",0},{"production_admission",false}};
    if(state.latest&&state.latest->intent.generation==planned.generation){
        need(state.latest->intent==planned,"COW install recovery changed intent");
        const auto outcome=install::classify(planned,readback,true);
        if(outcome==install::Readback::partial){
            need(!state.latest->receipt,"COW committed install differs from readback");
            report["phase"]="install_partial";
            return report;
        }
        need(outcome==install::Readback::installed||outcome==install::Readback::unchanged,"COW install readback unresolved");
        const auto& existing=state.latest->receipt;
        need(!existing||existing->outcome==outcome,"COW install receipt differs from readback");
        recheck(journal::Kind::receipt);
        const auto receipt=existing ? owner.complete(planned.generation,existing->observed,true,existing->recovered) :
                                      owner.complete(planned.generation,readback,true,true);
        report["phase"]=outcome==install::Readback::installed?"installed":"install_unchanged";
        report["receipt"]=Json::parse(install::encode_receipt(receipt));
        return report;
    }
    need(state.latest_disarm&&state.latest_disarm->intent.generation==planned.generation&&
         state.latest_disarm->intent.install_intent_sha256==install::record::sha(install::encode_intent(planned))&&
         readback.running==planned.source&&readback.image_bytes==planned.image_bytes&&
         readback.source_sha256==planned.source_sha256&&readback.target_sha256==planned.target_before_sha256,
         "COW disarm recovery lacks the original image pair");
    const auto& entry=*state.latest_disarm;
    const auto observed=disarm::observe(entry.bytes,readback.boot,readback.running,readback.nor,true,true);
    need(observed&&(!entry.receipt||entry.receipt->outcome==observed->outcome),"COW disarm readback unresolved");
    recheck(journal::Kind::disarm_receipt);
    const auto receipt=entry.receipt ? owner.complete_disarm(planned.generation,entry.receipt->boot,entry.receipt->source,
                                            entry.receipt->observed,true,entry.receipt->recovered) :
        owner.complete_disarm(planned.generation,readback.boot,readback.running,readback.nor,true,true);
    report["phase"]=receipt.outcome==disarm::DisarmReadback::disabled?"disarmed":"disarm_unchanged";
    report["receipt"]=Json::parse(disarm::encode(receipt));
    return report;
}

inline int run(std::string_view filename) {
    rauc_effect_peer::lab_image();
    need(!::getuid()&&!::geteuid()&&!::getgid()&&!::getegid(),"COW recovery Root identity");
    const auto mount_namespace = rauc_config_slot_mount::enter_for_policy(filename);
    Clock clock;
    const auto start=clock.now();need(start.has_value(),"COW recovery clock");
    constexpr auto budget=30s;
    const auto deadline=launch::SteadyClock::now()+budget;
    const update::UpdateWindow operation{clock,*start,start->monotonic_ms+
        std::chrono::duration_cast<std::chrono::milliseconds>(budget).count(),5,{}};
    const auto admitted=[](const void* raw) noexcept { return static_cast<const update::UpdateWindow*>(raw)->live(); };
    const storage::FileOperation work{deadline,{},admitted,&operation};
    auto pinned=launch::pin_policy(development::root_branch_path(Json(filename)),operation);
    const auto config=launch::read_policy(pinned->bytes(),"sbk.edge.rauc-config-recovery",
        {"format","version","plan_path","metadata","records"},"installed_trust");
    const auto plan=development::read_root_branch_plan(config.at("plan_path"),operation);
    const auto policy=load_policy("/etc/sbk-boot-source.json");
    const Fd directory(::open("/state/nor-guard",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
    need(directory.get()>=0,"COW recovery journal directory");
    // The installer service and guarded NOR writer inherit this same open
    // file description. A new exclusive lock excludes a surviving writer.
    const auto lease=owner_lease(directory.get(),true);
    auto job=launch::open_job_storage(config);
    const auto metadata=job.publisher->read_job_state(job.metadata_id,work);
    need(metadata&&metadata->request.target.install_operation_id==metadata->request.target.job_id,"COW recovery metadata lineage");
    launch::require_plan_binding(plan.plan,metadata->request.target);
    const auto checkpoint=launch::open_job_checkpoint(job.checkpoint_root,*job.publisher,operation,work,job.metadata_id);
    const auto request=launch::fixed_health_request(job,policy,metadata->request);
    auto records=job.records->open(request,work,update::RootJobRecordSpace::reserved_only);
    need(records.session!=nullptr,"COW recovery session unavailable");
    const auto history=rauc_journal_slots::Retained::open(*job.records,job.record_id,directory.get(),lease.get(),
        {deadline,{},admitted,&operation},0,0,checkpoint,job.retained_health_windows);
    const auto check_input=[&]{
        if (checkpoint) { checkpoint->check(operation); }
        need(pinned->check(operation)==native::ReleaseFilesError::none&&plan.input->check(operation)==native::ReleaseFilesError::none&&
             operation.live(),"COW protected recovery inputs changed");
    };
    std::optional<install::Observation> sampled;
    std::string sector;
    std::shared_ptr<const native::ObservedLinuxBoot> boot;
    const auto observe=[&](install::Slot source,std::uint64_t size)->const install::Observation& {
        if(sampled){
            need(sampled->running==source&&sampled->image_bytes==size,"COW recovery image scope changed");
            return *sampled;
        }
        const auto captured=native::capture_linux_nor_boot(policy,operation);
        const slots::SlotRoles roles{source};
        const auto id=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
        need(captured.boot&&rauc_install_guard::boot_matches(captured.boot->facts(),roles,id)&&
             slots::matches_root(captured.boot->facts(),policy,roles,slots::identity(roles.source()),slots::identity(roles.target())),
             "COW recovery boot device scope");
        boot=captured.boot;
        sector=environment();
        sampled=install::Observation{id,source,size,slots::device_hash(roles.source().device,size),
            slots::device_hash(roles.target().device,size),rauc_install_nor::stamp(sector,roles)};
        boot=reobserve_boot(policy,*boot,sector,operation);
        return *sampled;
    };
    std::shared_ptr<const native::PinnedConfiguration> install_policy;
    const auto restore=[&](const disarm::Intent& recorded) {
        install_policy=launch::pin_policy("/etc/sbk-install-policy.json",operation);
        const auto settings=rauc_install_lab::policy(install_policy->bytes());
        need(settings&&settings->at("version")==4,"COW disarm original installer policy");
        const auto named=inventory::capture(directory.get(),lease.get(),{},0,0,inventory::FormatSet::fallback_install,history.get());
        return restore_disarm_plan(recorded,*settings,install::record::sha(install_policy->bytes()),named.sha256,
            observe(recorded.source,settings->at("image_bytes").get<std::uint64_t>()));
    };
    const auto publication=rauc_journal_slots::Publisher::open_install_recovery(records.session,directory.get(),lease.get(),
        restore,{deadline,{},admitted,&operation},0,0,history);
    check_input();
    using Phase=update::RootConfigJobPhase;
    if(!publication){
        need(metadata->phase==Phase::reserved,"COW metadata published without install journal");
        std::cout<<Json{{"event","config_generation_recovery"},{"job",request.scope.job_id},{"generation",request.scope.generation},
            {"phase","reserved"},{"effect_dispatches",0},{"production_admission",false}}.dump()<<'\n';
        return 0;
    }
    const journal::Journal owner(directory.get(),lease.get(),journal::DisarmPolicy::required,0,0,{},journal::FallbackPolicy::supported,publication);
    const auto state=owner.snapshot();
    if(state.latest_activation&&state.latest_activation->intent.generation==request.scope.generation){
        rauc_activation_guard::ConfigGateOptions options;
        options.required=true;
        options.publication=publication;
        const rauc_activation_guard::RecoveryScope proof{metadata->phase==Phase::committed,check_input};
        rauc_activation_guard::inspect_boot(directory.get(),lease.get(),policy,std::move(options),&proof);
        return 0;
    }
    need(metadata->phase==Phase::reserved,"COW metadata publication requires an activation intent");
    const auto& intent=publication->planned_install();
    const auto& actual=observe(intent.source,intent.image_bytes);
    const auto recheck=[&](journal::Kind kind){
        const slots::SlotRoles roles{actual.running};
        const auto current=root_reader_source::readonly_slot(roles.current_index());
        const auto candidate=root_reader_source::readonly_slot(1U-roles.current_index());
        const root_reader_source::FileView a(current.get(),0,0), b(candidate.get(),0,0);
        auto readers=inventory::capture(directory.get(),lease.get(),{},0,0,inventory::FormatSet::fallback_install,publication.get());
        const bool registry_v3=readers.checkpoint_version==2&&readers.checkpoint_generation>0;
        const root_reader_source::ConfigBranchManagerFile ma(current.get(),0,0,183,registry_v3),
            mb(candidate.get(),0,0,183,registry_v3);
        need(readers.install&&a.fixed_health_supported()&&b.fixed_health_supported(),"COW recovery requires Profile3 readers");
        need(!readers.checkpoint_sha256||(a.lineage_checkpoint_supported(readers.checkpoint_version)&&
             b.lineage_checkpoint_supported(readers.checkpoint_version)),
             "COW recovery checkpoint reader floor");
        readers.install->present[kind==journal::Kind::receipt?1U:3U]=root_journal_readers::Range{1,1};
        need(root_journal_readers::generation_readers_compatible(a.install_support(),b.install_support(),readers.install),
             "COW recovery receipt reader floor");
        a.check();b.check();ma.check();mb.check();
        check_input();
        boot=reobserve_boot(policy,*boot,sector,operation);
        need((!install_policy||install_policy->check(operation)==native::ReleaseFilesError::none)&&environment()==sector&&
             boot->check(operation)==native::ReleaseFilesError::none&&
             slots::matches_root(boot->facts(),policy,roles,slots::identity(roles.source()),slots::identity(roles.target()))&&
             operation.live(),"COW recovery readback changed");
    };
    const auto result=recover_install(owner,intent,actual,recheck);
    if(config.contains("installed_trust")&&state.latest&&state.latest->receipt&&!state.latest->receipt->recovered&&
        state.latest->receipt->outcome==install::Readback::installed&&result.at("phase")=="installed") {
        const auto trust=development::load_installed_bootstrap(development::root_branch_path(config.at("installed_trust")),operation);
        need(trust.bootstrap!=nullptr,"COW recovery installed trust");
        if(trust.bootstrap->settings().slots){
            check_input();
            need(records.session->check(work).ok(),"COW recovery reference owner changed");
            rauc_config_installed_reference::publish(*trust.bootstrap,
                rauc_config_installed_reference::target(metadata->request.target),intent,*state.latest->receipt,policy,operation,mount_namespace.get());
        }
    }
    std::cout<<result.dump()<<'\n'<<std::flush;
    return result.at("phase")=="install_partial"?1:0;
}
}  // namespace sbk::edge::rauc_config_generation_recovery
