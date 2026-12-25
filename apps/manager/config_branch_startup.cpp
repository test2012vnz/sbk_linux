#include <sbk_edge/manager/config_branch_startup.hpp>
#include <algorithm>

namespace sbk::edge::manager {
namespace {
using storage::StoreOutcome;
bool hex(std::string_view s,std::size_t n) {
    return s.size()==n&&s.find_first_not_of('0')!=s.npos&&s.find_first_not_of("0123456789abcdef")==s.npos;
}
bool same_namespace(const storage::ConfigVersion& a,const storage::ConfigVersion& b) {
    return a.store_id==b.store_id&&a.binding_id==b.binding_id&&a.config_epoch==b.config_epoch;
}
bool live(const storage::FileOperation& op,const ConfigBranchBootAuthority& authority) {
    return !op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline&&
        (!op.admitted||op.admitted(op.admission_context))&&authority.valid()&&
        !op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline;
}
struct Failure {StoreOutcome outcome;platform::FileError error{platform::FileError::none};};
void need(bool condition,StoreOutcome failure=StoreOutcome::conflict) {if(!condition){throw Failure{failure};}}
}
ConfigBranchStartupResult open_config_branch_startup(ConfigBranchStartupOptions options,
    std::shared_ptr<const storage::ConfigBranchSelectionDocument> document,
    std::shared_ptr<const ConfigBranchBootAuthority> authority,storage::FileOperation op) noexcept {
    try {
        need(options.registry&&options.factory&&document&&authority,StoreOutcome::invalid_input);
        need(hex(options.legacy_branch_id,32)&&hex(options.hardware_profile_sha256,64),StoreOutcome::invalid_input);
        need(live(op,*authority),StoreOutcome::cancelled);
        const auto& boot=authority->identity();const auto& selected=document->selections();
        need(hex(boot.boot_id,32)&&boot.selection_sha256==document->sha256());
        const auto row=std::find_if(selected.slots.begin(),selected.slots.end(),[&](const auto& r){return r.slot==boot.slot;});
        need(row!=selected.slots.end());
        need(row->release_sha256==boot.release_sha256&&row->install_generation==boot.install_generation&&
            row->install_operation_id==boot.install_operation_id&&row->job_id==boot.job_id);
        auto registry=options.registry->open(op);
        if(!registry.state){throw Failure{registry.outcome,registry.file_error};}
        need(registry.outcome==StoreOutcome::loaded&&registry.state->registry_id==selected.registry_id);
        const auto& state=*registry.state;
        need(!state.barrier&&state.reset_epoch==row->reset_epoch&&state.reset_generation==row->reset_generation,StoreOutcome::maintenance);
        auto limits=options.anchor_limits;
        if(row->prepared) {
            const auto job=std::find_if(state.jobs.begin(),state.jobs.end(),[&](const auto& j){return j.plan.operation_id==row->prepared->operation_id;});
            need(job!=state.jobs.end()&&storage::config_branch_job_eligible(state,*job)&&job->prepared.has_value());
            need(job->plan.target_branch_id==row->branch_id&&job->plan.target_release_sha256==row->release_sha256&&
                job->plan.job_id==*row->job_id&&job->prepared->plan_sha256==row->prepared->plan_sha256);
            const auto initial=storage::config_branch_target_version(job->plan,row->initial_version.binding_id);
            need(initial&&*initial==row->initial_version&&std::find(job->prepared->versions.begin(),job->prepared->versions.end(),*initial)!=job->prepared->versions.end());
            limits=job->prepared->limits;
        } else {
            need(state.source_branch_id==row->branch_id&&same_namespace(state.source,row->initial_version));
        }
        need(live(op,*authority),StoreOutcome::cancelled);
        auto opened=row->branch_id==options.legacy_branch_id?
            (options.open_legacy_existing?options.open_legacy_existing():BranchFilesOpen{platform::FileError::unsupported,{}}):
            options.factory->open(row->branch_id,BranchFilesMode::existing);
        if(opened.error!=platform::FileError::none||!opened.files){throw Failure{StoreOutcome::recovery_required,opened.error};}
        auto store=std::make_unique<storage::FileConfigStore>(std::move(opened.files),limits);
        const auto current=store->open(row->initial_version.binding_id);
        if(current.outcome!=StoreOutcome::loaded||!current.snapshot){throw Failure{current.outcome==StoreOutcome::not_initialized?StoreOutcome::recovery_required:current.outcome,current.file_error};}
        const auto& actual=*current.snapshot;
        need(same_namespace(actual.version,row->initial_version)&&actual.version.revision>=row->initial_version.revision&&
            (actual.version.revision!=row->initial_version.revision||actual.version.generation_id==row->initial_version.generation_id)&&
            actual.hardware_profile_digest==options.hardware_profile_sha256);
        need(live(op,*authority),StoreOutcome::cancelled);
        auto recheck=options.registry->open(op);
        if(!recheck.state){throw Failure{recheck.outcome,recheck.file_error};}
        need(recheck.outcome==StoreOutcome::loaded&&recheck.state->revision==state.revision);
        const auto before=storage::encode_config_branch_registry(state);
        const auto after=storage::encode_config_branch_registry(*recheck.state);
        need(before.has_value()&&after.has_value(),StoreOutcome::capacity);
        need(*before==*after);
        need(live(op,*authority),StoreOutcome::cancelled);
        storage::ConfigBranchRegistryState bootstrap{state.registry_id,state.reset_epoch,row->branch_id,actual.version,1,{}, {},state.reset_generation};
        auto environment=std::make_shared<ConfigBranchPrepare>(std::move(options.registry),std::move(options.factory),
            std::move(bootstrap),options.target_limits,std::move(options.record_target));
        need(live(op,*authority),StoreOutcome::cancelled);
        return {StoreOutcome::loaded,{},row->branch_id,actual.version,std::move(store),std::move(environment),std::move(authority)};
    } catch(const Failure& e) {return {e.outcome,e.error};}
      catch(const std::bad_alloc&) {return {StoreOutcome::capacity};}
      catch(...) {return {StoreOutcome::recovery_required,platform::FileError::io};}
}
} // namespace sbk::edge::manager
