#include <sbk_edge/manager/linux/config_branch_broker.hpp>
#include <sbk_edge/manager/config_branch_prepare.hpp>
#include <sbk_edge/update/root_job_broker.hpp>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace sbk::edge::manager::linux {
namespace {
class RootObservation final : public AdmissionLease {
public:
    bool valid() const noexcept override {return true;}
};
void release_denied(const char* reason,long long lease_us=0) noexcept {
    static std::atomic<unsigned> remaining{24};
    auto count=remaining.load(std::memory_order_relaxed);
    while(count&&!remaining.compare_exchange_weak(count,count-1,std::memory_order_relaxed)){}
    if(count){(void)std::fprintf(stderr,"cow manager release authority phase=%s lease_us=%lld\n",reason,lease_us);}
}
std::optional<update::RootBranchWrite> writer_action(OwnerAction action) noexcept {
    switch(action){
        case OwnerAction::hold_branch_source:return update::RootBranchWrite::hold_source;
        case OwnerAction::prepare_branch:return update::RootBranchWrite::prepare;
        case OwnerAction::recover_branch:return update::RootBranchWrite::recover;
        case OwnerAction::release_branch_source:return update::RootBranchWrite::release_source;
        default:return {};
    }
}
}

class ConfigBranchBrokerAuthority::Writer final : public BranchPreparationLease {
public:
    Writer(std::shared_ptr<const update::RootJobBrokerLease> lease,const update::RootBranchWriteScope& scope)
        :lease_(std::move(lease)), scope_(scope), fence_{scope.registry_id,scope.reset_epoch,scope.active_branch_id,
            scope.reset_generation,scope.registry_revision} {}
    bool valid() const noexcept override {return lease_->writer_attached();}
    bool channel_live() const noexcept {return lease_->valid();}
    bool acknowledge() const noexcept {return lease_->acknowledge_writer_attachment();}
    bool registry_write_allowed() const noexcept override {return valid();}
    bool permits(const storage::ConfigBranchForkPlan& plan) const noexcept override {return valid()&&scope_.plan==plan;}
    bool source_maintenance_allowed(const storage::ConfigBranchForkPlan& plan) const noexcept override {
        return scope_.action==update::RootBranchWrite::hold_source&&permits(plan);
    }
    bool source_release_allowed(const storage::ConfigBranchForkPlan& plan) const noexcept override {
        return scope_.action==update::RootBranchWrite::release_source&&permits(plan);
    }
    const ConfigBranchRegistryFence* registry_fence() const noexcept override {return &fence_;}
    bool matches(update::RootBranchWrite action,const AuthorizationScope& request) const noexcept {
        const auto deny=[&](const char* reason) noexcept {
            if(action==update::RootBranchWrite::release_source){
                const auto left=std::chrono::duration_cast<std::chrono::microseconds>(
                    lease_->deadline()-std::chrono::steady_clock::now());
                release_denied(reason,static_cast<long long>(left.count()));
            }
            return false;
        };
        if(action!=scope_.action){return deny("action");}
        if(!request.branch_plan||!request.target){return deny("missing_scope");}
        if(id_text(request.branch_operation)!=scope_.operation_id){return deny("operation");}
        if(id_text(request.branch_trace)!=scope_.trace_id){return deny("trace");}
        if(*request.target!=scope_.active_version){return deny("version");}
        if(action==update::RootBranchWrite::hold_source&&request.branch_registry_revision!=scope_.registry_revision){return false;}
        if(!valid()){
            return deny(std::chrono::steady_clock::now()>=lease_->deadline()?"lease_expired":"lease_revoked_or_unattached");
        }
        return scope_.plan==*request.branch_plan||deny("plan");
    }
private:
    const std::shared_ptr<const update::RootJobBrokerLease> lease_;
    const update::RootBranchWriteScope scope_;
    const ConfigBranchRegistryFence fence_;
};

ConfigBranchBrokerAuthority::ConfigBranchBrokerAuthority(AuthContext root,OwnerId actor,std::shared_ptr<const OwnerAuthority> fallback)
    :root_(root),actor_(id_text(actor)),fallback_(std::move(fallback)),root_observation_(std::make_shared<RootObservation>()) {
    if(!valid_owner_id(root_.session)||!valid_owner_id(actor)||!fallback_){throw std::invalid_argument("branch_broker_authority");}
}
bool ConfigBranchBrokerAuthority::attach(std::shared_ptr<const update::RootJobBrokerLease> proof) noexcept {
    try{
        if(!proof||!proof->check_connection()){return false;}
        const auto* scope=proof->branch_write_scope();
        if(!scope||scope->actor_id!=actor_){return false;}
        auto previous=active_.load();
        if(previous&&previous->channel_live()){return false;}
        auto next=std::make_shared<const Writer>(std::move(proof),*scope);
        return next->channel_live()&&active_.compare_exchange_strong(previous,next)&&next->acknowledge();
    }catch(...){return false;}
}
std::optional<Authorization> ConfigBranchBrokerAuthority::authorize(const AuthContext& auth,const AuthorizationScope& scope) const {
    const auto action=writer_action(scope.action);
    if(!action){
        if(auth.session==root_.session&&(scope.action==OwnerAction::query_branch||scope.action==OwnerAction::query_branch_maintenance)){
            Authorization grant;
            grant.actor_id=actor_;
            grant.source=storage::ChangeSource::service;
            grant.lease=root_observation_;
            return grant;
        }
        auto grant=fallback_->authorize(auth,scope);
        if(grant){grant->branch_lease.reset();}
        return grant;
    }
    const auto lease=active_.load();
    if(auth.session!=root_.session||!lease){
        if(*action==update::RootBranchWrite::release_source){release_denied(auth.session!=root_.session?"principal":"missing_attachment");}
        return {};
    }
    if(!lease->matches(*action,scope)){return {};}
    Authorization grant;
    grant.actor_id=actor_;
    grant.source=storage::ChangeSource::service;
    grant.lease=lease;
    grant.branch_lease=lease;
    return grant;
}
} // namespace sbk::edge::manager::linux
