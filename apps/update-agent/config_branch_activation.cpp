#include <sbk_edge/update/config_branch_activation.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <atomic>
#include <limits>
#include <new>
#include <stdexcept>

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
        l.retained_generations==storage::file_config_max_generations&&l.operation_records&&l.operation_records<=cap.operation_records&&
        l.quota_bytes&&l.quota_bytes<=cap.quota_bytes&&p.reserved_bytes<=l.quota_bytes&&l.free_space_floor_bytes&&l.free_space_floor_bytes<=l.quota_bytes;
}
void verify(const mc::BranchReply& reply,const storage::ConfigBranchForkPlan& plan,const ipc::ProfileHash& digest){
    need(reply.action==mc::BranchAction::query&&reply.operation==unhex<16>(plan.operation_id)&&nonzero(reply.producer)&&
        reply.disposition==mc::BranchDisposition::observed&&reply.plan_sha256==digest&&reply.record,BranchActivationError::unavailable);
    const auto& record=*reply.record;
    need(record.eligible&&record.verified&&record.prepared&&record.reset_generation&&nonzero(record.reset_epoch));
    need(record.job==unhex<16>(plan.job_id)&&record.source_branch==unhex<16>(plan.source_branch_id)&&record.target_branch==unhex<16>(plan.target_branch_id));
    need(limits(*record.prepared)&&record.prepared->versions.size()==plan.bindings.size());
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
};
namespace {
struct BranchProofCapture {
    BranchActivationError error{BranchActivationError::unavailable};
    std::optional<mc::BranchReply> reply;
    ipc::Uuid boot{};
    std::int64_t until{};
    std::uint64_t sequence{};
    std::string_view stage{};
};
BranchProofCapture capture_proof(BranchProofTransport& p,const storage::ConfigBranchForkPlan& plan,Clock::time_point requested,
    std::stop_token stop,bool maintenance,bool advance=true) noexcept {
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
        need(result.value->header.host_boot==after.boot&&result.value->header.clock.mode==ipc::ClockMode::time_namespace&&
            result.value->header.clock.namespace_device==after.namespace_device&&result.value->header.clock.namespace_inode==after.namespace_inode,BranchActivationError::clock);
        stage="receipt";if(maintenance){verify_source(*reply,plan,digest);}else{verify(*reply,plan,digest);}stage="sample";
        need(reply->sampled_ns>=before.monotonic_after_ns&&reply->sampled_ns>=p.sampled&&reply->sampled_ns<=after.monotonic_after_ns,BranchActivationError::expired);
        need(reply->sampled_ns<=std::numeric_limits<std::int64_t>::max()-max_age_ns,BranchActivationError::invalid);
        stage="expiry";const auto until=std::min(reply->sampled_ns+max_age_ns-ipc::limits::age_guard_ns,ns(deadline));need(after.monotonic_after_ns<until&&ns(Clock::now())<until,BranchActivationError::expired);
        if(p.producer&&*p.producer!=reply->producer){p.state->live.store(false);throw Failure{BranchActivationError::conflict};}
        need(!stop.stop_requested(),BranchActivationError::cancelled);p.producer=reply->producer;p.sampled=reply->sampled_ns;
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
};
bool admitted(const void* raw) noexcept {
    const auto& p=*static_cast<const Admission*>(raw);
    return p.window.live()&&p.proof.provenance_live()&&p.source.provenance_live()&&consistent(p.proof,p.source)&&p.lease.valid()&&
        p.lease.permits(p.binding,p.plan,p.proof,p.source)&&p.window.live();
}
template<class Rows> auto slot(const Rows& rows,std::string_view id){return std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.slot==id;});}
}
ConfigBranchActivationPermit::ConfigBranchActivationPermit(ConfigBranchActivationBinding binding,std::shared_ptr<const storage::ConfigBranchForkPlan> plan,
    std::shared_ptr<const ConfigBranchActivationLease> lease,std::shared_ptr<const PreparedBranchObservation> observation,std::shared_ptr<const SourceMaintenanceObservation> source,
    std::shared_ptr<const storage::ConfigInstallContext> context,std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection,UpdateWindow window)
    :binding_(std::move(binding)),plan_(std::move(plan)),lease_(std::move(lease)),observation_(std::move(observation)),source_(std::move(source)),
     context_(std::move(context)),selection_(std::move(selection)),window_(window) {}
bool ConfigBranchActivationPermit::valid() const noexcept {return allowed(binding_,*plan_,*lease_,*observation_,*source_,window_);}
ConfigBranchActivationGate::ConfigBranchActivationGate(RootConfigPublisher& publisher,PreparedBranchClient& client,SourceMaintenanceClient& source,storage::ConfigBranchForkPlan plan,
    std::shared_ptr<const ConfigBranchActivationLease> lease):publisher_(publisher),client_(client),source_client_(source),plan_(std::make_shared<const storage::ConfigBranchForkPlan>(std::move(plan))),lease_(std::move(lease)){
    if(!lease_||!storage::valid_config_branch_plan(*plan_)){throw std::invalid_argument("config_activation_options");}
}
ConfigBranchActivationResult ConfigBranchActivationGate::prepare(const ConfigBranchActivationBinding& binding,const UpdateWindow& window) noexcept {
    StoreOutcome metadata=StoreOutcome::not_committed;
    try{
        need(window.live(),BranchActivationError::expired);need(lease_->valid(),BranchActivationError::denied);
        need(hex(binding.boot,32)&&hex(binding.operation,32)&&hex(binding.installation_operation,32)&&binding.generation&&!binding.source_slot.empty()&&!binding.target_slot.empty()&&binding.source_slot.size()<=64&&binding.target_slot.size()<=64&&binding.job==plan_->job_id&&binding.release_sha256==plan_->target_release_sha256&&
            binding.source_slot!=binding.target_slot&&hex(binding.install_intent_sha256,64)&&hex(binding.install_receipt_sha256,64)&&hex(binding.activation_intent_sha256,64),BranchActivationError::invalid);
        const auto current=publisher_.inspect();metadata=current.outcome;need(current.context&&current.selection,BranchActivationError::metadata);
        need(current.outcome==StoreOutcome::loaded||current.outcome==StoreOutcome::maintenance,BranchActivationError::metadata);
        const auto deadline=Clock::now()+capture_window;
        const auto first=client_.capture(*plan_,deadline,window.stop);need(bool(first.observation),first.error);
        const auto source=source_client_.capture(*plan_,Clock::now()+capture_window,window.stop);need(bool(source.observation),source.error);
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
        Admission admission{binding,*plan_,*lease_,*first.observation,*source.observation,window};storage::FileOperation op;op.stop=window.stop;op.admitted=admitted;op.admission_context=&admission;
        const auto saved=publisher_.publish({binding.source_slot,context_revision,selection_revision,std::move(target)},op);metadata=saved.outcome;
        need((saved.outcome==StoreOutcome::saved||saved.outcome==StoreOutcome::loaded)&&saved.phase==RootConfigPublicationPhase::complete,BranchActivationError::metadata);
        need(window.live()&&lease_->valid(),BranchActivationError::denied);
        const auto after=client_.capture(*plan_,Clock::now()+capture_window,window.stop);need(bool(after.observation),after.error);
        const auto source_after=source_client_.capture(*plan_,Clock::now()+capture_window,window.stop);need(bool(source_after.observation),source_after.error);
        need(after.observation->reply().producer==first.observation->reply().producer&&after.observation->reply().record==first.observation->reply().record&&after.observation->boot()==first.observation->boot());
        need(source_after.observation->reply().maintenance==source.observation->reply().maintenance&&
            source_after.observation->reply().registry_revision==source.observation->reply().registry_revision);
        need(allowed(binding,*plan_,*lease_,*after.observation,*source_after.observation,window),BranchActivationError::denied);
        auto permit=std::shared_ptr<const ConfigBranchActivationPermit>(new ConfigBranchActivationPermit(binding,plan_,lease_,after.observation,source_after.observation,saved.context,saved.selection,window));
        need(check(*permit,window)==BranchActivationError::none,BranchActivationError::expired);return {BranchActivationError::none,metadata,std::move(permit)};
    }catch(const Failure& e){return {e.error,metadata};}catch(const std::bad_alloc&){return {BranchActivationError::capacity,metadata};}catch(...){return {BranchActivationError::invalid,metadata};}
}
BranchActivationError ConfigBranchActivationGate::check(const ConfigBranchActivationPermit& permit,const UpdateWindow& window) noexcept {
    if(permit.plan_!=plan_||permit.lease_!=lease_||&permit.window_.clock!=&window.clock){return BranchActivationError::conflict;}
    if(!window.live()||!permit.window_.live()){return BranchActivationError::expired;}
    if(!permit.valid()){return BranchActivationError::denied;}
    const auto checked=client_.check(*permit.observation_);if(checked!=BranchActivationError::none){return checked;}
    const auto source=source_client_.check(*permit.source_);if(source!=BranchActivationError::none){return source;}
    try{
        const auto current=publisher_.inspect({},RootMetadataRead::read_only);
        if(current.outcome!=StoreOutcome::loaded||current.phase!=RootConfigPublicationPhase::complete||!current.context||!current.selection||
            !permit.context_||!permit.selection_||*current.context!=*permit.context_||current.selection->sha256()!=permit.selection_->sha256()){
            return BranchActivationError::metadata;
        }
    }catch(...){return BranchActivationError::metadata;}
    const auto after=client_.check(*permit.observation_);if(after!=BranchActivationError::none){return after;}
    const auto source_after=source_client_.recheck(*permit.source_,*plan_,Clock::now()+capture_window,window.stop);
    if(source_after!=BranchActivationError::none){return source_after;}
    return permit.valid()?BranchActivationError::none:BranchActivationError::denied;
}
} // namespace sbk::edge::update
