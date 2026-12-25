#include <sbk_edge/manager/config_branch_ipc.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <iterator>
#include <openssl/evp.h>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sbk::edge::manager {
namespace {
namespace mc=ipc::manager_config;
using Clock=std::chrono::steady_clock;
using ipc::ErrorCode;
template<class T> bool nonzero(const T& value) { return std::any_of(value.begin(),value.end(),[](auto c){return c!=0;}); }
std::int64_t ns(Clock::time_point value) { return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count(); }
Clock::time_point at(std::int64_t value) { return Clock::time_point{std::chrono::nanoseconds{value}}; }
void release_admission(const char* stage,unsigned result,std::int64_t deadline_ns) noexcept {
    static std::atomic<unsigned> remaining{24};
    auto count=remaining.load(std::memory_order_relaxed);
    while(count&&!remaining.compare_exchange_weak(count,count-1,std::memory_order_relaxed)){}
    if(count){
        const auto left=std::chrono::duration_cast<std::chrono::microseconds>(at(deadline_ns)-Clock::now());
        (void)std::fprintf(stderr,"cow manager release ipc phase=%s result=%u request_us=%lld\n",
            stage,result,static_cast<long long>(left.count()));
    }
}
OwnerId owner_id(const ipc::Uuid& value) {
    OwnerId out{}; constexpr char digits[]="0123456789abcdef";
    for (std::size_t i=0;i<value.size();++i) { out[2*i]=digits[value[i]>>4U];out[2*i+1]=digits[value[i]&15U]; } return out;
}
template<std::size_t N> std::array<std::uint8_t,N> unhex(std::string_view value) {
    if (value.size()!=2*N) { throw std::invalid_argument("branch_ipc_identity"); }
    auto digit=[](char c)->unsigned {
        if (c>='0'&&c<='9') { return static_cast<unsigned>(c-'0'); }
        if (c>='a'&&c<='f') { return static_cast<unsigned>(c-'a'+10); }
        throw std::invalid_argument("branch_ipc_identity");
    };
    std::array<std::uint8_t,N> out{};
    for (std::size_t i=0;i<N;++i) { out[i]=static_cast<std::uint8_t>((digit(value[2*i])<<4U)|digit(value[2*i+1])); } return out;
}
ipc::ProfileHash digest(std::string_view value) {
    ipc::ProfileHash out{}; unsigned count=0;
    if (EVP_Digest(value.data(),value.size(),out.data(),&count,EVP_sha256(),nullptr)!=1 || count!=out.size()) {
        throw std::runtime_error("branch_ipc_hash");
    }
    return out;
}
OwnerAction action(mc::BranchAction value) {
    switch(value) {
    case mc::BranchAction::prepare:return OwnerAction::prepare_branch;
    case mc::BranchAction::recover:return OwnerAction::recover_branch;
    case mc::BranchAction::query:return OwnerAction::query_branch;
    case mc::BranchAction::hold_source:return OwnerAction::hold_branch_source;
    case mc::BranchAction::release_source:return OwnerAction::release_branch_source;
    case mc::BranchAction::query_maintenance:return OwnerAction::query_branch_maintenance;
    }
    throw std::invalid_argument("branch_ipc_action");
}
mc::Error error(OwnerOutcome value) {
    switch(value) {
    case OwnerOutcome::denied:return {ErrorCode::forbidden};
    case OwnerOutcome::busy:return {ErrorCode::busy};
    case OwnerOutcome::invalid:return {ErrorCode::bad_request};
    case OwnerOutcome::unsupported:return {ErrorCode::unsupported_operation};
    case OwnerOutcome::conflict:return {ErrorCode::view_changed};
    case OwnerOutcome::cancelled:return {ErrorCode::deadline_expired};
    case OwnerOutcome::capacity:return {ErrorCode::resource_limit};
    case OwnerOutcome::internal_error:return {ErrorCode::internal};
    default:return {ErrorCode::view_unavailable};
    }
}
mc::Version version(const storage::ConfigVersion& v) { return {unhex<16>(v.store_id),v.binding_id,unhex<16>(v.config_epoch),v.revision,unhex<16>(v.generation_id)}; }
storage::ConfigVersion version(const mc::Version& v) {
    return {std::string(id_text(owner_id(v.store))),v.binding,std::string(id_text(owner_id(v.epoch))),v.revision,std::string(id_text(owner_id(v.generation)))};
}
mc::BranchMaintenance maintenance(const OwnerResult& result) {
    if(!result.branch_maintenance||!result.branch_active_version){throw std::invalid_argument("branch_ipc_maintenance");}
    const auto& hold=*result.branch_maintenance;
    mc::BranchMaintenance out{unhex<16>(hold.operation_id),unhex<16>(hold.job_id),unhex<16>(hold.branch_id),unhex<16>(hold.context.actor_id),
        unhex<16>(hold.context.trace_id),unhex<16>(hold.reset_epoch),unhex<16>(result.branch_active_id),version(hold.expected),
        version(*result.branch_active_version),static_cast<mc::BranchChangeSource>(static_cast<unsigned>(hold.context.source)+1U),
        hold.reset_generation,result.branch_source_verified,{}};
    if(hold.release){out.release=mc::BranchMaintenanceRelease{unhex<16>(hold.release->operation_id),unhex<16>(hold.release->context.trace_id)};}
    return out;
}
mc::BranchRecord record(const OwnerResult& result) {
    const auto& job=*result.branch; const auto& plan=job.plan;
    mc::BranchRecord out{unhex<16>(plan.job_id),unhex<16>(job.context.trace_id),unhex<16>(plan.source_branch_id),
        unhex<16>(plan.target_branch_id),unhex<16>(job.reset_epoch),job.reset_generation,result.branch_eligible,result.branch_verified,{}};
    if (job.prepared) {
        const auto& p=*job.prepared; const auto& l=p.limits;
        mc::BranchPrepared value{unhex<32>(p.inventory_sha256),p.reserved_bytes,
            {l.document_bytes,l.generation_bytes,l.manifest_bytes,l.record_bytes,l.journal_bytes,l.retained_generations,
             l.operation_records,l.quota_bytes,l.free_space_floor_bytes},{},p.recovered};
        value.versions.reserve(p.versions.size()); for (const auto& v:p.versions) { value.versions.push_back(version(v)); }
        out.prepared=std::move(value);
    }
    return out;
}
class Adapter final : public mc::Handler {
    struct Write {
        std::weak_ptr<ConfigOwner> owner;
        ipc::Uuid operation{};
        OperationHandle completion;
    };
    struct Query {
        std::string principal;
        ipc::Uuid transport{},request{},producer{};
        mc::BranchRequest query;
        AuthContext auth;
        std::int64_t received{},deadline{};
        std::weak_ptr<ConfigOwner> owner;
        OperationHandle completion;
    };
public:
    explicit Adapter(ConfigBranchIpcOptions options):options_(std::move(options)) {
        writes_.reserve(config_branch_ipc_write_limit); queries_.reserve(config_branch_ipc_query_limit);
    }
    void tick(std::int64_t now) override {
        reap(now);
        if (options_.fallback) { options_.fallback->tick(now); }
    }
    void reap(std::int64_t now) {
        std::erase_if(writes_,[](const auto& w){return w.completion.result()!=nullptr || w.owner.expired();});
        const auto real=Clock::now();
        std::erase_if(queries_,[&](const auto& q){return now>=q.deadline || real>=at(q.deadline);});
    }
    void closed() noexcept override {
        queries_.clear(); // Native writes keep their quota/owner deadline through a transport restart.
        if (options_.fallback) { options_.fallback->closed(); }
    }
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx,const mc::Payload& payload) override {
        const auto* q=std::get_if<mc::BranchRequest>(&payload);
        if (!q) { return options_.fallback?options_.fallback->handle(ctx,payload):mc::Payload{mc::Error{ErrorCode::unsupported_operation}}; }
        try { return dispatch(ctx,*q); }
        catch(const std::bad_alloc&) { erase(ctx);return mc::Error{ErrorCode::resource_limit}; }
        catch(const std::invalid_argument&) { erase(ctx);return mc::Error{ErrorCode::bad_request}; }
        catch(...) { erase(ctx);return mc::Error{ErrorCode::internal}; }
    }
private:
    ConfigBranchIpcOptions options_;
    std::vector<Write> writes_;
    std::vector<Query> queries_;
    void erase(const mc::RequestContext& ctx) {
        std::erase_if(queries_,[&](const auto& q){return q.transport==ctx.transport_session && q.request==ctx.request_id;});
    }
    std::optional<mc::Payload> dispatch(const mc::RequestContext& ctx,const mc::BranchRequest& q) {
        const auto reject=[&](const char* stage,ErrorCode code){
            if(q.action==mc::BranchAction::release_source){release_admission(stage,static_cast<unsigned>(code),ctx.deadline_ns);}
            return mc::Error{code};
        };
        if (ctx.principal.empty() || ctx.principal.size()>64 || ctx.principal.find('\0')!=ctx.principal.npos ||
            !nonzero(ctx.transport_session) || !nonzero(ctx.request_id) || ctx.now_ns<0 || ctx.deadline_ns<=0 ||
            !nonzero(q.operation) || (q.plan_sha256 && !nonzero(*q.plan_sha256))) { return mc::Error{ErrorCode::bad_request}; }
        if (ctx.now_ns>=ctx.deadline_ns || Clock::now()>=at(ctx.deadline_ns)) { erase(ctx);return reject("entry_deadline",ErrorCode::deadline_expired); }
        if (ctx.deadline_ns-ctx.now_ns>ipc::limits::max_ttl_ns) { return mc::Error{ErrorCode::bad_request}; }
        reap(ctx.now_ns);
        const auto native=action(q.action);
        const auto auth=options_.authorize(ctx.principal,native);
        if (!auth || !valid_owner_id(auth->session)) { erase(ctx);return reject("principal",ErrorCode::forbidden); }
        const auto owner=options_.owner();
        if (!owner) { erase(ctx);return mc::Error{ErrorCode::view_unavailable}; }
        const auto stamp=owner->diagnostics();
        if (stamp.lifecycle!=OwnerLifecycle::running || !valid_owner_id(stamp.instance)) { erase(ctx);return mc::Error{ErrorCode::view_unavailable}; }
        if(!mc::source_maintenance_action(q.action)&&(q.registry_revision||q.active_expected)){return mc::Error{ErrorCode::bad_request};}
        if (q.action==mc::BranchAction::query||q.action==mc::BranchAction::query_maintenance) {
            if (q.trace || q.plan||q.registry_revision||q.active_expected) { return mc::Error{ErrorCode::bad_request}; }
            return query(ctx,q,*auth,owner,unhex<16>(id_text(stamp.instance)));
        }
        if (!q.trace || !nonzero(*q.trace) || !q.plan || q.plan->empty() || q.plan->size()>mc::branch_plan_cap || !q.plan_sha256) {
            return mc::Error{ErrorCode::bad_request};
        }
        auto plan=storage::decode_config_branch_plan(*q.plan);
        const auto canonical=plan?storage::encode_config_branch_plan(*plan):std::nullopt;
        if (!canonical || *canonical!=*q.plan || digest(*canonical)!=*q.plan_sha256||
            (q.action==mc::BranchAction::release_source?plan->operation_id==id_text(owner_id(q.operation)):plan->operation_id!=id_text(owner_id(q.operation)))) {
            return mc::Error{ErrorCode::bad_request};
        }
        if(mc::source_maintenance_action(q.action)&&(!q.active_expected||
            (q.action==mc::BranchAction::hold_source?!q.registry_revision:q.registry_revision!=0))) {return mc::Error{ErrorCode::bad_request};}
        if (writes_.size()>=config_branch_ipc_write_limit || std::any_of(writes_.begin(),writes_.end(),[&](const auto& w){return w.owner.lock()==owner && w.operation==q.operation;})) {
            return mc::Error{ErrorCode::busy};
        }
        OwnerRequest request; request.action=native;request.auth=*auth;request.operation_id=owner_id(q.operation);request.trace_id=owner_id(*q.trace);
        const auto expected=q.active_expected?version(*q.active_expected):plan->expected_source;
        request.expected=&expected;request.branch_plan=&*plan;request.deadline=Clock::now()+options_.execution_window;
        request.branch_registry_revision=q.registry_revision;
        const auto final=options_.authorize(ctx.principal,native);
        if (!final || final->session!=auth->session) { return reject("principal_recheck",ErrorCode::forbidden); }
        if (options_.owner()!=owner) { return mc::Error{ErrorCode::view_changed}; }
        if (Clock::now()>=at(ctx.deadline_ns)) { return reject("submit_deadline",ErrorCode::deadline_expired); }
        auto submitted=owner->submit(request);
        if(q.action==mc::BranchAction::release_source){
            release_admission(submitted.handle?"submit_handle":"submit_refused",static_cast<unsigned>(submitted.outcome),ctx.deadline_ns);
        }
        if (submitted.outcome!=OwnerOutcome::accepted || !submitted.handle) { return error(submitted.outcome); }
        writes_.push_back({owner,q.operation,std::move(submitted.handle)});
        return mc::BranchReply{q.action,q.operation,unhex<16>(id_text(stamp.instance)),ns(Clock::now()),mc::BranchDisposition::admitted,q.plan_sha256,{}};
    }
    std::optional<mc::Payload> query(const mc::RequestContext& ctx,const mc::BranchRequest& q,const AuthContext& auth,
                                   const std::shared_ptr<ConfigOwner>& owner,const ipc::Uuid& producer) {
        auto it=std::find_if(queries_.begin(),queries_.end(),[&](const auto& p){return p.transport==ctx.transport_session && p.request==ctx.request_id;});
        if (it!=queries_.end() && (it->principal!=ctx.principal || it->query!=q || it->auth.session!=auth.session || it->deadline!=ctx.deadline_ns)) {
            erase(ctx);return mc::Error{ErrorCode::forbidden};
        }
        if (it==queries_.end()) {
            if (queries_.size()>=config_branch_ipc_query_limit || std::any_of(writes_.begin(),writes_.end(),[&](const auto& w){return w.owner.lock()==owner;})) {
                return mc::Error{ErrorCode::busy};
            }
            Query pending{std::string(ctx.principal),ctx.transport_session,ctx.request_id,producer,q,auth,ctx.now_ns,ctx.deadline_ns,owner,{}};
            OwnerRequest request;request.action=action(q.action);request.auth=auth;request.operation_id=owner_id(q.operation);
            request.trace_id=owner_id(ctx.request_id);request.deadline=at(ctx.deadline_ns);
            auto submitted=owner->submit(request);
            if (submitted.outcome!=OwnerOutcome::accepted || !submitted.handle) { return error(submitted.outcome); }
            pending.completion=std::move(submitted.handle);queries_.push_back(std::move(pending));it=std::prev(queries_.end());
        }
        auto finish=[&](mc::Payload payload)->std::optional<mc::Payload>{queries_.erase(it);return std::optional<mc::Payload>{std::move(payload)};};
        if (it->owner.lock()!=owner || it->producer!=producer) { return finish(mc::Error{ErrorCode::view_changed}); }
        const auto* result=it->completion.result();if (!result) { return {}; }
        if (result->action!=action(q.action)) { return finish(mc::Error{ErrorCode::internal}); }
        if (!result->branch_admission) { return finish(error(result->outcome)); }
        if (!result->branch_admission->valid()) { return finish(mc::Error{ErrorCode::forbidden}); }
        const auto sampled=ns(result->branch_sampled_at);
        if (!valid_owner_id(result->branch_producer) || unhex<16>(id_text(result->branch_producer))!=producer ||
            sampled<it->received || sampled>ns(Clock::now())) { return finish(mc::Error{ErrorCode::view_changed}); }
        mc::BranchReply reply{q.action,q.operation,producer,sampled,mc::BranchDisposition::unknown,{}, {}};
        if(q.action==mc::BranchAction::query_maintenance) {
            reply.registry_revision=result->branch_registry_revision;
            if(result->branch_maintenance) {
                if(!result->branch_active_version){return finish(mc::Error{ErrorCode::view_unavailable});}
                reply.plan_sha256=unhex<32>(result->branch_maintenance->plan_sha256);
                if(q.plan_sha256&&q.plan_sha256!=reply.plan_sha256){return finish(mc::Error{ErrorCode::view_changed});}
                reply.maintenance=maintenance(*result);
                reply.disposition=result->outcome==OwnerOutcome::loaded?mc::BranchDisposition::observed:mc::BranchDisposition::indeterminate;
            } else if(result->outcome!=OwnerOutcome::loaded&&result->store_outcome!=storage::StoreOutcome::not_initialized) {return finish(error(result->outcome));}
        } else if (result->branch) {
            const auto& job=*result->branch; const auto canonical=storage::encode_config_branch_plan(job.plan);
            if (!canonical || job.plan.operation_id!=id_text(owner_id(q.operation))) { return finish(mc::Error{ErrorCode::internal}); }
            reply.plan_sha256=digest(*canonical);
            if (q.plan_sha256 && q.plan_sha256!=reply.plan_sha256) { return finish(mc::Error{ErrorCode::view_changed}); }
            if (job.prepared && unhex<32>(job.prepared->plan_sha256)!=*reply.plan_sha256) { return finish(mc::Error{ErrorCode::view_unavailable}); }
            reply.record=record(*result);
            reply.disposition=result->outcome==OwnerOutcome::loaded?mc::BranchDisposition::observed:mc::BranchDisposition::indeterminate;
            if (result->outcome!=OwnerOutcome::loaded) { reply.record->verified=false; }
        } else if (result->store_outcome!=storage::StoreOutcome::not_initialized) { return finish(error(result->outcome)); }
        const auto final=options_.authorize(ctx.principal,action(q.action));
        if (!final || final->session!=it->auth.session || !result->branch_admission->valid()) { return finish(mc::Error{ErrorCode::forbidden}); }
        if (options_.owner()!=owner || owner->diagnostics().lifecycle!=OwnerLifecycle::running) { return finish(mc::Error{ErrorCode::view_changed}); }
        if (Clock::now()>=at(it->deadline)) { return finish(mc::Error{ErrorCode::deadline_expired}); }
        return finish(std::move(reply));
    }
};
}
std::shared_ptr<mc::Handler> make_config_branch_ipc_adapter(ConfigBranchIpcOptions options) {
    if (!options.owner || !options.authorize || options.execution_window<=std::chrono::milliseconds::zero() ||
        options.execution_window>storage::config_branch_prepare_max_window) { throw std::invalid_argument("branch_ipc_options"); }
    return std::make_shared<Adapter>(std::move(options));
}
} // namespace sbk::edge::manager
