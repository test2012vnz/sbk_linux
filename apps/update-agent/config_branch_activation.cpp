#include <sbk_edge/update/config_branch_activation.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <limits>
#include <new>
#include <stdexcept>
#include <thread>

namespace sbk::edge::update {
namespace {
namespace mc=ipc::manager_config;
using Clock=std::chrono::steady_clock;
using storage::StoreOutcome;
constexpr auto capture_window=std::chrono::seconds(2);
constexpr auto max_age_ns=ipc::limits::snapshot_max_age_ns;
struct Failure {BranchActivationError error;};
void need(bool condition,BranchActivationError error=BranchActivationError::conflict){if(!condition){throw Failure{error};}}
template<class Bytes> bool nonzero(const Bytes& b){return std::any_of(b.begin(),b.end(),[](auto c){return c!=0;});}
bool hex(std::string_view s,std::size_t n){return s.size()==n&&s.find_first_not_of('0')!=s.npos&&s.find_first_not_of("0123456789abcdef")==s.npos;}
template<std::size_t N> std::array<std::uint8_t,N> unhex(std::string_view s){
    need(hex(s,2*N),BranchActivationError::invalid);std::array<std::uint8_t,N> out{};
    const auto digit=[](char c){return c<='9'?static_cast<unsigned>(c-'0'):static_cast<unsigned>(c-'a'+10);};
    for(std::size_t i=0;i<N;++i){out[i]=static_cast<std::uint8_t>((digit(s[2*i])<<4U)|digit(s[2*i+1]));}return out;
}
template<class Bytes> std::string text(const Bytes& b){
    constexpr char digits[]="0123456789abcdef";std::string out(2*b.size(),'0');
    for(std::size_t i=0;i<b.size();++i){out[2*i]=digits[b[i]>>4U];out[2*i+1]=digits[b[i]&15U];}return out;
}
ipc::ProfileHash hash(std::string_view raw){
    ipc::ProfileHash digest{};unsigned n=0;
    need(EVP_Digest(raw.data(),raw.size(),digest.data(),&n,EVP_sha256(),nullptr)==1&&n==digest.size(),BranchActivationError::unavailable);return digest;
}
std::int64_t ns(Clock::time_point value){return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count();}
mc::Version wire(const storage::ConfigVersion& v){return {unhex<16>(v.store_id),v.binding_id,unhex<16>(v.config_epoch),v.revision,unhex<16>(v.generation_id)};}
bool limits(const mc::BranchPrepared& p){
    const auto& l=p.limits;const storage::StoreLimits cap;
    return p.reserved_bytes&&nonzero(p.inventory)&&l.document_bytes&&l.document_bytes<=cap.document_bytes&&
        l.generation_bytes&&l.generation_bytes<=cap.generation_bytes&&l.manifest_bytes&&l.manifest_bytes<=cap.manifest_bytes&&
        l.record_bytes&&l.record_bytes<=cap.record_bytes&&l.journal_bytes&&l.journal_bytes<=cap.journal_bytes&&
        l.retained_generations&&l.retained_generations<=storage::file_config_max_generations&&
        p.versions.size()<l.retained_generations&&l.operation_records&&l.operation_records<=cap.operation_records&&
        l.quota_bytes&&l.quota_bytes<=cap.quota_bytes&&p.reserved_bytes<=l.quota_bytes&&l.free_space_floor_bytes&&l.free_space_floor_bytes<=l.quota_bytes;
}
void verify(const mc::BranchReply& reply,const storage::ConfigBranchForkPlan& plan,const ipc::ProfileHash& digest,std::string_view& stage){
    stage="record.envelope";
    need(reply.action==mc::BranchAction::query&&reply.operation==unhex<16>(plan.operation_id)&&nonzero(reply.producer)&&
        reply.disposition==mc::BranchDisposition::observed&&reply.plan_sha256==digest&&reply.record,BranchActivationError::unavailable);
    const auto& record=*reply.record;
    stage="record.flags";
    need(record.eligible&&record.verified&&record.prepared&&record.reset_generation&&nonzero(record.reset_epoch));
    stage="record.scope";
    need(record.job==unhex<16>(plan.job_id)&&record.source_branch==unhex<16>(plan.source_branch_id)&&record.target_branch==unhex<16>(plan.target_branch_id));
    stage="record.limits";
    need(limits(*record.prepared)&&record.prepared->versions.size()==plan.bindings.size());
    stage="record.versions";
    for(const auto& binding:plan.bindings){
        const auto expected=storage::config_branch_target_version(plan,binding.binding_id);need(expected.has_value());
        need(std::find(record.prepared->versions.begin(),record.prepared->versions.end(),wire(*expected))!=record.prepared->versions.end());
    }
}
void verify_source(const mc::BranchReply& reply,const storage::ConfigBranchForkPlan& plan,const ipc::ProfileHash& digest){
    need(reply.action==mc::BranchAction::query_maintenance&&reply.operation==unhex<16>(plan.operation_id)&&nonzero(reply.producer)&&
        reply.disposition==mc::BranchDisposition::observed&&reply.plan_sha256==digest&&reply.registry_revision>1&&reply.maintenance&&!reply.record,
        BranchActivationError::unavailable);
    const auto& hold=*reply.maintenance;
    need(hold.source_verified&&!hold.release&&hold.operation==unhex<16>(plan.operation_id)&&hold.job==unhex<16>(plan.job_id)&&
        hold.source_branch==unhex<16>(plan.source_branch_id)&&hold.active_branch==hold.source_branch&&hold.expected==wire(plan.expected_source)&&
        hold.active==hold.expected&&nonzero(hold.actor)&&nonzero(hold.trace)&&nonzero(hold.reset_epoch)&&hold.reset_generation);
}
void verify_writer_observation(const mc::BranchReply& reply,const RootBranchWriteScope& scope){
    if(reply.record){
        need(reply.record->trace==unhex<16>(scope.trace_id)&&reply.record->reset_epoch==unhex<16>(scope.reset_epoch)&&
            reply.record->reset_generation==scope.reset_generation);
        return;
    }
    need(reply.maintenance.has_value(),BranchActivationError::unavailable);
    const auto& maintenance=*reply.maintenance;
    need(maintenance.operation==unhex<16>(scope.plan.operation_id)&&maintenance.job==unhex<16>(scope.plan.job_id)&&
        maintenance.source_branch==unhex<16>(scope.plan.source_branch_id)&&maintenance.actor==unhex<16>(scope.actor_id)&&
        maintenance.source==mc::BranchChangeSource::service&&maintenance.reset_epoch==unhex<16>(scope.reset_epoch)&&
        maintenance.reset_generation==scope.reset_generation&&maintenance.active_branch==unhex<16>(scope.active_branch_id)&&
        maintenance.expected==wire(scope.plan.expected_source)&&maintenance.active==wire(scope.active_version)&&
        reply.registry_revision>=scope.registry_revision);
    if(scope.action==RootBranchWrite::release_source){
        need(maintenance.release.has_value(),BranchActivationError::unavailable);
        need(maintenance.release->operation==unhex<16>(scope.operation_id)&&maintenance.release->trace==unhex<16>(scope.trace_id));
    }else{
        need(!maintenance.release&&maintenance.trace==unhex<16>(scope.trace_id));
    }
}
void verify_released_source(const mc::BranchReply& reply,const RootBranchWriteScope& scope,const ipc::ProfileHash& digest){
    need(reply.action==mc::BranchAction::query_maintenance&&reply.operation==unhex<16>(scope.plan.operation_id)&&
        nonzero(reply.producer)&&reply.disposition==mc::BranchDisposition::observed&&reply.plan_sha256==digest&&
        reply.registry_revision>1&&reply.maintenance&&!reply.record,BranchActivationError::unavailable);
    if (!reply.maintenance->release && scope.active_branch_id==scope.plan.source_branch_id) {
        // On a proven fallback the Manager still serves the held source. The
        // exact live hold is evidence for the first release, never a receipt.
        verify_source(reply,scope.plan,digest);
    } else {
        need(!reply.maintenance->source_verified);
    }
}
Clock::time_point command_deadline(const UpdateWindow& window){
    const auto start=Clock::now();
    const auto sample=window.sample();
    need(sample.has_value(),BranchActivationError::expired);
    const auto left=window.deadline_ms-sample->monotonic_ms;
    need(left>1,BranchActivationError::expired);
    return start+std::min<std::chrono::milliseconds>(capture_window,std::chrono::milliseconds(left-1));
}
mc::BranchAction writer_action(RootBranchWrite choice){
    switch(choice){
        case RootBranchWrite::hold_source:return mc::BranchAction::hold_source;
        case RootBranchWrite::prepare:return mc::BranchAction::prepare;
        case RootBranchWrite::recover:return mc::BranchAction::recover;
        case RootBranchWrite::release_source:return mc::BranchAction::release_source;
    }
    throw Failure{BranchActivationError::invalid};
}
BranchActivationError failure(const ipc::Result<mc::Message>& result){
    if(result.error){switch(*result.error){
        case ipc::CodecError::deadline_expired:return BranchActivationError::expired;
        case ipc::CodecError::clock_unavailable:case ipc::CodecError::clock_mismatch:case ipc::CodecError::clock_discontinuity:return BranchActivationError::clock;
        case ipc::CodecError::server_changed:case ipc::CodecError::view_changed:return BranchActivationError::conflict;
        case ipc::CodecError::allocation_failed:case ipc::CodecError::resource_limit:return BranchActivationError::capacity;
        default:return BranchActivationError::unavailable;
    }}
    const auto* error=result.value?std::get_if<mc::Error>(&result.value->payload):nullptr;
    if(error&&error->code==ipc::ErrorCode::forbidden){return BranchActivationError::denied;}
    if(error&&error->code==ipc::ErrorCode::view_changed){return BranchActivationError::conflict;}
    return BranchActivationError::unavailable;
}
}
struct PreparedBranchClockState {std::atomic<bool> live{true};std::atomic<std::uint64_t> sequence{};};
PreparedBranchObservation::PreparedBranchObservation(mc::BranchReply reply,ipc::Uuid boot,std::int64_t until,
    std::shared_ptr<PreparedBranchClockState> state,std::uint64_t sequence)
    :reply_(std::move(reply)),boot_(boot),until_ns_(until),state_(std::move(state)),sequence_(sequence) {}
bool PreparedBranchObservation::provenance_live() const noexcept {return state_->live.load()&&state_->sequence.load()==sequence_;}
bool PreparedBranchObservation::valid() const noexcept {return provenance_live()&&ns(Clock::now())<until_ns_;}
struct BranchProofTransport {
    std::shared_ptr<PreparedBranchClockState> state=std::make_shared<PreparedBranchClockState>();
    std::shared_ptr<const platform::linux::HostClockSource> source;
    std::unique_ptr<mc::Client> client;
    ipc::ClockGuard guard;
    std::optional<platform::linux::HostClockSample> identity;
    std::optional<ipc::Uuid> producer;
    std::int64_t sampled{-1};
    platform::linux::HostClockSample sample(){
        need(state->live.load(),BranchActivationError::clock);
        for(unsigned i=0;i<3;++i){const auto now=source->sample();if(!now||!now->namespace_inode||!nonzero(now->boot)){continue;}
            if(identity&&(now->boot!=identity->boot||now->namespace_device!=identity->namespace_device||now->namespace_inode!=identity->namespace_inode||now->monotonic_before_ns<identity->monotonic_after_ns)){break;}
            if(guard.observe({now->monotonic_before_ns,now->boottime_ns,now->monotonic_after_ns})){if(guard.discontinuity_latched()){break;}continue;}
            identity=*now;return *now;
        }state->live.store(false);throw Failure{BranchActivationError::clock};
    }
    std::uint64_t advance(){const auto sequence=state->sequence.fetch_add(1)+1;
        if(!sequence){state->live.store(false);throw Failure{BranchActivationError::capacity};}return sequence;}
    void open(mc::ClientOptions options,bool maintenance){
        source=options.clock?options.clock:std::make_shared<platform::linux::LinuxHostClock>();options.clock=source;options.offer_config_branches=true;
        if(maintenance){options.offer_source_maintenance=true;}
        for(const auto feature:{mc::config_branches_v1,maintenance?mc::source_maintenance_v1:mc::config_branches_v1}){
            if(std::find(options.required_features.begin(),options.required_features.end(),feature)==options.required_features.end()){options.required_features.emplace_back(feature);}
        }
        client=std::make_unique<mc::Client>(std::move(options));
    }
    void pin_producer(const mc::BranchReply& reply){
        if(producer&&*producer!=reply.producer){state->live.store(false);throw Failure{BranchActivationError::conflict};}
        producer=reply.producer;
        sampled=reply.sampled_ns;
    }
};
namespace {
void check_response(const ipc::Result<mc::Message>& result,const platform::linux::HostClockSample& after){
    need(result.value&&result.value->header.host_boot==after.boot&&result.value->header.clock.mode==ipc::ClockMode::time_namespace&&
        result.value->header.clock.namespace_device==after.namespace_device&&
        result.value->header.clock.namespace_inode==after.namespace_inode,BranchActivationError::clock);
}
struct BranchProofCapture {
    BranchActivationError error{BranchActivationError::unavailable};
    std::optional<mc::BranchReply> reply;
    ipc::Uuid boot{};
    std::int64_t until{};
    std::uint64_t sequence{};
    std::string_view stage{};
};
BranchProofCapture capture_proof(BranchProofTransport& p,const storage::ConfigBranchForkPlan& plan,Clock::time_point requested,
    std::stop_token stop,bool maintenance,bool advance=true,const RootBranchWriteScope* writer=nullptr) noexcept {
    std::string_view stage="admission";
    try{
        const auto sequence=advance?p.advance():p.state->sequence.load();need(!stop.stop_requested(),BranchActivationError::cancelled);
        const auto raw=storage::encode_config_branch_plan(plan);need(raw.has_value(),BranchActivationError::invalid);const auto digest=hash(*raw);
        const auto deadline=std::min(requested,Clock::now()+capture_window);need(Clock::now()<deadline,BranchActivationError::expired);
        stage="clock.before";const auto before=p.sample();stage="query";
        const auto result=p.client->call(mc::BranchRequest{maintenance?mc::BranchAction::query_maintenance:mc::BranchAction::query,
            unhex<16>(plan.operation_id),{}, {},digest},deadline);
        need(!stop.stop_requested(),BranchActivationError::cancelled);const auto after=p.sample();
        stage="reply";const auto* reply=result.value?std::get_if<mc::BranchReply>(&result.value->payload):nullptr;need(reply!=nullptr,failure(result));
        check_response(result,after);
        stage="receipt";
        if(maintenance){
            if(writer&&writer->action==RootBranchWrite::release_source){verify_released_source(*reply,*writer,digest);}
            else{verify_source(*reply,plan,digest);}
        }else{verify(*reply,plan,digest,stage);}
        if(writer){verify_writer_observation(*reply,*writer);}
        stage="sample";
        need(reply->sampled_ns>=before.monotonic_after_ns&&reply->sampled_ns>=p.sampled&&reply->sampled_ns<=after.monotonic_after_ns,BranchActivationError::expired);
        need(reply->sampled_ns<=std::numeric_limits<std::int64_t>::max()-max_age_ns,BranchActivationError::invalid);
        stage="expiry";const auto until=std::min(reply->sampled_ns+max_age_ns-ipc::limits::age_guard_ns,ns(deadline));need(after.monotonic_after_ns<until&&ns(Clock::now())<until,BranchActivationError::expired);
        need(!stop.stop_requested(),BranchActivationError::cancelled);
        p.pin_producer(*reply);
        return {BranchActivationError::none,*reply,after.boot,until,sequence,{}};
    }catch(const Failure& e){return {e.error,{}, {},0,0,stage};}catch(const std::bad_alloc&){return {BranchActivationError::capacity,{}, {},0,0,stage};}
     catch(...){return {BranchActivationError::invalid,{}, {},0,0,stage};}
}
}
struct PreparedBranchClient::Impl:BranchProofTransport {};
struct SourceMaintenanceClient::Impl:BranchProofTransport {};
PreparedBranchClient::PreparedBranchClient(mc::ClientOptions options):impl_(std::make_unique<Impl>()){
    impl_->open(std::move(options),false);
}
PreparedBranchClient::~PreparedBranchClient(){stop();}
void PreparedBranchClient::stop() noexcept {impl_->state->live.store(false);impl_->client->stop();}
PreparedBranchCapture PreparedBranchClient::capture(const storage::ConfigBranchForkPlan& plan,Clock::time_point requested,std::stop_token stop) noexcept {
    auto captured=capture_proof(*impl_,plan,requested,stop,false);
    if(!captured.reply){return {captured.error,{},captured.stage};}
    try{
        auto observation=std::shared_ptr<const PreparedBranchObservation>(new PreparedBranchObservation(std::move(*captured.reply),captured.boot,captured.until,impl_->state,captured.sequence));
        return {BranchActivationError::none,std::move(observation)};
    }catch(...){return {BranchActivationError::capacity,{},"observation"};}
}
BranchActivationError PreparedBranchClient::check(const PreparedBranchObservation& observation) noexcept {
    try{need(observation.state_==impl_->state&&observation.valid(),BranchActivationError::expired);const auto now=impl_->sample();
        need(now.boot==observation.boot_&&now.monotonic_after_ns>=observation.reply_.sampled_ns&&now.monotonic_after_ns<observation.until_ns_,BranchActivationError::expired);
        need(observation.valid(),BranchActivationError::expired);return BranchActivationError::none;
    }catch(const Failure& e){return e.error;}catch(...){impl_->state->live.store(false);return BranchActivationError::clock;}
}
SourceMaintenanceObservation::SourceMaintenanceObservation(mc::BranchReply reply,ipc::Uuid boot,std::int64_t until,
    std::shared_ptr<PreparedBranchClockState> state,std::uint64_t sequence)
    :reply_(std::move(reply)),boot_(boot),until_ns_(until),state_(std::move(state)),sequence_(sequence) {}
bool SourceMaintenanceObservation::provenance_live() const noexcept {return state_->live.load()&&state_->sequence.load()==sequence_;}
bool SourceMaintenanceObservation::valid() const noexcept {return provenance_live()&&ns(Clock::now())<until_ns_;}
SourceMaintenanceClient::SourceMaintenanceClient(mc::ClientOptions options):impl_(std::make_unique<Impl>()){impl_->open(std::move(options),true);}
SourceMaintenanceClient::~SourceMaintenanceClient(){stop();}
void SourceMaintenanceClient::stop() noexcept {impl_->state->live.store(false);impl_->client->stop();}
ipc::Result<mc::Message> SourceMaintenanceClient::call(mc::BranchRequest request,Clock::time_point deadline,std::stop_token stop) noexcept {
    try{
        (void)impl_->advance();need(!stop.stop_requested()&&Clock::now()<deadline,BranchActivationError::cancelled);(void)impl_->sample();
        auto result=impl_->client->call(std::move(request),deadline);(void)impl_->sample();
        if(stop.stop_requested()){return {{},ipc::CodecError::deadline_expired};}return result;
    }catch(const Failure& e){return {{},e.error==BranchActivationError::clock?ipc::CodecError::clock_discontinuity:
        e.error==BranchActivationError::capacity?ipc::CodecError::resource_limit:ipc::CodecError::deadline_expired};}
     catch(const std::bad_alloc&){return {{},ipc::CodecError::allocation_failed};}catch(...){return {{},ipc::CodecError::invalid_message};}
}
SourceMaintenanceCapture SourceMaintenanceClient::capture(const storage::ConfigBranchForkPlan& plan,Clock::time_point requested,std::stop_token stop) noexcept {
    auto captured=capture_proof(*impl_,plan,requested,stop,true);
    if(!captured.reply){return {captured.error,{},captured.stage};}
    try{
        auto observation=std::shared_ptr<const SourceMaintenanceObservation>(new SourceMaintenanceObservation(std::move(*captured.reply),captured.boot,
            captured.until,impl_->state,captured.sequence));return {BranchActivationError::none,std::move(observation)};
    }catch(...){return {BranchActivationError::capacity,{},"observation"};}
}
RootBranchCommandResult SourceMaintenanceClient::observe(const RootBranchWriteScope& scope,const UpdateWindow& window) noexcept {
    try{
        const auto action=writer_action(scope.action);
        const bool maintenance=mc::source_maintenance_action(action);
        const auto deadline=command_deadline(window);
        using namespace std::chrono_literals;
        while(!window.stop.stop_requested()&&Clock::now()<deadline&&window.live()){
            const auto captured=capture_proof(*impl_,scope.plan,std::min(deadline,Clock::now()+200ms),window.stop,maintenance,true,&scope);
            if(captured.reply){
                auto revision=captured.reply->registry_revision;
                if(!maintenance){
                    const auto held=capture_proof(*impl_,scope.plan,deadline,window.stop,true,true,&scope);
                    if(!held.reply){return {RootBranchCommandState::indeterminate,held.error};}
                    revision=held.reply->registry_revision;
                }
                return {RootBranchCommandState::observed,BranchActivationError::none,RootJobBrokerError::none,captured.reply,revision};
            }
            if(captured.error!=BranchActivationError::unavailable&&captured.error!=BranchActivationError::expired){
                return {RootBranchCommandState::indeterminate,captured.error};
            }
            std::this_thread::sleep_for(5ms);
        }
        return {RootBranchCommandState::indeterminate,window.stop.stop_requested()?BranchActivationError::cancelled:BranchActivationError::expired};
    }catch(const Failure& e){return {RootBranchCommandState::indeterminate,e.error};}
     catch(...){return {RootBranchCommandState::indeterminate,BranchActivationError::unavailable};}
}

RootBranchCommandResult SourceMaintenanceClient::dispatch(const RootJobBrokerLease& lease,const UpdateWindow& window) noexcept {
    bool submitted=false;
    bool release=false;
    const auto entered=Clock::now();
    auto previous_probe=entered;
    std::string_view stage="scope", probe_stage="none";
    const auto report=[&](BranchActivationError error) noexcept {
        const auto now=Clock::now();
        const auto guest=window.clock.now();
        const auto us=[](auto value){return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(value).count());};
        (void)std::fprintf(stderr,"cow %s dispatch stage=%.*s probe=%.*s code=%u elapsed_us=%lld probe_us=%lld lease_us=%lld root_ms=%lld live=%u stop=%u submitted=%u\n",
            release?"release":"branch",static_cast<int>(stage.size()),stage.data(),static_cast<int>(probe_stage.size()),probe_stage.data(),static_cast<unsigned>(error),
            us(now-entered),us(previous_probe-entered),us(lease.deadline()-now),
            static_cast<long long>(guest ? window.deadline_ms-guest->monotonic_ms : 0),unsigned(guest&&window.contains(*guest)),
            unsigned(window.stop.stop_requested()),unsigned(submitted));
    };
    try{
        const auto* scope=lease.issued_branch_write_scope();
        release=scope&&scope->action==RootBranchWrite::release_source;
        need(scope&&lease.check_connection(),BranchActivationError::denied);
        const auto action=writer_action(scope->action);
        const bool maintenance=mc::source_maintenance_action(action);
        stage="command_deadline";
        const auto deadline=std::min(command_deadline(window),lease.deadline());
        if(release){
            stage="existing_release";
            const auto existing=capture_proof(*impl_,scope->plan,
                std::min(deadline,Clock::now()+std::chrono::milliseconds(250)),window.stop,true,true,scope);
            previous_probe=Clock::now();
            probe_stage=existing.stage.empty() ? std::string_view{"observed"} : existing.stage;
            if(existing.reply){return {RootBranchCommandState::observed,BranchActivationError::none,RootJobBrokerError::none,existing.reply,existing.reply->registry_revision};}
            need(existing.error==BranchActivationError::unavailable||existing.error==BranchActivationError::expired,existing.error);
        }
        if(!maintenance){
            const auto held=capture_proof(*impl_,scope->plan,deadline,window.stop,true,true,scope);
            need(held.reply.has_value(),held.error);
            need(held.reply->registry_revision==scope->registry_revision);
        }
        const auto raw=storage::encode_config_branch_plan(scope->plan);
        need(raw.has_value(),BranchActivationError::invalid);
        const auto digest=hash(*raw);
        mc::BranchRequest request{action,unhex<16>(scope->operation_id),unhex<16>(scope->trace_id),*raw,digest};
        if(maintenance){request.active_expected=wire(scope->active_version);}
        if(action==mc::BranchAction::hold_source){request.registry_revision=scope->registry_revision;}
        (void)impl_->advance();
        const auto before=impl_->sample();
        stage="authorize";
        need(lease.check_branch_write(window),BranchActivationError::expired);
        stage="submit_deadline";
        need(Clock::now()<deadline,BranchActivationError::expired);
        stage="submit";
        submitted=true;
        const auto reply=impl_->client->call(request,deadline);
        const auto after=impl_->sample();
        if(reply.value){
            check_response(reply,after);
            if(const auto* denied=std::get_if<mc::Error>(&reply.value->payload)){
                const auto reason=denied->code==ipc::ErrorCode::forbidden?BranchActivationError::denied:
                    denied->code==ipc::ErrorCode::bad_request?BranchActivationError::invalid:failure(reply);
                stage="manager_rejected";
                report(reason);
                return {RootBranchCommandState::rejected,reason};
            }
            const auto* accepted=std::get_if<mc::BranchReply>(&reply.value->payload);
            need(accepted&&accepted->action==action&&accepted->operation==request.operation&&accepted->plan_sha256==digest&&
                accepted->disposition==mc::BranchDisposition::admitted&&nonzero(accepted->producer)&&
                accepted->sampled_ns>=before.monotonic_after_ns&&accepted->sampled_ns>=impl_->sampled&&
                accepted->sampled_ns<=after.monotonic_after_ns,BranchActivationError::conflict);
            impl_->pin_producer(*accepted);
        }
        // One command at most. An acknowledgement loss is resolved by reading
        // the operation record and hold/release, never by replaying a write.
        stage="observe";
        auto observed=observe(*scope,window);
        if(observed.state!=RootBranchCommandState::observed){report(observed.error);}
        return observed;
    }catch(const Failure& e){
        report(e.error);
        return {submitted?RootBranchCommandState::indeterminate:RootBranchCommandState::not_sent,e.error};
    }catch(...){
        report(BranchActivationError::unavailable);
        return {submitted?RootBranchCommandState::indeterminate:RootBranchCommandState::not_sent,BranchActivationError::unavailable};
    }
}

RootBranchCommandResult execute_root_branch_write(int fd,RootJobBrokerPeer peer,RootConfigPublisher& publisher,
    std::shared_ptr<const RootConfigReservation> metadata,std::shared_ptr<RootJobRecordSession> records,
    RootBranchWriteScope scope,RootBranchReaders readers,SourceMaintenanceClient& manager,const UpdateWindow& window,
    RootBranchPreflight preflight) noexcept {
    const auto issued=issue_root_branch_write_lease(fd,peer,publisher,std::move(metadata),std::move(records),
        std::move(scope),std::move(readers),window,preflight);
    if(!issued.lease){
        const auto error=issued.error==RootJobBrokerError::denied?BranchActivationError::denied:
            issued.error==RootJobBrokerError::invalid?BranchActivationError::invalid:
            issued.error==RootJobBrokerError::expired?BranchActivationError::expired:BranchActivationError::unavailable;
        return {RootBranchCommandState::not_sent,error,issued.error};
    }
    return manager.dispatch(*issued.lease,window);
}
BranchActivationError SourceMaintenanceClient::check(const SourceMaintenanceObservation& observation) noexcept {
    try{need(observation.state_==impl_->state&&observation.valid(),BranchActivationError::expired);const auto now=impl_->sample();
        need(now.boot==observation.boot_&&now.monotonic_after_ns>=observation.reply_.sampled_ns&&now.monotonic_after_ns<observation.until_ns_,BranchActivationError::expired);
        need(observation.valid(),BranchActivationError::expired);return BranchActivationError::none;
    }catch(const Failure& e){return e.error;}catch(...){impl_->state->live.store(false);return BranchActivationError::clock;}
}
BranchActivationError SourceMaintenanceClient::recheck(const SourceMaintenanceObservation& observation,const storage::ConfigBranchForkPlan& plan,
    Clock::time_point deadline,std::stop_token stop) noexcept {
    const auto invalidate=[&]{if(impl_->state->sequence.fetch_add(1)==std::numeric_limits<std::uint64_t>::max()){impl_->state->live.store(false);}};
    try{
        need(observation.state_==impl_->state&&observation.valid(),BranchActivationError::expired);
        const auto captured=capture_proof(*impl_,plan,std::min(deadline,Clock::time_point{std::chrono::nanoseconds{observation.until_ns_}}),stop,true,false);
        need(captured.reply.has_value(),captured.error);
        need(captured.boot==observation.boot_&&captured.reply->producer==observation.reply_.producer&&
            captured.reply->maintenance==observation.reply_.maintenance&&captured.reply->registry_revision==observation.reply_.registry_revision);
        need(observation.valid(),BranchActivationError::expired);return BranchActivationError::none;
    }catch(const Failure& e){invalidate();return e.error;}catch(...){invalidate();return BranchActivationError::unavailable;}
}
namespace {
bool consistent(const PreparedBranchObservation& prepared,const SourceMaintenanceObservation& source) noexcept {
    const auto& p=prepared.reply();const auto& s=source.reply();
    return p.record&&s.maintenance&&p.producer==s.producer&&prepared.boot()==source.boot()&&p.plan_sha256==s.plan_sha256&&
        p.record->job==s.maintenance->job&&p.record->source_branch==s.maintenance->source_branch&&
        p.record->trace==s.maintenance->trace&&p.record->reset_epoch==s.maintenance->reset_epoch&&
        p.record->reset_generation==s.maintenance->reset_generation;
}
bool allowed(const ConfigBranchActivationBinding& binding,const storage::ConfigBranchForkPlan& plan,
    const ConfigBranchActivationLease& lease,const PreparedBranchObservation& proof,const SourceMaintenanceObservation& source,const UpdateWindow& window) noexcept {
    return window.live()&&proof.valid()&&source.valid()&&consistent(proof,source)&&lease.valid()&&lease.permits(binding,plan,proof,source)&&
        window.live()&&proof.valid()&&source.valid();
}
struct Admission {
    const ConfigBranchActivationBinding& binding;const storage::ConfigBranchForkPlan& plan;
    const ConfigBranchActivationLease& lease;const PreparedBranchObservation& proof;const SourceMaintenanceObservation& source;const UpdateWindow& window;
    const RootJobRecordSession* records;
    const RootJobBrokerLease* broker;
};
bool admitted(const void* raw) noexcept {
    const auto& p=*static_cast<const Admission*>(raw);
    return p.window.live()&&p.proof.provenance_live()&&p.source.provenance_live()&&consistent(p.proof,p.source)&&p.lease.valid()&&
        (!p.records||p.records->valid())&&(!p.broker||p.broker->valid())&&
        p.lease.permits(p.binding,p.plan,p.proof,p.source)&&p.window.live();
}
bool matches_records(const ConfigBranchActivationRecords& records,const ConfigBranchActivationBinding& binding,
                     const storage::ConfigBranchSlotSelection& target){
    if(!records.session||!records.session->valid()){return false;}
    const auto& scope=records.session->request().scope;
    return scope.job_id==binding.job&&scope.installation_operation==binding.installation_operation&&scope.generation==binding.generation&&
        scope.release_sha256==binding.release_sha256&&scope.source_slot==records.source_bootname&&scope.target_slot==records.target_bootname&&
        scope.reset_epoch==target.reset_epoch&&scope.reset_generation==target.reset_generation;
}
template<class Rows> auto slot(const Rows& rows,std::string_view id){return std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.slot==id;});}
}
ConfigBranchActivationPermit::ConfigBranchActivationPermit(ConfigBranchActivationBinding binding,std::shared_ptr<const storage::ConfigBranchForkPlan> plan,
    std::shared_ptr<const ConfigBranchActivationLease> lease,std::shared_ptr<const PreparedBranchObservation> observation,std::shared_ptr<const SourceMaintenanceObservation> source,
    std::shared_ptr<const storage::ConfigInstallContext> context,std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection,
    std::shared_ptr<const RootConfigReservation> reservation,std::shared_ptr<RootJobRecordSession> records,
    std::shared_ptr<const RootJobBrokerLease> broker,std::int64_t broker_deadline,UpdateWindow window)
    :binding_(std::move(binding)),plan_(std::move(plan)),lease_(std::move(lease)),observation_(std::move(observation)),source_(std::move(source)),
     context_(std::move(context)),selection_(std::move(selection)),reservation_(std::move(reservation)),records_(std::move(records)),
     broker_(std::move(broker)),broker_deadline_ms_(broker_deadline),window_(window) {}
bool ConfigBranchActivationPermit::valid() const noexcept {
    return (!reservation_||reservation_->metadata_complete())&&(!records_||records_->valid())&&(!broker_||broker_->valid())&&
        allowed(binding_,*plan_,*lease_,*observation_,*source_,window_);
}
ConfigBranchActivationGate::ConfigBranchActivationGate(RootConfigPublisher& publisher,PreparedBranchClient& client,SourceMaintenanceClient& source,storage::ConfigBranchForkPlan plan,
    std::shared_ptr<const ConfigBranchActivationLease> lease):publisher_(publisher),client_(client),source_client_(source),plan_(std::make_shared<const storage::ConfigBranchForkPlan>(std::move(plan))),lease_(std::move(lease)){
    if(!lease_||!storage::valid_config_branch_plan(*plan_)){throw std::invalid_argument("config_activation_options");}
}
ConfigBranchActivationResult ConfigBranchActivationGate::prepare(const ConfigBranchActivationBinding& binding,const UpdateWindow& window,
    const std::optional<ConfigBranchActivationRecords>& records,
    const std::function<std::shared_ptr<const ConfigBranchActivationLease>()>& remeasure) noexcept {
    StoreOutcome metadata=StoreOutcome::not_committed;
    std::string_view stage="entry";
    try{
        need(window.live(),BranchActivationError::expired);need(lease_->valid(),BranchActivationError::denied);
        const auto broker=records?records->broker:nullptr;
        need(!broker||broker->check_connection(),BranchActivationError::denied);
        const auto broker_deadline=broker?broker->deadline():Clock::time_point::max();
        const auto deadline=[broker_deadline]{return std::min(Clock::now()+capture_window,broker_deadline);};
        need(hex(binding.boot,32)&&hex(binding.operation,32)&&hex(binding.installation_operation,32)&&binding.generation&&!binding.source_slot.empty()&&!binding.target_slot.empty()&&binding.source_slot.size()<=64&&binding.target_slot.size()<=64&&binding.job==plan_->job_id&&binding.release_sha256==plan_->target_release_sha256&&
            binding.source_slot!=binding.target_slot&&hex(binding.install_intent_sha256,64)&&hex(binding.install_receipt_sha256,64)&&hex(binding.activation_intent_sha256,64),BranchActivationError::invalid);
        storage::FileOperation op;op.stop=window.stop;op.deadline=broker_deadline;
        stage="metadata.inspect";
        const auto current=publisher_.inspect(op);metadata=current.outcome;need(current.context&&current.selection,BranchActivationError::metadata);
        need(current.outcome==StoreOutcome::loaded||current.outcome==StoreOutcome::maintenance,BranchActivationError::metadata);
        stage="prepared.capture";
        const auto first=client_.capture(*plan_,deadline(),window.stop);need(bool(first.observation),first.error);
        stage="source.capture";
        const auto source=source_client_.capture(*plan_,deadline(),window.stop);need(bool(source.observation),source.error);
        need(first.observation->boot()==unhex<16>(binding.boot));need(allowed(binding,*plan_,*lease_,*first.observation,*source.observation,window),BranchActivationError::denied);
        const auto& record=*first.observation->reply().record;const auto initial=storage::config_branch_target_version(*plan_,plan_->expected_source.binding_id);need(initial.has_value());
        storage::ConfigBranchSlotSelection target{binding.target_slot,binding.release_sha256,binding.generation,binding.installation_operation,binding.job,
            plan_->target_branch_id,text(record.reset_epoch),record.reset_generation,*initial,
            storage::ConfigBranchPreparedReference{plan_->operation_id,text(*first.observation->reply().plan_sha256)}};
        const auto source_slot=slot(current.selection->selections().slots,binding.source_slot);
        need(source_slot!=current.selection->selections().slots.end()&&source_slot->branch_id==plan_->source_branch_id&&
            source_slot->initial_version.store_id==plan_->expected_source.store_id&&source_slot->initial_version.binding_id==plan_->expected_source.binding_id&&
            source_slot->initial_version.config_epoch==plan_->expected_source.config_epoch&&source_slot->initial_version.revision<=plan_->expected_source.revision&&
            (source_slot->initial_version.revision!=plan_->expected_source.revision||source_slot->initial_version.generation_id==plan_->expected_source.generation_id)&&
            source_slot->reset_epoch==text(record.reset_epoch)&&source_slot->reset_generation==record.reset_generation);
        auto context_revision=current.context->revision;auto selection_revision=current.selection->selections().revision;
        const auto c=slot(current.context->slots,binding.target_slot);const auto s=slot(current.selection->selections().slots,binding.target_slot);
        if(c!=current.context->slots.end()&&c->operation_id==binding.installation_operation){
            need(c->generation==binding.generation&&c->job_id==binding.job&&c->release_sha256==binding.release_sha256&&context_revision>1);--context_revision;
        }
        if(s!=current.selection->selections().slots.end()&&s->install_operation_id==binding.installation_operation){need(*s==target&&selection_revision>1);--selection_revision;}
        need(client_.check(*first.observation)==BranchActivationError::none,BranchActivationError::expired);
        need(source_client_.check(*source.observation)==BranchActivationError::none,BranchActivationError::expired);
        const RootConfigPublicationRequest request{binding.source_slot,context_revision,selection_revision,std::move(target)};
        auto session=records?records->session:nullptr;
        if(records){
            need(matches_records(*records,binding,request.target),BranchActivationError::conflict);
            need(current.reservation&&current.reservation->request()==request,BranchActivationError::metadata);
        }
        if(broker){
            need(broker->owns(*current.reservation,*session,request.target.prepared->plan_sha256)&&
                broker->check_connection(),BranchActivationError::denied);
        }
        stage="native.before_publish";
        const auto native=lease_->recheck(window);need(native==BranchActivationError::none,native);
        Admission admission{binding,*plan_,*lease_,*first.observation,*source.observation,window,session.get(),broker.get()};
        op.admitted=admitted;op.admission_context=&admission;
        if(session){need(session->check(op).ok(),BranchActivationError::metadata);}
        stage="metadata.publish";
        const auto saved=publisher_.publish(request,op);metadata=saved.outcome;
        need((saved.outcome==StoreOutcome::saved||saved.outcome==StoreOutcome::loaded)&&saved.phase==RootConfigPublicationPhase::complete,BranchActivationError::metadata);
        need(saved.reservation==current.reservation&&(!saved.reservation||saved.reservation->metadata_complete()),BranchActivationError::metadata);
        stage="native.after_publish";
        need(window.live()&&(!broker||broker->check_connection()),BranchActivationError::denied);
        if(remeasure){
            auto fresh=remeasure();
            need(fresh&&fresh!=lease_&&fresh->valid()&&window.live()&&(!broker||broker->check_connection()),BranchActivationError::denied);
            lease_=std::move(fresh);
        }
        need(lease_->valid(),BranchActivationError::denied);
        stage="prepared.after_publish";
        const auto after=client_.capture(*plan_,deadline(),window.stop);need(bool(after.observation),after.error);
        stage="source.after_publish";
        const auto source_after=source_client_.capture(*plan_,deadline(),window.stop);need(bool(source_after.observation),source_after.error);
        need(after.observation->reply().producer==first.observation->reply().producer&&after.observation->reply().record==first.observation->reply().record&&after.observation->boot()==first.observation->boot());
        need(source_after.observation->reply().maintenance==source.observation->reply().maintenance&&
            source_after.observation->reply().registry_revision==source.observation->reply().registry_revision);
        need(allowed(binding,*plan_,*lease_,*after.observation,*source_after.observation,window),BranchActivationError::denied);
        auto broker_deadline_ms=std::numeric_limits<std::int64_t>::max();
        if(broker){
            // Sample the steady clock after the operation clock to round the
            // cross-clock bound down, including time spent sampling.
            const auto sample=window.sample();
            const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(broker_deadline-Clock::now()).count();
            need(sample&&remaining>0,BranchActivationError::expired);
            broker_deadline_ms=sample->monotonic_ms+std::min(remaining,window.deadline_ms-sample->monotonic_ms);
        }
        auto permit=std::shared_ptr<const ConfigBranchActivationPermit>(new ConfigBranchActivationPermit(binding,plan_,lease_,after.observation,
            source_after.observation,saved.context,saved.selection,saved.reservation,std::move(session),broker,broker_deadline_ms,window));
        const auto final=check(*permit,window,&stage);need(final==BranchActivationError::none,final);
        return {BranchActivationError::none,metadata,std::move(permit),"complete"};
    }catch(const Failure& e){return {e.error,metadata,{},stage};}catch(const std::bad_alloc&){return {BranchActivationError::capacity,metadata,{},stage};}catch(...){return {BranchActivationError::invalid,metadata,{},stage};}
}
BranchActivationError ConfigBranchActivationGate::check(const ConfigBranchActivationPermit& permit,const UpdateWindow& window,std::string_view* stage) noexcept {
    const auto label=[stage](std::string_view value){if(stage){*stage=value;}};
    label("final.entry");
    if(permit.plan_!=plan_||permit.lease_!=lease_||&permit.window_.clock!=&window.clock){return BranchActivationError::conflict;}
    if(!window.live()||!permit.window_.live()){return BranchActivationError::expired;}
    if(!permit.valid()){return BranchActivationError::denied;}
    const auto& broker=permit.broker_;
    if(broker&&!broker->check_connection()){return BranchActivationError::denied;}
    storage::FileOperation op;op.stop=window.stop;
    if(broker){op.deadline=broker->deadline();}
    const auto checked=client_.check(*permit.observation_);if(checked!=BranchActivationError::none){return checked;}
    const auto source=source_client_.check(*permit.source_);if(source!=BranchActivationError::none){return source;}
    try{
        label("final.metadata");
        const auto current=publisher_.inspect(op,RootMetadataRead::read_only);
        if(current.outcome!=StoreOutcome::loaded||current.phase!=RootConfigPublicationPhase::complete||!current.context||!current.selection||
            current.reservation!=permit.reservation_||
            !permit.context_||!permit.selection_||*current.context!=*permit.context_||current.selection->sha256()!=permit.selection_->sha256()){
            return BranchActivationError::metadata;
        }
    }catch(...){return BranchActivationError::metadata;}
    label("final.prepared");
    const auto after=client_.check(*permit.observation_);if(after!=BranchActivationError::none){return after;}
    label("final.source");
    const auto source_after=source_client_.recheck(*permit.source_,*plan_,std::min(Clock::now()+capture_window,op.deadline),window.stop);
    if(source_after!=BranchActivationError::none){return source_after;}
    if(permit.records_){
        label("final.records");
        if(!permit.records_->check(op).ok()){return BranchActivationError::metadata;}
    }
    label("final.native");
    const auto native=lease_->recheck(window);
    if(native!=BranchActivationError::none){return native;}
    label("final.valid");
    return (!broker||broker->check_connection())&&permit.valid()?BranchActivationError::none:BranchActivationError::denied;
}
} // namespace sbk::edge::update
