#include <sbk_edge/manager/config_branch_prepare.hpp>
#include <algorithm>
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
    storage::ConfigBranchRegistryState bootstrap,storage::StoreLimits limits)
    :registry_(std::move(registry)),factory_(std::move(factory)),bootstrap_(std::move(bootstrap)),limits_(limits) {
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
    storage::ChangeContext context,storage::FileOperation op) {
    return prepare_impl(source,plan,std::move(context),op,false);
}
BranchPrepareResult ConfigBranchPrepare::recover(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    storage::ChangeContext context,storage::FileOperation op) {
    return prepare_impl(source,plan,std::move(context),op,true);
}
BranchPrepareResult ConfigBranchPrepare::prepare_impl(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    storage::ChangeContext context,storage::FileOperation op,bool recover) {
    try {
        auto credit=reserve_result(); if (!credit) { return export_result({},{}); }
        if (!live(op)) { return {StoreOutcome::cancelled}; }
        if (plan.source_branch_id!=bootstrap_.source_branch_id) { return {StoreOutcome::conflict}; }
        if (!source.current() || source.current()->version!=plan.expected_source) { return {StoreOutcome::conflict}; }
        auto state=load(op,!recover);
        if (!state.state) { return {state.outcome,state.file_error}; }
        if (recover && !find(state,plan.operation_id)) { return {StoreOutcome::not_initialized}; }
        state=registry_->begin(plan,context,op);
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
        storage::FileConfigStore target(std::move(files.files),limits_);
        const auto imported=recover?source.recover_prepared_branch(target,plan,context,op):source.prepare_branch(target,plan,context,op);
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
    const storage::ConfigBranchForkPlan& plan,storage::ChangeContext context,storage::FileOperation op) {
    if (plan.source_branch_id!=active_branch_id()||!source.current()||source.current()->version!=plan.expected_source) { return {StoreOutcome::conflict,{}, {}}; }
    auto state=load(op,true);
    return state.state?registry_->hold_source(revision,plan,std::move(context),op):state;
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::release_source(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan& plan,
    std::string_view operation,storage::ChangeContext context,storage::FileOperation op) {
    // After booting a child, release is registry-only; never open the parent store.
    if (plan.source_branch_id==active_branch_id()&&(!source.current()||source.current()->version!=plan.expected_source)) { return {StoreOutcome::conflict,{}, {}}; }
    auto state=load(op,false);
    return state.state?registry_->release_source(plan,operation,std::move(context),op):state;
}
storage::ConfigBranchRegistryResult ConfigBranchPrepare::complete_reset(const storage::ConfigResetRecord& actual,storage::FileOperation op) {
    auto state=load(op,false);
    return state.state?registry_->complete_reset(actual,op):state;
}
bool ConfigBranchPrepare::source_allowed(const storage::ConfigBranchRegistryState& state,const storage::ConfigVersion& source) const noexcept {
    if (state.barrier) { return false; }
    if (state.source_branch_id==bootstrap_.source_branch_id && state.source.store_id==source.store_id && state.source.config_epoch==source.config_epoch) { return true; }
    return std::any_of(state.jobs.begin(),state.jobs.end(),[&](const auto& job){return storage::config_branch_job_eligible(state,job)&&job.prepared&&
        job.plan.target_branch_id==bootstrap_.source_branch_id&&job.plan.target_store_id==source.store_id&&job.plan.target_config_epoch==source.config_epoch;});
}
} // namespace sbk::edge::manager
