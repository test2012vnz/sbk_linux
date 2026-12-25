#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_config_archive_reclamation.hpp"
#include "rauc_config_registry_retention.hpp"
#include "rauc_install_guard.hpp"

namespace sbk::edge::rauc_config_reservation {
using namespace boot_effect_lab;
namespace launch = rauc_config_branch_writer;
namespace native = platform::linux;
namespace development = update::development;
namespace install = rauc_install_record;

inline const storage::ConfigBranchSlotSelection& selected(const storage::ConfigBranchSelections& selection,
                                                           std::string_view slot) {
    const auto row=std::ranges::find(selection.slots,slot,&storage::ConfigBranchSlotSelection::slot);
    need(row!=selection.slots.end(),"COW reservation retained slot metadata");
    return *row;
}

// A full Manager registry can refuse a fresh job before opening installed
// journal history. A prepared, cancelled job still occupies a reservation,
// and its deliberately empty effect records cannot be read as an installation.
// A successful check grants nothing; the normal reservation rechecks all inputs.
inline void check_b8_manager_capacity(const Json& config, const Json& native_policy,
        const update::UpdateWindow& operation) {
    if (!config.contains("manager_startup")) { return; }
    const auto records=launch::record_settings(config.at("records"));
    if (!records.abandonment_root) { return; }
    const auto plan=development::read_root_branch_plan(config.at("plan_path"),operation);
    need(native_policy.at("job")==plan.plan.job_id && native_policy.at("release_sha256")==plan.plan.target_release_sha256,
         "COW Manager quota plan binding");
    namespace registry = rauc_config_registry_retention;
    const auto startup=registry::startup_registry(config.at("manager_startup"),config.at("metadata"),operation);
    need(startup.abandonment_root==records.abandonment_root,"COW Manager quota fence mismatch");
    try {
        const registry::RegistryPin pin(startup.registry,startup.owner,operation);
        const auto& state=pin.state();
        const bool held=state.maintenance&&!state.maintenance->release&&
            storage::config_branch_maintenance_matches(*state.maintenance,plan.plan);
        pin.check(operation);
        need(startup.input->check(operation)==native::ReleaseFilesError::none &&
             plan.input->check(operation)==native::ReleaseFilesError::none,"COW Manager quota preflight changed");
        need(state.jobs.size()<storage::config_branch_job_limit||held,"COW Manager job quota exhausted");
    } catch(const registry::RegistryBusy&) {
        throw std::runtime_error("COW Manager reservation registry busy");
    }
}

inline update::RootConfigPublicationRequest publication_request(const update::RootConfigPublicationResult& metadata,
        const storage::ConfigBranchForkPlan& plan,std::string source_slot,std::string target_slot,std::uint32_t generation) {
    need(metadata.outcome==storage::StoreOutcome::loaded&&metadata.phase==update::RootConfigPublicationPhase::complete&&
         metadata.context&&metadata.selection&&source_slot!=target_slot&&generation!=0,"COW reservation coherent preimage");
    const auto& selection=metadata.selection->selections();
    need(selection.slots.size()==2&&metadata.context->slots.size()==2,"COW reservation A/B preimage");
    const auto& source=selected(selection,source_slot);
    const auto& target=selected(selection,target_slot);
    const auto& expected=plan.expected_source;
    const auto& initial=source.initial_version;
    need(source.branch_id==plan.source_branch_id&&expected.store_id==initial.store_id&&expected.binding_id==initial.binding_id&&
         expected.config_epoch==initial.config_epoch&&expected.revision>=initial.revision&&
         (expected.revision!=initial.revision||expected.generation_id==initial.generation_id)&&
         source.reset_epoch==target.reset_epoch&&source.reset_generation==target.reset_generation&&
         source.install_generation<generation&&target.install_generation<generation,"COW reservation branch and reset lineage");
    const auto canonical=storage::encode_config_branch_plan(plan);
    const auto new_version=storage::config_branch_target_version(plan,expected.binding_id);
    need(canonical&&new_version,"COW reservation canonical plan");
    return {std::move(source_slot),metadata.context->revision,selection.revision,
        {std::move(target_slot),plan.target_release_sha256,generation,plan.job_id,plan.job_id,plan.target_branch_id,
         source.reset_epoch,source.reset_generation,*new_version,storage::ConfigBranchPreparedReference{plan.operation_id,install::record::sha(*canonical)}}};
}

// Storage-only preflight. A committed half is retained for an exact retry.
// A partial or foreign record directory is never cleared or rebound.
inline auto reserve_pair(launch::JobStorage& policy,const native::NorBootPolicy& nor,
        const update::RootConfigPublicationRequest& request,std::size_t journal_entries,storage::FileOperation work={}) {
    rauc_journal_slots::Publisher::check_fresh_fixed_health_capacity(journal_entries,policy.generic_count);
    const auto record_request=launch::fixed_health_request(policy,nor,request);
    const auto verify_records=[&](const update::RootJobRecordOpen& opened){
        need(opened.ok()&&opened.session,"COW fixed-health reservation unavailable");
        const auto virgin=opened.session->capture(1024U*1024U,work,update::RootJobRecordCapture::verify_unused_extents);
        need(virgin.ok()&&std::ranges::all_of(virgin.records,[](const auto& row){
            return row.state==update::RootJobRecordState::unused_bytes;
        }),"COW reservation already used or damaged");
    };
    const auto space=policy.records->probe_reservation(policy.record_id,work);
    const bool reopen=space.error==update::RootJobRecordError::conflict;
    need(space.ok()||reopen,space.error==update::RootJobRecordError::capacity?
         "COW record reservation quota exhausted before metadata reservation":"COW record reservation namespace unavailable");
    update::RootJobRecordOpen records;
    if(reopen){
        records=policy.records->open(record_request,work);
        verify_records(records);
    }
    const auto metadata=policy.publisher->reserve_job(policy.metadata_id,request,work);
    need(metadata.reservation&&!metadata.reservation->metadata_complete(),"COW metadata reservation unavailable");
    if(!reopen){
        records=policy.records->create(record_request,work);
        verify_records(records);
    }
    const auto actual=policy.publisher->inspect(work,update::RootMetadataRead::read_only);
    need(actual.reservation==metadata.reservation&&actual.phase==update::RootConfigPublicationPhase::complete&&
         metadata.reservation->valid()&&records.session->valid(),"COW reservation final verification");
    return std::pair{metadata.reservation,std::move(records.session)};
}

inline Json run(std::string_view filename,const native::NorBootPolicy& nor,const install::Intent& planned,
                int directory,int lease,Clock& clock,const rauc_config_slot_mount::MountNamespace* mount_namespace) {
    using development::root_branch_path;
    need(!::getuid()&&!::geteuid()&&!::getgid()&&!::getegid(),"COW reservation Root identity");
    const auto issued=clock.now();need(issued.has_value(),"COW reservation clock");
    constexpr auto reserve_window=30s;
    const auto deadline=launch::SteadyClock::now()+reserve_window;
    const update::UpdateWindow operation{clock,*issued,issued->monotonic_ms+
        std::chrono::duration_cast<std::chrono::milliseconds>(reserve_window).count(),5,{}};
    const auto policy=launch::pin_policy(root_branch_path(Json(filename)),operation);
    const auto config=launch::read_policy(policy->bytes(),"sbk.edge.rauc-config-reserve",
        {"format","version","plan_path","installed_trust","candidate","metadata","records"},"manager_startup");
    const auto plan=development::read_root_branch_plan(config.at("plan_path"),operation);
    const auto trust=development::load_installed_bootstrap(root_branch_path(config.at("installed_trust")),operation);
    const auto candidate_id=development::parse_installed_request(config.at("candidate").get<std::string>());
    need(trust.bootstrap&&candidate_id&&plan.plan.job_id==planned.job&&plan.plan.target_release_sha256==planned.release_sha256&&
         hs(candidate_id->job)==planned.job&&hs(candidate_id->sha256)==planned.bundle_sha256,"COW reservation planned candidate");
    const auto& archives=trust.bootstrap->settings();
    const auto candidate=launch::authenticate_archive(archives,archives.candidate_stage,*candidate_id,operation);
    need(hs(candidate->document().sha256())==planned.release_sha256,"COW reservation signed candidate manifest");
    auto job=launch::open_job_storage(config);
    storage::FileOperation work;
    work.deadline=deadline;
    work.admitted=[](const void* raw) noexcept{return static_cast<const update::UpdateWindow*>(raw)->live();};
    work.admission_context=&operation;
    const auto checkpoint=launch::open_job_checkpoint(job.checkpoint_root,*job.publisher,operation,work);
    const auto checkpoint_view=checkpoint?checkpoint->checked_view():std::nullopt;
    const bool registry_v3=checkpoint_view&&checkpoint_view->version==2&&checkpoint_view->generation>0;
    need(!registry_v3||config.contains("manager_startup"),"COW reservation requires protected Manager preflight");
    if(checkpoint&&checkpoint->checkpoint()&&checkpoint->checkpoint()->retirement){
        const auto& retired=*checkpoint->checkpoint()->retirement;
        const auto old_records=job.records->inspect_inventory(work);
        const auto old_metadata=job.publisher->inspect_jobs(work);
        need(old_records.ok()&&old_metadata.outcome==storage::StoreOutcome::loaded&&
            std::ranges::none_of(retired.reservations,[&](const auto& row){
                return std::ranges::find(old_records.jobs,row.record_id,&update::RootJobRecordInventoryRow::reservation_id)!=
                    old_records.jobs.end()||
                    std::ranges::find(old_metadata.jobs,row.metadata_id,&update::RootConfigJobInventoryRow::reservation_id)!=
                    old_metadata.jobs.end();
            })&&std::ranges::all_of(retired.archives,[&](const auto& row){
                return operation.live()&&rauc_config_archive_reclamation::completed(archives,row);
            }),"COW reservation awaits checkpoint reclamation");
    }
    const auto history=rauc_journal_slots::Retained::open(*job.records,job.record_id,directory,lease,
        {deadline,work.stop,work.admitted,work.admission_context},0,0,checkpoint,job.retained_health_windows);
    const auto journal=root_reader_inventory::capture(directory,lease,{},0,0,root_reader_inventory::FormatSet::fallback_install,history.get());
    need(journal.sha256==planned.inventory_sha256&&journal.latest_generation+1U==planned.generation,
         "COW reservation predecessor changed");
    const auto metadata=job.publisher->inspect(work,update::RootMetadataRead::read_only);
    const auto sector=environment();
    const auto boot=native::capture_linux_nor_boot(nor,operation);
    need(boot.boot&&nor.slots.size()==2&&boot.boot->facts().attempts.size()==2&&
         rauc_install_guard::boot_matches(boot.boot->facts(),{planned.source},planned.boot),"COW reservation actual retained boot");
    const auto inactive = rauc_config_slot_mount::open(trust.bootstrap->settings(), nor, *boot.boot, operation, mount_namespace);
    const auto retained=launch::authenticate_installed_archives(*trust.bootstrap,metadata.context.get(),
        boot.boot->facts().current_slot,operation).verify(operation);
    need(retained.pair!=nullptr,"COW reservation authenticated retained pair");
    const auto measured_boot=reobserve_boot(nor,*boot.boot,sector,operation);
    const auto target=std::ranges::find(nor.slots,install::slot_name(planned.target),&native::BootRootSlot::bootname);
    need(target!=nor.slots.end(),"COW reservation target boot slot");
    const auto request=publication_request(metadata,plan.plan,boot.boot->facts().current_slot,target->id,planned.generation);
    need(retained.pair->current().reference().reference().slot==request.source_slot&&
         retained.pair->fallback().reference().reference().slot==request.target.slot,"COW reservation signed slot roles");
    for(const auto* files:{&retained.pair->current(),&retained.pair->fallback()}){
        const auto& reference=files->reference().reference();
        const auto reader=files->config_branch_slot_reader(operation);
        need(selected(metadata.selection->selections(),reference.slot).release_sha256==hs(reference.manifest)&&
             reader.device&&measured_boot->check_slot_device(reference.slot,*reader.device,operation)==native::ReleaseFilesError::none&&
             (!registry_v3||files->check_config_branch_reader(operation,true)==native::ReleaseFilesError::none),
             "COW reservation measured retained reader");
    }
    const auto checked=[&](const auto& pinned){return pinned->check(operation)==native::ReleaseFilesError::none;};
    need(checked(policy)&&checked(plan.input)&&checked(trust.bootstrap)&&
         candidate->check(operation)==native::ReleaseVerifyError::none,"COW reservation inputs changed");
    if (checkpoint) { checkpoint->check(operation); }
    std::optional<rauc_config_registry_retention::StartupRegistry> manager_startup;
    std::optional<rauc_config_registry_retention::RegistryPin> manager_pin;
    if(config.contains("manager_startup")){
        manager_startup=rauc_config_registry_retention::startup_registry(config.at("manager_startup"),config.at("metadata"),operation);
        try { manager_pin.emplace(manager_startup->registry,manager_startup->owner,operation); }
        catch(const rauc_config_registry_retention::RegistryBusy&) { throw std::runtime_error("COW Manager reservation registry busy"); }
        const auto& state=manager_pin->state();
        const auto& source=selected(metadata.selection->selections(),request.source_slot);
        const bool held=state.maintenance&&!state.maintenance->release&&storage::config_branch_maintenance_matches(*state.maintenance,plan.plan);
        need(state.registry_id==metadata.selection->selections().registry_id&&
             rauc_config_registry_retention::branch_matches(state,source)&&!state.barrier&&!manager_pin->staged_entries()&&
             (!state.maintenance||state.maintenance->release||held)&&(!state.rollover||state.rollover->pending.empty())&&
             (!registry_v3||(state.rollover&&state.rollover->checkpoint_sha256==checkpoint_view->sha256))&&
             (state.jobs.size()<storage::config_branch_job_limit||held),"COW Manager quota or rollover blocks reservation");
        need(checked(manager_startup->input),"COW Manager startup changed");
        manager_pin->check(operation);
    }
    const auto [config_job,records_job]=reserve_pair(job,nor,request,journal.entries,work);
    if(manager_pin){manager_pin->check(operation);}
    need(checked(policy)&&checked(plan.input)&&checked(trust.bootstrap)&&config_job->valid()&&records_job->valid(),"COW reservation readiness");
    return {{"event","config_branch_reservations_ready"},{"job",plan.plan.job_id},{"generation",planned.generation},
        {"metadata_reservation_id",config_job->id()},{"record_reservation_id",records_job->request().scope.reservation_id},
        {"registry_id",metadata.selection->selections().registry_id},{"reset_epoch",request.target.reset_epoch},
        {"reset_generation",request.target.reset_generation},{"plan_sha256",request.target.prepared->plan_sha256},
        {"source_slot",request.source_slot},{"target_slot",request.target.slot},{"production_admission",false}};
}
} // namespace sbk::edge::rauc_config_reservation
