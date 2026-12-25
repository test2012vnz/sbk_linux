#include <sbk_edge/manager/config_branch_prepare.hpp>
#include <sbk_edge/storage/config_branch_selection.hpp>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace sbk::edge::manager {
namespace {
using storage::StoreOutcome;
std::shared_ptr<const storage::ConfigBranchJob> find(const storage::ConfigBranchRegistryResult& result,std::string_view operation) {
    if (!result.state) { return {}; }
    const auto job=std::find_if(result.state->jobs.begin(),result.state->jobs.end(),[&](const auto& row){return row.plan.operation_id==operation;});
    return job==result.state->jobs.end()?nullptr:std::shared_ptr<const storage::ConfigBranchJob>{result.state,&*job};
}
bool live(const storage::FileOperation& op) {
    return !op.stop.stop_requested() && std::chrono::steady_clock::now()<op.deadline &&
        (!op.admitted || op.admitted(op.admission_context)) && !op.stop.stop_requested() && std::chrono::steady_clock::now()<op.deadline;
}
bool matches(const storage::ConfigBranchRegistryState& actual,const ConfigBranchRegistryFence* fence) {
    return !fence || (!actual.barrier&&actual.registry_id==fence->registry_id&&actual.revision==fence->revision&&
        actual.reset_epoch==fence->reset_epoch&&actual.reset_generation==fence->reset_generation);
}
}
struct ConfigBranchPrepare::ResultPool { std::atomic<std::size_t> held{}; };
struct ConfigBranchPrepare::ResultCredit {
    std::shared_ptr<ResultPool> pool;
    std::shared_ptr<const storage::ConfigBranchJob> job;
    explicit ResultCredit(std::shared_ptr<ResultPool> state):pool(std::move(state)) {}
    ~ResultCredit() { pool->held.fetch_sub(1); }
};
std::shared_ptr<ConfigBranchPrepare::ResultCredit> ConfigBranchPrepare::reserve_result() {
    auto used=result_pool_->held.load();
    while (used<config_branch_result_limit) {
        if (result_pool_->held.compare_exchange_weak(used,used+1)) {
            try { return std::make_shared<ResultCredit>(result_pool_); }
            catch (...) { result_pool_->held.fetch_sub(1); throw; }
        }
    }
    return {};
}
BranchPrepareResult ConfigBranchPrepare::export_result(BranchPrepareResult result,std::shared_ptr<ResultCredit> credit) {
    if (!credit) { return {StoreOutcome::capacity,{}, {},false,false,true}; }
    if (result.job) { credit->job=std::move(result.job); result.job={credit,credit->job.get()}; }
    return result;
}
ConfigBranchPrepare::ConfigBranchPrepare(std::unique_ptr<storage::ConfigBranchRegistry> registry,std::shared_ptr<BranchFilesFactory> factory,
    storage::ConfigBranchRegistryState bootstrap,storage::StoreLimits limits,RecordTarget record_target)
    :registry_(std::move(registry)),factory_(std::move(factory)),bootstrap_(std::move(bootstrap)),limits_(limits),
        record_target_(std::move(record_target)) {
    if (!registry_ || !factory_ || !storage::encode_config_branch_registry(bootstrap_) || !bootstrap_.jobs.empty() || bootstrap_.barrier||bootstrap_.maintenance||bootstrap_.format_version!=1) {
        throw std::invalid_argument("invalid branch prepare composition");
    }
    result_pool_=std::make_shared<ResultPool>();
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::load(storage::FileOperation op,bool initialize) {
    auto result=registry_->open(op);
    if (result.state && result.state->registry_id!=bootstrap_.registry_id) { return {StoreOutcome::conflict,platform::FileError::none,{}}; }
    if (result.outcome==StoreOutcome::not_initialized && initialize) { result=registry_->initialize(bootstrap_,op); }
    return result;
}
BranchPrepareResult ConfigBranchPrepare::verify(const storage::ConfigBranchRegistryResult& result,std::string_view operation,storage::FileOperation op) {
    const auto job=find(result,operation);
    if (!job) { return {result.state?StoreOutcome::not_initialized:result.outcome,result.file_error}; }
    const bool eligible=storage::config_branch_job_eligible(*result.state,*job);
    if (!eligible) { return {StoreOutcome::maintenance,{},job,false,false}; }
    if (const auto index=registry_->abandonment()) {
        const auto gate=index->admit(job->plan.operation_id,job->plan.job_id,job->plan.target_branch_id,op);
        if(gate!=StoreOutcome::loaded){return {gate,{},job,false,false};}
    }
    if (!job->prepared) { return {StoreOutcome::commit_indeterminate,{},job,false,true}; }
    if (!live(op)) { return {StoreOutcome::cancelled,{},job,false,true}; }
    auto files=factory_->open(job->plan.target_branch_id,BranchFilesMode::existing);
    if (files.error!=platform::FileError::none || !files.files) { return {StoreOutcome::recovery_required,files.error,job,false,true}; }
    storage::FileConfigStore target(std::move(files.files),job->prepared->limits);
    const auto expected=storage::config_branch_target_version(job->plan,job->plan.expected_source.binding_id);
    if (!expected) { return {StoreOutcome::recovery_required,{},job,false,true}; }
    const auto actual=target.verify_prepared_branch(job->plan,job->context,op);
    if (!actual.inventory) { return {actual.outcome,actual.file_error,job,false,true}; }
    if (actual.inventory->inventory_sha256!=job->prepared->inventory_sha256 || actual.inventory->bindings.size()!=job->prepared->versions.size()) {
        return {StoreOutcome::conflict,{},job,false,true};
    }
    for (const auto& version:job->prepared->versions) {
        const auto binding=std::find_if(actual.inventory->bindings.begin(),actual.inventory->bindings.end(),[&](const auto& row){return row.binding_id==version.binding_id;});
        if (binding==actual.inventory->bindings.end() || binding->active!=version || binding->confirmed || !binding->pins.empty()) { return {StoreOutcome::conflict,{},job,false,true}; }
    }
    if (!live(op)) { return {StoreOutcome::cancelled,{},job,false,true}; }
    return {StoreOutcome::loaded,{},job,true,true};
}
BranchPrepareResult ConfigBranchPrepare::query(std::string_view operation,storage::FileOperation op) {
    try { auto credit=reserve_result(); if (!credit) { return export_result({},{}); }
        return export_result(verify(load(op,false),operation,op),std::move(credit)); }
    catch (const std::bad_alloc&) { return {StoreOutcome::capacity}; }
    catch (...) { return {StoreOutcome::recovery_required,platform::FileError::io}; }
}
BranchPrepareResult ConfigBranchPrepare::record(std::string_view operation,storage::FileOperation op) {
    try {
        auto credit=reserve_result(); if (!credit) { return export_result({},{}); }
        const auto state=load(op,false); const auto job=find(state,operation);
        return export_result({job?StoreOutcome::loaded:state.state?StoreOutcome::not_initialized:state.outcome,state.file_error,
            job,false,job&&storage::config_branch_job_eligible(*state.state,*job)},std::move(credit));
    } catch (...) { return {StoreOutcome::recovery_required,platform::FileError::io}; }
}
BranchPrepareResult ConfigBranchPrepare::prepare(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    storage::ChangeContext context,storage::FileOperation op,const ConfigBranchRegistryFence* fence) {
    return prepare_impl(source,plan,std::move(context),op,false,fence);
}
BranchPrepareResult ConfigBranchPrepare::recover(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    storage::ChangeContext context,storage::FileOperation op,const ConfigBranchRegistryFence* fence) {
    return prepare_impl(source,plan,std::move(context),op,true,fence);
}
BranchPrepareResult ConfigBranchPrepare::prepare_impl(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    storage::ChangeContext context,storage::FileOperation op,bool recover,const ConfigBranchRegistryFence* fence) {
    try {
        auto credit=reserve_result(); if (!credit) { return export_result({},{}); }
        if (!live(op)) { return {StoreOutcome::cancelled}; }
        if (plan.source_branch_id!=bootstrap_.source_branch_id) { return {StoreOutcome::conflict}; }
        if (!source.current() || source.current()->version!=plan.expected_source) { return {StoreOutcome::conflict}; }
        auto state=load(op,!recover&&!fence);
        if (!state.state) { return {state.outcome,state.file_error}; }
        if (fence && (active_branch_id()!=fence->active_branch_id || !matches(*state.state,fence) ||
            !state.state->maintenance || state.state->maintenance->release ||
            !storage::config_branch_maintenance_matches(*state.state->maintenance,plan))) {
            return {StoreOutcome::conflict};
        }
        const auto previous=find(state,plan.operation_id);
        if (recover && !previous) { return {StoreOutcome::not_initialized}; }
        const auto index=registry_->abandonment();
        const auto note_target=[&](const storage::ConfigBranchRegistryState& current,platform::DurableFiles& files,
            storage::BranchAbandonmentTargetMode mode)->BranchPrepareResult {
            const auto measured=factory_->measure_retirement(plan.target_branch_id,files);
            const auto id=storage::branch_abandonment_identity(current.registry_id,plan);
            if(!id||measured.error!=platform::FileError::none){return {StoreOutcome::recovery_required,measured.error};}
            return {index->record_target(current,*id,
                {measured.container,measured.container_lock,measured.branch.root,measured.branch.owner_lock},op,mode)};
        };
        auto begun=registry_->begin(plan,context,op);
        if(begun.outcome==StoreOutcome::maintenance&&index&&recover&&previous&&!previous->prepared&&
            previous->plan==plan&&previous->context==context&&storage::config_branch_job_eligible(*state.state,*previous)){
            // Recover a provenance write only if its exact old/new digest and
            // any written prefix match the existing, locked target. A foreign
            // target or a staged cancellation cannot be adopted as a pin.
            auto pinned=factory_->open(plan.target_branch_id,BranchFilesMode::existing);
            if(pinned.error!=platform::FileError::none||!pinned.files){return {StoreOutcome::maintenance,pinned.error};}
            const auto noted=note_target(*state.state,*pinned.files,storage::BranchAbandonmentTargetMode::resume_staged);
            if(noted.outcome!=StoreOutcome::saved){return noted;}
            begun=registry_->begin(plan,context,op);
        }
        state=std::move(begun);
        if (state.outcome!=StoreOutcome::saved && state.outcome!=StoreOutcome::loaded) { return {state.outcome,state.file_error}; }
        const auto existing=find(state,plan.operation_id);
        if (!existing) { return {StoreOutcome::recovery_required}; }
        if (existing->prepared) { return export_result(verify(state,plan.operation_id,op),std::move(credit)); }
        // An unresolved existing plan is never automatically replayed into a
        // partial root. Recovery is explicit and must prove actual bytes first.
        if (!recover && state.outcome==StoreOutcome::loaded) { return export_result({StoreOutcome::commit_indeterminate,{},existing,false,true},std::move(credit)); }
        if (!live(op)) { return export_result({StoreOutcome::cancelled,{},existing},std::move(credit)); }
        auto files=factory_->open(plan.target_branch_id,recover?BranchFilesMode::existing:BranchFilesMode::create);
        if (files.error!=platform::FileError::none || !files.files) { return export_result({StoreOutcome::io_failed,files.error,existing},std::move(credit)); }
        bool restart_empty=false;
        if(record_target_){
            const auto measure=[&]{return factory_->measure_retirement(plan.target_branch_id,*files.files);};
            const auto before=measure();
            if(before.error!=platform::FileError::none){return {StoreOutcome::recovery_required,before.error};}
            const storage::BranchAbandonmentTarget pin{before.container,before.container_lock,before.branch.root,before.branch.owner_lock};
            const auto noted=record_target_(pin,recover,op);
            if(noted!=StoreOutcome::loaded&&noted!=StoreOutcome::saved){return {noted};}
            if(!live(op)){return {StoreOutcome::cancelled};}
            const auto after=measure();
            if(after.error!=platform::FileError::none||pin!=storage::BranchAbandonmentTarget{
                after.container,after.container_lock,after.branch.root,after.branch.owner_lock}){
                return {StoreOutcome::recovery_required,after.error};
            }
            if(recover){
                const auto entries=files.files->list("",1);
                // The Root pin may have committed immediately before a lost
                // acknowledgement. Restart only the untouched locked copy.
                restart_empty=entries.ok()&&entries.entries.size()==1&&entries.entries.front()==
                    platform::FileEntry{"owner.lock",false,0,pin.owner_lock};
            }
        }
        if(index&&!recover){
            const auto noted=note_target(*state.state,*files.files,storage::BranchAbandonmentTargetMode::record_new);
            if(noted.outcome!=StoreOutcome::loaded&&noted.outcome!=StoreOutcome::saved){
                return export_result({noted.outcome,noted.file_error,existing},std::move(credit));
            }
        }
        storage::FileConfigStore target(std::move(files.files),limits_);
        auto imported=recover&&!restart_empty?source.recover_prepared_branch(target,plan,context,op):source.prepare_branch(target,plan,context,op);
        if(restart_empty){imported.recovered=true;}
        if (imported.outcome!=StoreOutcome::saved) { return export_result({imported.outcome,imported.file_error,existing},std::move(credit)); }
        if (!live(op)) { return export_result({StoreOutcome::cancelled,{},existing},std::move(credit)); }
        state=registry_->prepared(plan.operation_id,imported,limits_,op);
        return export_result({state.outcome,state.file_error,find(state,plan.operation_id),state.outcome==StoreOutcome::saved,state.outcome==StoreOutcome::saved},std::move(credit));
    } catch (const std::bad_alloc&) { return {StoreOutcome::capacity}; }
      catch (...) { return {StoreOutcome::recovery_required,platform::FileError::io}; }
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::fence_reset(storage::ConfigBranchBarrier barrier,storage::FileOperation op) {
    auto state=load(op,false);
    return state.state?registry_->fence_reset(std::move(barrier),op):state;
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::hold_source(storage::FileConfigStore& source,std::uint64_t revision,
    const storage::ConfigBranchForkPlan& plan,storage::ChangeContext context,storage::FileOperation op,const ConfigBranchRegistryFence* fence) {
    if (plan.source_branch_id!=active_branch_id()||!source.current()||source.current()->version!=plan.expected_source) { return {StoreOutcome::conflict,{}, {}}; }
    auto state=load(op,!fence);
    if (state.state && fence && (active_branch_id()!=fence->active_branch_id ||
        !matches(*state.state,fence) || revision!=fence->revision)) {
        return {StoreOutcome::conflict,{},state.state};
    }
    return state.state?registry_->hold_source(revision,plan,std::move(context),op):state;
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::release_source(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    std::string_view operation,storage::ChangeContext context,storage::FileOperation op,const ConfigBranchRegistryFence* fence) {
    // After booting a child, release is registry-only; never open the parent store.
    if (plan.source_branch_id==active_branch_id()&&(!source.current()||source.current()->version!=plan.expected_source)) { return {StoreOutcome::conflict,{}, {}}; }
    auto state=load(op,false);
    if (state.state && fence && (active_branch_id()!=fence->active_branch_id || !matches(*state.state,fence))) {
        return {StoreOutcome::conflict,{},state.state};
    }
    return state.state?registry_->release_source(plan,operation,std::move(context),op):state;
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::roll_over(std::uint64_t revision,
        const storage::ConfigBranchSelectionDocument& selection,std::string_view checkpoint_sha256,
        std::span<const std::string> confirmed_retirements,storage::FileOperation op) {
    using platform::FileError;
    if (attached_.load()) { return {StoreOutcome::maintenance,FileError::locked,{}}; }
    try {
        auto state=load(op,false);
        if (!state.state||state.outcome!=StoreOutcome::loaded) { return state; }
        const auto failure=[&](StoreOutcome outcome,FileError error=FileError::none){
            return storage::ConfigBranchRegistryResult{outcome,error,state.state};
        };
        const auto& selected=selection.selections();
        if (selected.registry_id!=state.state->registry_id||std::ranges::none_of(selected.slots,[&](const auto& slot){
            return slot.branch_id==active_branch_id();
        })) { return failure(StoreOutcome::conflict); }
        if (!live(op)) { return failure(StoreOutcome::cancelled); }
        if (state.state->rollover&&state.state->rollover->checkpoint_sha256==checkpoint_sha256) {
            if (state.state->rollover->selection_sha256!=selection.sha256()||state.state->barrier||
                (state.state->maintenance&&!state.state->maintenance->release)) { return failure(StoreOutcome::conflict); }
        } else {
            if (revision!=state.state->revision) { return failure(StoreOutcome::conflict); }
            if (state.state->barrier||(state.state->maintenance&&!state.state->maintenance->release)||
                (state.state->rollover&&!state.state->rollover->pending.empty())) { return failure(StoreOutcome::maintenance); }
            if (confirmed_retirements.empty()||confirmed_retirements.size()>storage::config_branch_job_limit) {
                return failure(StoreOutcome::invalid_input);
            }
            storage::ConfigBranchRollover rollout{std::string(checkpoint_sha256),selection.sha256(),{},{},{}};
            std::set<std::string> seen;
            std::vector<storage::ConfigBranchRetirement> retired;
            for (const auto& id:confirmed_retirements) {
                if (!seen.insert(id).second) { return failure(StoreOutcome::invalid_input); }
                const auto job=std::ranges::find(state.state->jobs,id,[](const auto& entry)->const std::string&{
                    return entry.plan.job_id;
                });
                if (job==state.state->jobs.end()||!job->prepared||!storage::config_branch_job_eligible(*state.state,*job)) {
                    return failure(StoreOutcome::conflict);
                }
                const auto& plan=job->plan;
                if (std::ranges::any_of(selected.slots,[&](const auto& slot){return slot.branch_id==plan.target_branch_id;})) {
                    return failure(StoreOutcome::conflict);
                }
                const auto expected=storage::config_branch_target_version(plan,plan.expected_source.binding_id);
                if (!expected) { return failure(StoreOutcome::conflict); }
                auto opened=factory_->open(plan.target_branch_id,BranchFilesMode::existing);
                if (opened.error!=FileError::none||!opened.files) { return failure(StoreOutcome::recovery_required,opened.error); }
                const auto measured=factory_->measure_retirement(plan.target_branch_id,*opened.files);
                if (measured.error!=FileError::none) { return failure(StoreOutcome::recovery_required,measured.error); }
                storage::FileConfigStore obsolete(std::move(opened.files),job->prepared->limits);
                const auto actual=obsolete.open(plan.expected_source.binding_id);
                if (actual.outcome!=StoreOutcome::loaded||!actual.snapshot) { return failure(StoreOutcome::recovery_required,actual.file_error); }
                const auto& version=actual.snapshot->version;
                if (version.store_id!=expected->store_id||version.config_epoch!=expected->config_epoch||
                    version.revision<expected->revision||
                    (version.revision==expected->revision&&version.generation_id!=expected->generation_id)) {
                    return failure(StoreOutcome::conflict);
                }
                if (retired.empty()) { rollout.directory=measured.container; rollout.owner_lock=measured.container_lock; }
                if (rollout.directory!=measured.container||rollout.owner_lock!=measured.container_lock) { return failure(StoreOutcome::conflict); }
                retired.push_back({id,measured.branch});
            }
            state=registry_->roll_over(revision,selection,retired,std::move(rollout),op);
            if (!state.state||(state.outcome!=StoreOutcome::loaded&&state.outcome!=StoreOutcome::saved)) { return state; }
        }
        const auto& rollout=*state.state->rollover;
        for (const auto& item:rollout.pending) {
            if (!live(op)) { return failure(StoreOutcome::cancelled); }
            const auto removed=factory_->reclaim_retired(rollout,item,op);
            if (!removed.ok()) { return failure(removed.error==FileError::cancelled?StoreOutcome::cancelled:StoreOutcome::recovery_required,removed.error); }
        }
        return registry_->finish_rollover(checkpoint_sha256,op);
    } catch (...) { return {StoreOutcome::recovery_required,FileError::io,{}}; }
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::complete_reset(const storage::ConfigResetRecord& actual,storage::FileOperation op) {
    auto state=load(op,false);
    return state.state?registry_->complete_reset(actual,op):state;
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::retire_abandoned(const storage::BranchAbandonmentPermit& permit) {
    const auto index=registry_->abandonment();
    if(!index||index.get()!=&permit.index()){return {StoreOutcome::unsupported,{},{}};}
    return apply_abandonment(permit);
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::apply_abandonment(const storage::BranchAbandonmentPermit& permit) {
    if(attached_.load()){return {StoreOutcome::maintenance,platform::FileError::locked,{}};}
    const auto& record=permit.record();
    const auto op=permit.operation();
    auto state=load(op,false);
    if(state.outcome!=StoreOutcome::loaded||!state.state){return state;}
    const auto& current=*state.state;
    const auto job=find(state,record.identity.operation);
    const bool close_hold=record.pre_effect&&record.pre_effect->clear_source_hold;
    if(current.registry_id!=record.identity.registry||current.reset_epoch!=record.reset_epoch||
        current.reset_generation!=record.reset_generation||current.source_branch_id!=record.source_branch||
        active_branch_id()==record.identity.target_branch||
        (job&&(current.revision!=record.revision||storage::branch_abandonment_identity(current.registry_id,job->plan)!=record.identity||
            !storage::config_branch_can_abandon(current,job->plan,permit.selection(),close_hold)))||
        (!job&&(record.revision==UINT64_MAX||current.revision!=record.revision+1||(close_hold&&current.maintenance)))){
        return {StoreOutcome::conflict,{},state.state};
    }
    if(job&&job->prepared&&record.target){
        auto opened=factory_->open(job->plan.target_branch_id,BranchFilesMode::existing);
        if(opened.error==platform::FileError::none&&opened.files){
            const auto measured=factory_->measure_retirement(job->plan.target_branch_id,*opened.files);
            const auto& pin=*record.target;
            if(measured.error!=platform::FileError::none||measured.container!=pin.container||
                measured.container_lock!=pin.container_lock||measured.branch.root!=pin.root||measured.branch.owner_lock!=pin.owner_lock){
                return {StoreOutcome::conflict,measured.error,state.state};
            }
            storage::FileConfigStore target(std::move(opened.files),job->prepared->limits);
            const auto verified=target.verify_prepared_branch(job->plan,job->context,op);
            if(!verified.inventory||verified.inventory->inventory_sha256!=job->prepared->inventory_sha256){
                return {StoreOutcome::recovery_required,verified.file_error,state.state};
            }
        }else if(opened.error!=platform::FileError::missing){return {StoreOutcome::recovery_required,opened.error,state.state};}
    }
    if(job&&job->prepared&&!record.target){return {StoreOutcome::conflict,{},state.state};}
    const auto removed=factory_->reclaim_abandoned(record.identity.target_branch,record.target,op);
    if(!removed.ok()){
        return {removed.error==platform::FileError::cancelled?StoreOutcome::cancelled:StoreOutcome::recovery_required,removed.error,state.state};
    }
    return registry_->retire_abandoned(permit);
}
bool ConfigBranchPrepare::source_allowed(const storage::ConfigBranchRegistryState& state,const storage::ConfigVersion& source) const noexcept {
    if (state.barrier) { return false; }
    if (state.source_branch_id==bootstrap_.source_branch_id && state.source.store_id==source.store_id && state.source.config_epoch==source.config_epoch) { return true; }
    return std::any_of(state.jobs.begin(),state.jobs.end(),[&](const auto& job){return storage::config_branch_job_eligible(state,job)&&job.prepared&&
        job.plan.target_branch_id==bootstrap_.source_branch_id&&job.plan.target_store_id==source.store_id&&job.plan.target_config_epoch==source.config_epoch;});
}
} // namespace sbk::edge::manager
