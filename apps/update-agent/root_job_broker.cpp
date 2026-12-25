#include <sbk_edge/update/root_job_broker.hpp>

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <optional>
#include <thread>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace sbk::edge::update {
namespace {
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
using Error=RootJobBrokerError;
constexpr auto maximum_lease=5s;
constexpr auto maximum_preflight=30s;
constexpr std::string_view preflight_request_tag="SBKPRE1?",preflight_reply_tag="SBKPRE1!";
constexpr std::string_view request_tag="SBKJOB1?",reply_tag="SBKJOB1!";
constexpr std::string_view writer_request_tag="SBKJOB2?",writer_reply_tag="SBKJOB2!";
constexpr std::string_view writer_attached_tag="SBKJOB2.";
constexpr std::size_t digest_size=64,challenge_size=32,lifetime_size=4;
constexpr std::size_t request_size=request_tag.size()+digest_size+challenge_size;
constexpr std::size_t reply_size=request_size+lifetime_size;
constexpr auto monitor_interval=20ms;
// Failure-only diagnostics for the serial writer handshake. Static labels and
// numeric durations only: no plan, nonce, credential or exception text. These
// observations never set a deadline or grant/revoke authority.
class BranchBrokerDiagnostic {
public:
    explicit BranchBrokerDiagnostic(const char* role):role_(role),began_(Clock::now()) {}
    void stage(const char* value) noexcept {stage_=value;}
    void deadline(Clock::time_point value) noexcept {deadline_=value;budget_us_=remaining();}
    void request_received() noexcept {request_us_=elapsed();}
    void validated() noexcept {validated_us_=elapsed();}
    void before_reply() noexcept {reply_remaining_us_=remaining();}
    void reply_sent() noexcept {reply_sent_us_=elapsed();}
    void report(Error error) const noexcept {
        (void)std::fprintf(stderr,"Root branch broker role=%s stage=%s error=%u elapsed_us=%lld budget_us=%lld request_us=%lld validated_us=%lld reply_remaining_us=%lld reply_sent_us=%lld\n",
            role_,stage_,static_cast<unsigned>(error),static_cast<long long>(elapsed()),static_cast<long long>(budget_us_),
            static_cast<long long>(request_us_),static_cast<long long>(validated_us_),
            static_cast<long long>(reply_remaining_us_),static_cast<long long>(reply_sent_us_));
    }
private:
    std::int64_t elapsed() const noexcept {return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-began_).count();}
    std::int64_t remaining() const noexcept {return deadline_ ? std::chrono::duration_cast<std::chrono::microseconds>(*deadline_-Clock::now()).count() : -1;}
    const char* const role_;
    const Clock::time_point began_;
    const char* stage_{"channel"};
    std::optional<Clock::time_point> deadline_;
    std::int64_t budget_us_{-1},request_us_{-1},validated_us_{-1},reply_remaining_us_{-1},reply_sent_us_{-1};
};
void release_refusal(const char* role,const char* stage,const char* reason,
        std::optional<Clock::time_point> deadline={},int poll_events=0,int poll_error=0) noexcept {
    static std::atomic<unsigned> remaining{32};
    auto count=remaining.load(std::memory_order_relaxed);
    while(count&&!remaining.compare_exchange_weak(count,count-1,std::memory_order_relaxed)){}
    if(!count){return;}
    const auto now=Clock::now();
    const auto us=[](auto duration){return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(duration).count());};
    (void)std::fprintf(stderr,"Root release broker role=%s stage=%s reason=%s steady_us=%lld lease_us=%lld poll_events=%d poll_error=%d\n",
        role,stage,reason,us(now.time_since_epoch()),deadline?us(*deadline-now):0,poll_events,poll_error);
}
void require(bool ok,Error error){if(!ok){throw error;}}
bool digest(std::string_view value){return value.size()==digest_size&&value.find_first_not_of("0123456789abcdef")==value.npos;}
bool identity(std::string_view value){
    return value.size()==32&&value.find_first_not_of('0')!=value.npos&&
        value.find_first_not_of("0123456789abcdef")==value.npos;
}
template<class Bytes>
std::string hex(const Bytes& bytes) {
    constexpr char digits[]="0123456789abcdef";
    std::string text;
    for(const auto byte:bytes){text+=digits[byte>>4U];text+=digits[byte&15U];}
    return text;
}
std::string sha256(std::string_view bytes){
    Digest hash{};unsigned size{};
    require(EVP_Digest(bytes.data(),bytes.size(),hash.data(),&size,EVP_sha256(),nullptr)==1&&size==hash.size(),Error::io);
    return hex(hash);
}
bool version_from(const storage::ConfigVersion& initial,const storage::ConfigVersion& active){
    return initial.store_id==active.store_id&&initial.binding_id==active.binding_id&&initial.config_epoch==active.config_epoch&&
        active.revision>=initial.revision&&(active.revision!=initial.revision||active.generation_id==initial.generation_id);
}
struct WriterHash {std::string plan,scope;};
WriterHash writer_hash(const RootBranchWriteScope& scope) {
    using Action=RootBranchWrite;
    const auto plan=storage::encode_config_branch_plan(scope.plan);
    require(plan&&identity(scope.operation_id)&&identity(scope.trace_id)&&identity(scope.actor_id)&&
        identity(scope.registry_id)&&identity(scope.reset_epoch)&&
        scope.reset_generation&&scope.registry_revision,Error::invalid);
    const auto& active=scope.active_version;
    std::string_view action;
    switch(scope.action){
        case Action::hold_source:action="hold";break;
        case Action::prepare:action="prepare";break;
        case Action::recover:action="recover";break;
        case Action::release_source:action="release";break;
    }
    require(!action.empty(),Error::invalid);
    if(scope.action!=Action::release_source){
        require(scope.operation_id==scope.plan.operation_id&&scope.active_branch_id==scope.plan.source_branch_id&&
            active==scope.plan.expected_source,Error::invalid);
    }else{
        require(scope.operation_id!=scope.plan.operation_id,Error::invalid);
        const auto target=storage::config_branch_target_version(scope.plan,scope.plan.expected_source.binding_id);
        require((scope.active_branch_id==scope.plan.source_branch_id&&active==scope.plan.expected_source)||
            (scope.active_branch_id==scope.plan.target_branch_id&&target&&version_from(*target,active)&&identity(active.generation_id)),
            Error::invalid);
    }
    const auto hash=sha256(*plan);
    // Every free-form ID is validated or comes from the validated plan.
    std::string fields;
    for(const std::string_view item:{action,std::string_view{hash},std::string_view{scope.operation_id},
        std::string_view{scope.trace_id},std::string_view{scope.actor_id},
        std::string_view{scope.registry_id},std::string_view{scope.reset_epoch},std::string_view{scope.active_branch_id},
        std::string_view{active.store_id},std::string_view{active.binding_id},std::string_view{active.config_epoch},
        std::string_view{active.generation_id}}){fields+=item;fields+='\n';}
    fields+=std::to_string(scope.reset_generation)+'\n'+std::to_string(scope.registry_revision)+'\n'+std::to_string(active.revision);
    return {hash,sha256(fields)};
}

class Channel final {
public:
    explicit Channel(int fd):fd_(::fcntl(fd,F_DUPFD_CLOEXEC,3)){
        require(fd_>=0,Error::io);
    }
    ~Channel(){close();}
    Channel(const Channel&)=delete;
    Channel& operator=(const Channel&)=delete;
    int fd() const noexcept{return fd_;}
    void preserve_connection() noexcept{usable_=false;}
    void shutdown() const noexcept{if(usable_){(void)::shutdown(fd_,SHUT_RDWR);}}
    void close() noexcept{shutdown();(void)::close(fd_);}
    void initialize(){
        int type{},domain{},credentials{};
        socklen_t size=sizeof(type);
        require(!::getsockopt(fd_,SOL_SOCKET,SO_TYPE,&type,&size)&&size==sizeof(type)&&type==SOCK_SEQPACKET,Error::invalid);
        size=sizeof(domain);
        require(!::getsockopt(fd_,SOL_SOCKET,SO_DOMAIN,&domain,&size)&&size==sizeof(domain)&&domain==AF_UNIX,Error::invalid);
        sockaddr_storage peer{};size=sizeof(peer);
        require(!::getpeername(fd_,reinterpret_cast<sockaddr*>(&peer),&size)&&peer.ss_family==AF_UNIX,Error::invalid);
        size=sizeof(credentials);
        require(!::getsockopt(fd_,SOL_SOCKET,SO_PASSCRED,&credentials,&size)&&size==sizeof(credentials)&&credentials==1,Error::invalid);
        usable_=true;
    }
private:
    const int fd_;
    bool usable_{};
};

void ready(const Channel& channel,short event,Clock::time_point deadline,std::stop_token stop){
    while(!stop.stop_requested()){
        const auto now=Clock::now();
        require(now<deadline,Error::expired);
        const auto delay=std::min(monitor_interval,std::chrono::ceil<std::chrono::milliseconds>(deadline-now));
        pollfd item{channel.fd(),event,0};
        const auto result=::poll(&item,1,static_cast<int>(delay.count()));
        if(result<0&&errno==EINTR){continue;}
        require(result>=0,Error::io);
        if(!result){continue;}
        require(!(item.revents&(POLLERR|POLLHUP|POLLNVAL)),Error::disconnected);
        if(item.revents&event){return;}
    }
    throw Error::expired;
}
void send(const Channel& channel,std::string_view bytes,Clock::time_point deadline,std::stop_token stop){
    for(;;){
        ready(channel,POLLOUT,deadline,stop);
        const auto size=::send(channel.fd(),bytes.data(),bytes.size(),MSG_DONTWAIT|MSG_NOSIGNAL);
        if(size<0&&(errno==EAGAIN||errno==EINTR)){continue;}
        require(size==static_cast<ssize_t>(bytes.size()),Error::io);
        return;
    }
}
std::string receive(const Channel& channel,RootJobBrokerPeer peer,std::size_t size,Clock::time_point deadline,std::stop_token stop){
    std::array<char,reply_size> bytes{};
    alignas(cmsghdr) std::array<char,CMSG_SPACE(sizeof(ucred))> credentials{};
    for(;;){
        ready(channel,POLLIN,deadline,stop);
        iovec vector{bytes.data(),size};msghdr frame{};
        frame.msg_iov=&vector;frame.msg_iovlen=1;frame.msg_control=credentials.data();frame.msg_controllen=credentials.size();
        const auto received=::recvmsg(channel.fd(),&frame,MSG_DONTWAIT|MSG_CMSG_CLOEXEC);
        if(received<0&&(errno==EAGAIN||errno==EINTR)){continue;}
        require(received>0,received==0?Error::disconnected:Error::io);
        // SO_PASSCRED normally consumes all ancillary capacity. Reject and
        // close any received SCM_RIGHTS descriptors even on a malformed frame.
        std::optional<ucred> identity;
        bool unexpected{};
        for(auto* item=CMSG_FIRSTHDR(&frame);item;item=CMSG_NXTHDR(&frame,item)){
            if(item->cmsg_level==SOL_SOCKET&&item->cmsg_type==SCM_CREDENTIALS&&item->cmsg_len==CMSG_LEN(sizeof(ucred))&&!identity){
                ucred value{};std::memcpy(&value,CMSG_DATA(item),sizeof(value));identity=value;
            }else{
                unexpected=true;
                if(item->cmsg_level==SOL_SOCKET&&item->cmsg_type==SCM_RIGHTS&&item->cmsg_len>=CMSG_LEN(0)){
                    const auto count=(item->cmsg_len-CMSG_LEN(0))/sizeof(int);
                    for(std::size_t i=0;i<count;++i){int fd{};std::memcpy(&fd,CMSG_DATA(item)+i*sizeof(fd),sizeof(fd));(void)::close(fd);}
                }
            }
        }
        require(received==static_cast<ssize_t>(size)&&!(frame.msg_flags&(MSG_TRUNC|MSG_CTRUNC))&&!unexpected&&identity&&
                identity->pid==peer.pid&&identity->uid==peer.uid&&identity->gid==peer.gid,Error::denied);
        return {bytes.data(),size};
    }
}
std::string challenge(){
    std::array<unsigned char,challenge_size/2> bytes{};
    require(RAND_bytes(bytes.data(),static_cast<int>(bytes.size()))==1,Error::io);
    return hex(bytes);
}
std::string lifetime(Clock::time_point deadline){
    const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now());
    require(ms>0ms&&ms<=maximum_lease,Error::expired);
    std::array<char,lifetime_size> bytes{};
    const auto result=std::to_chars(bytes.data(),bytes.data()+bytes.size(),ms.count(),16);
    require(result.ec==std::errc{},Error::invalid);
    const auto used=static_cast<std::size_t>(result.ptr-bytes.data());
    return std::string(lifetime_size-used,'0')+std::string(bytes.data(),used);
}
void validate_window(Clock::time_point deadline,RootJobBrokerPeer peer){
    const auto now=Clock::now();
    require(peer.pid>0,Error::invalid);
    require(now<deadline&&deadline-now<=maximum_lease,Error::expired);
}
enum class Preflight { request, accept, complete };
Error preflight(int fd,RootJobBrokerPeer peer,Clock::time_point deadline,std::stop_token stop,Preflight action) noexcept {
    try {
        const auto now=Clock::now();
        require(peer.pid>0,Error::invalid);
        require(now<deadline&&deadline-now<=maximum_preflight,Error::expired);
        if(action==Preflight::request){require(peer.uid==0&&peer.gid==0,Error::denied);}
        else {require(!::getuid()&&!::getgid()&&!::geteuid()&&!::getegid(),Error::denied);}
        Channel channel(fd);channel.initialize();
        if(action==Preflight::request){
            send(channel,preflight_request_tag,deadline,stop);
            require(receive(channel,peer,preflight_reply_tag.size(),deadline,stop)==preflight_reply_tag,Error::denied);
        }else if(action==Preflight::accept){
            require(receive(channel,peer,preflight_request_tag.size(),deadline,stop)==preflight_request_tag,Error::denied);
        }else{
            send(channel,preflight_reply_tag,deadline,stop);
            // Leave the queued challenge for the existing credential-, scope-
            // and nonce-checked lease protocol. No authority is issued here.
            ready(channel,POLLIN,deadline,stop);
        }
        channel.preserve_connection();
        return Error::none;
    }catch(Error error){return error;}catch(...){return Error::io;}
}
std::string receive_request(const Channel& channel,RootJobBrokerPeer peer,std::string_view tag,
    std::string_view scope,Clock::time_point deadline,std::stop_token stop){
    const auto request=receive(channel,peer,request_size,deadline,stop);
    require(request.starts_with(tag)&&std::string_view(request).substr(tag.size(),digest_size)==scope&&
        request.find_first_not_of("0123456789abcdef",tag.size()+digest_size)==std::string::npos,Error::denied);
    return request.substr(tag.size());
}
Clock::time_point request_lease(const Channel& channel,RootJobBrokerPeer peer,std::string_view request_prefix,
    std::string_view reply_prefix,std::string_view scope,Clock::time_point deadline,std::stop_token stop,std::string* session=nullptr){
    auto token=std::string(scope)+challenge();
    const auto started=Clock::now();
    send(channel,std::string(request_prefix)+token,deadline,stop);
    const auto answer=receive(channel,peer,reply_size,deadline,stop);
    require(answer.starts_with(reply_prefix)&&std::string_view(answer).substr(reply_prefix.size(),token.size())==token,Error::denied);
    const auto field=std::string_view(answer).substr(request_size);
    unsigned ms{};const auto parsed=std::from_chars(field.data(),field.data()+field.size(),ms,16);
    require(parsed.ec==std::errc{}&&parsed.ptr==field.data()+field.size()&&ms>0&&std::chrono::milliseconds(ms)<=maximum_lease,Error::denied);
    const auto until=std::min(deadline,started+std::chrono::milliseconds(ms));
    require(Clock::now()<until,Error::expired);
    if(session){*session=std::move(token);}
    return until;
}
std::string_view job_plan(const std::shared_ptr<const RootConfigReservation>& metadata,const std::shared_ptr<RootJobRecordSession>& records) {
    require(!::getuid()&&!::getgid()&&!::geteuid()&&!::getegid()&&metadata&&metadata->valid()&&records&&records->valid(),Error::denied);
    const auto& target=metadata->request().target;
    const auto& scope=records->request().scope;
    require(target.prepared&&digest(target.prepared->plan_sha256)&&target.job_id==scope.job_id&&
        target.install_operation_id==scope.installation_operation&&target.install_generation==scope.generation&&
        target.release_sha256==scope.release_sha256&&target.reset_epoch==scope.reset_epoch&&
        target.reset_generation==scope.reset_generation,Error::denied);
    return target.prepared->plan_sha256;
}
Clock::time_point writer_deadline(const RootBranchReaders& readers,const UpdateWindow& window){
    require(readers.boot&&readers.installed&&readers.candidate,Error::denied);
    const auto began=Clock::now();
    const auto now=window.sample();
    require(now.has_value(),Error::expired);
    const auto remaining=std::min({window.deadline_ms,readers.boot->valid_until_ms(),readers.installed->valid_until_ms()})-now->monotonic_ms;
    require(remaining>1,Error::expired);
    return began+std::min<std::chrono::milliseconds>(maximum_lease,std::chrono::milliseconds(remaining-1));
}
RootBranchReleaseBoot release_boot(const RootBranchWriteScope& scope){
    return scope.active_branch_id==scope.plan.source_branch_id ? RootBranchReleaseBoot::fallback : RootBranchReleaseBoot::target;
}
void check_writers(const RootBranchWriteScope& scope,const RootBranchReaders& readers,const RootConfigPublicationResult& actual,
    const RootConfigReservation& reservation,const RootJobRecordSession& records,const UpdateWindow& window){
    namespace native=platform::linux;
    using NativeError=native::ReleaseFilesError;
    require(actual.context&&actual.selection&&actual.reservation.get()==&reservation,Error::denied);
    const auto& selected=actual.selection->selections();
    const auto& installed=actual.context->slots;
    const auto& request=reservation.request();
    const auto& expected=request.target;
    require(selected.registry_id==scope.registry_id&&selected.slots.size()==2&&installed.size()==2&&
        readers.boot->facts().attempts.size()==2&&expected.job_id==scope.plan.job_id&&
        expected.prepared->operation_id==scope.plan.operation_id&&expected.branch_id==scope.plan.target_branch_id&&
        expected.release_sha256==scope.plan.target_release_sha256&&expected.reset_epoch==scope.reset_epoch&&
        expected.reset_generation==scope.reset_generation&&
        storage::config_branch_target_version(scope.plan,scope.plan.expected_source.binding_id)==expected.initial_version,
        Error::denied);
    require(readers.installed->check(window)==NativeError::none&&readers.candidate->check(window)==native::ReleaseVerifyError::none&&
        hex(readers.candidate->document().sha256())==scope.plan.target_release_sha256,Error::denied);
    const auto& current=readers.installed->current();
    require(current.reference().reference().slot==readers.boot->facts().current_slot,Error::denied);
    if (const auto& emmc = readers.boot->facts().emmc) {
        const auto& candidate = readers.candidate->horus_payloads();
        const auto target = expected.slot == readers.boot->facts().current_slot ? emmc->selection.slot :
            native::emmc_other_slot(emmc->selection.slot);
        require(candidate && candidate->target == target &&
            std::ranges::find(installed, expected.slot, &storage::ConfigInstalledSlot::slot) != installed.end(), Error::denied);
    }
    if(scope.action==RootBranchWrite::release_source){
        const auto kind=release_boot(scope);
        const auto& release_slot=kind==RootBranchReleaseBoot::fallback ? request.source_slot : expected.slot;
        require(reservation.metadata_complete()&&readers.boot->facts().current_slot==release_slot&&readers.release&&
            readers.release->check(kind,reservation,records,*readers.boot,window),Error::denied);
    }
    for(const auto* verified:{&current,&readers.installed->fallback()}){
        const auto& reference=verified->reference().reference();
        const auto slot=std::ranges::find(installed,reference.slot,&storage::ConfigInstalledSlot::slot);
        const auto row=std::ranges::find(selected.slots,reference.slot,&storage::ConfigBranchSlotSelection::slot);
        require(slot!=installed.end()&&row!=selected.slots.end()&&row->release_sha256==hex(reference.manifest)&&
            slot->release_sha256==row->release_sha256&&slot->generation==row->install_generation&&slot->operation_id==row->install_operation_id&&
            slot->job_id==row->job_id&&row->reset_epoch==scope.reset_epoch&&row->reset_generation==scope.reset_generation,Error::denied);
        if (const auto& emmc = readers.boot->facts().emmc) {
            const auto& payloads = verified->release()->horus_payloads();
            const auto boot_slot = verified == &current ? emmc->selection.slot : native::emmc_other_slot(emmc->selection.slot);
            require(payloads && payloads->target == boot_slot &&
                verified->check_config_branch_reader(window, true, true) == NativeError::none, Error::denied);
        }
        const auto measured=verified->config_branch_slot_reader(window);
        require(measured.device&&readers.boot->check_slot_device(reference.slot,*measured.device,window)==NativeError::none,Error::denied);
        if(verified==&current){
            require(row->branch_id==scope.active_branch_id&&version_from(row->initial_version,scope.active_version),Error::denied);
            if(scope.action!=RootBranchWrite::release_source){require(reference.slot==request.source_slot,Error::denied);}
        }
    }
}
}

RootBranchReleaseProof::RootBranchReleaseProof(std::shared_ptr<const RootConfigReservation> metadata,
    std::shared_ptr<RootJobRecordSession> records,std::shared_ptr<const platform::linux::ObservedLinuxBoot> boot,
    RootBranchReleaseBoot kind,std::function<bool(const UpdateWindow&)> recheck)
    :metadata_(std::move(metadata)),records_(std::move(records)),boot_(std::move(boot)),release_boot_(kind),recheck_(std::move(recheck)){}
bool RootBranchReleaseProof::check(RootBranchReleaseBoot kind,const RootConfigReservation& metadata,const RootJobRecordSession& records,
    const platform::linux::ObservedLinuxBoot& boot,const UpdateWindow& window) const noexcept {
    const auto reject=[](const char* reason) noexcept {
        release_refusal("issuer","release_proof",reason);
        return false;
    };
    try {
        if(release_boot_!=kind||metadata_.get()!=&metadata||records_.get()!=&records||boot_.get()!=&boot){return reject("binding");}
        if(!metadata.metadata_complete()){return reject("metadata_incomplete");}
        if(!records.valid()){return reject("record_session");}
        if(!window.live()){return reject("entry_window");}
        if(!recheck_(window)){return reject("recheck");}
        return window.live()||reject("final_window");
    } catch (...) {
        return reject("recheck_exception");
    }
}

struct RootJobBrokerLease::Impl {
    const std::unique_ptr<Channel> channel;
    const std::string plan;
    const Clock::time_point deadline;
    const std::stop_token cancellation;
    const std::shared_ptr<const RootConfigReservation> metadata;
    const std::shared_ptr<RootJobRecordSession> records;
    const std::optional<RootBranchWriteScope> writer;
    const RootBranchReaders readers;
    const std::string writer_challenge;
    std::atomic<bool> writer_ready;
    std::atomic<bool> live{true};
    std::jthread monitor;

    Impl(std::unique_ptr<Channel> connection,std::string plan_sha,Clock::time_point end,std::stop_token stop,
         std::shared_ptr<const RootConfigReservation> reservation={},std::shared_ptr<RootJobRecordSession> session={},
         std::optional<RootBranchWriteScope> branch={},RootBranchReaders retained={},std::string secret={})
        :channel(std::move(connection)),plan(std::move(plan_sha)),deadline(end),cancellation(std::move(stop)),
         metadata(std::move(reservation)),records(std::move(session)),writer(std::move(branch)),readers(std::move(retained)),
         writer_challenge(std::move(secret)),writer_ready(writer.has_value()&&metadata!=nullptr),
         monitor([this](std::stop_token shutdown){
             const char* reason=nullptr;
             int events=0,error=0;
             while(!shutdown.stop_requested()){
                 if((reason=invalid_reason())){break;}
                 pollfd item{channel->fd(),POLLIN,0};
                 const auto result=::poll(&item,1,static_cast<int>(monitor_interval.count()));
                 if(result<0&&errno==EINTR){continue;}
                 if(result!=0){
                     error=result<0?errno:0;
                     events=item.revents;
                     reason=result<0?"poll_error":"peer_event";
                     break;
                 }
             }
             live.store(false);
             channel->shutdown();
             if(reason&&std::strcmp(reason,"revoked")!=0){report("monitor",reason,events,error);}
         }){}
    ~Impl(){monitor.request_stop();channel->shutdown();}
    const char* invalid_reason() const noexcept{
        if(!live.load()){return "revoked";}
        if(cancellation.stop_requested()){return "cancelled";}
        if(Clock::now()>=deadline){return "lease_expired";}
        if(metadata&&!metadata->valid()){return "metadata_reservation";}
        if(records&&!records->valid()){return "record_session";}
        return nullptr;
    }
    bool valid() const noexcept{return !invalid_reason();}
    const char* issued_scope_refusal() const noexcept{
        if(!writer||!metadata){return "writer_scope";}
        if(!writer_ready.load()){return "attachment";}
        return invalid_reason();
    }
    void report(const char* stage,const char* reason,int events=0,int error=0) const noexcept{
        if(writer&&writer->action==RootBranchWrite::release_source){
            release_refusal(metadata?"issuer":"requester",stage,reason,deadline,events,error);
        }
    }
    bool check_connection(const char* stage) noexcept{
        if(const auto* reason=invalid_reason()){report(stage,reason);return false;}
        pollfd socket{channel->fd(),POLLIN,0};
        const auto result=::poll(&socket,1,0);
        if(result!=0){
            const int error=result<0?errno:0;
            live.store(false);
            channel->shutdown();
            report(stage,result<0?"poll_error":"peer_event",socket.revents,error);
            return false;
        }
        if(const auto* reason=invalid_reason()){report(stage,reason);return false;}
        return true;
    }
};

RootJobBrokerLease::RootJobBrokerLease(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
RootJobBrokerLease::~RootJobBrokerLease()=default;
bool RootJobBrokerLease::valid() const noexcept {return impl_->valid();}
bool RootJobBrokerLease::permits(std::string_view plan) const noexcept {return plan==impl_->plan&&valid();}
bool RootJobBrokerLease::owns(const RootConfigReservation& metadata,const RootJobRecordSession& records,
                             std::string_view plan) const noexcept {
    return !impl_->writer&&impl_->metadata.get()==&metadata&&impl_->records.get()==&records&&permits(plan);
}
const RootBranchWriteScope* RootJobBrokerLease::branch_write_scope() const noexcept {
    return impl_->writer&&!impl_->metadata&&valid()?&*impl_->writer:nullptr;
}
const RootBranchWriteScope* RootJobBrokerLease::issued_branch_write_scope() const noexcept {
    return impl_->issued_scope_refusal()?nullptr:&*impl_->writer;
}
bool RootJobBrokerLease::writer_attached() const noexcept {
    return impl_->writer_ready.load()&&valid();
}
bool RootJobBrokerLease::acknowledge_writer_attachment() const noexcept {
    if(impl_->writer_challenge.empty()||!check_connection()||impl_->writer_ready.exchange(true)){return false;}
    try{
        send(*impl_->channel,std::string(writer_attached_tag)+impl_->writer_challenge,impl_->deadline,impl_->cancellation);
        return valid();
    }catch(...){
        impl_->live.store(false);
        impl_->channel->shutdown();
        return false;
    }
}
Clock::time_point RootJobBrokerLease::deadline() const noexcept {return impl_->deadline;}
bool RootJobBrokerLease::check_connection() const noexcept {
    return impl_->check_connection("connection");
}
bool RootJobBrokerLease::check_branch_write(const UpdateWindow& window) const noexcept {
    if(const auto* reason=impl_->issued_scope_refusal()){impl_->report("dispatch_scope",reason);return false;}
    if(!impl_->check_connection("dispatch_entry_connection")){return false;}
    if(!window.live()){impl_->report("dispatch_entry_window","window_closed");return false;}
    const auto& scope=*impl_->writer;
    if(scope.action==RootBranchWrite::release_source){
        const auto& readers=impl_->readers;
        if(!readers.release||!readers.release->check(release_boot(scope),*impl_->metadata,*impl_->records,*readers.boot,window)){
            impl_->live.store(false);
            impl_->channel->shutdown();
            impl_->report("dispatch_proof",readers.release?"refused":"missing");
            return false;
        }
    }
    if(!impl_->check_connection("dispatch_final_connection")){return false;}
    if(!window.live()){impl_->report("dispatch_final_window","window_closed");return false;}
    return true;
}

RootJobBrokerError request_root_job_preflight(int fd,RootJobBrokerPeer peer,Clock::time_point deadline,std::stop_token stop) noexcept {
    return preflight(fd,peer,deadline,stop,Preflight::request);
}
RootJobBrokerError accept_root_job_preflight(int fd,RootJobBrokerPeer peer,Clock::time_point deadline,std::stop_token stop) noexcept {
    return preflight(fd,peer,deadline,stop,Preflight::accept);
}
RootJobBrokerError complete_root_job_preflight(int fd,RootJobBrokerPeer peer,Clock::time_point deadline,std::stop_token stop) noexcept {
    return preflight(fd,peer,deadline,stop,Preflight::complete);
}

RootJobBrokerResult issue_root_job_lease(int fd,RootJobBrokerPeer peer,RootConfigPublisher& publisher,
    std::shared_ptr<const RootConfigReservation> metadata,std::shared_ptr<RootJobRecordSession> records,
    Clock::time_point deadline,std::stop_token stop) noexcept {
    try {
        validate_window(deadline,peer);
        auto channel=std::make_unique<Channel>(fd);
        channel->initialize();
        const auto plan=job_plan(metadata,records);
        const auto request=receive_request(*channel,peer,request_tag,plan,deadline,stop);
        storage::FileOperation op;op.deadline=deadline;op.stop=stop;
        const auto actual=publisher.inspect(op,RootMetadataRead::read_only);
        require(actual.reservation==metadata&&records->check(op).ok()&&metadata->valid()&&records->valid(),Error::denied);
        send(*channel,std::string(reply_tag)+request+lifetime(deadline),deadline,stop);
        auto state=std::make_unique<RootJobBrokerLease::Impl>(std::move(channel),std::string(plan),deadline,stop,std::move(metadata),std::move(records));
        return {Error::none,std::shared_ptr<const RootJobBrokerLease>(new RootJobBrokerLease(std::move(state)))};
    }catch(Error error){return {error,{}};}catch(...){return {Error::io,{}};}
}

RootJobBrokerResult request_root_job_lease(int fd,RootJobBrokerPeer peer,std::string_view plan,Clock::time_point deadline,
                                         std::stop_token stop) noexcept {
    try {
        validate_window(deadline,peer);
        require(peer.uid==0&&peer.gid==0&&digest(plan),Error::denied);
        auto channel=std::make_unique<Channel>(fd);channel->initialize();
        const auto until=request_lease(*channel,peer,request_tag,reply_tag,plan,deadline,stop);
        auto state=std::make_unique<RootJobBrokerLease::Impl>(std::move(channel),std::string(plan),until,stop);
        return {Error::none,std::shared_ptr<const RootJobBrokerLease>(new RootJobBrokerLease(std::move(state)))};
    }catch(Error error){return {error,{}};}catch(...){return {Error::io,{}};}
}

RootJobBrokerResult issue_root_branch_write_lease(int fd,RootJobBrokerPeer peer,RootConfigPublisher& publisher,
    std::shared_ptr<const RootConfigReservation> metadata,std::shared_ptr<RootJobRecordSession> records,
    RootBranchWriteScope branch,RootBranchReaders readers,const UpdateWindow& window,RootBranchPreflight preflight) noexcept {
    BranchBrokerDiagnostic diagnostic("issuer");
    try {
        auto channel=std::make_unique<Channel>(fd);channel->initialize();
        diagnostic.stage("scope");
        const bool deferred_ready=preflight==RootBranchPreflight::release_ready_pending;
        require(!deferred_ready||branch.action==RootBranchWrite::release_source,Error::invalid);
        const auto hash=writer_hash(branch);
        diagnostic.stage("ownership");
        require(job_plan(metadata,records)==hash.plan,Error::denied);
        diagnostic.stage("deadline");
        const auto deadline=writer_deadline(readers,window);
        diagnostic.deadline(deadline);
        validate_window(deadline,peer);
        const auto verify_inputs=[&]{
            storage::FileOperation op;op.deadline=deadline;op.stop=window.stop;
            diagnostic.stage("metadata");
            const auto actual=publisher.inspect(op,RootMetadataRead::read_only);
            diagnostic.stage("readers");
            check_writers(branch,readers,actual,*metadata,*records,window);
            diagnostic.stage("records");
            require(records->check(op).ok()&&metadata->valid()&&records->valid()&&window.live(),Error::denied);
            diagnostic.validated();
        };
        if(deferred_ready){
            verify_inputs();
            diagnostic.stage("preflight_ready");
            send(*channel,preflight_reply_tag,deadline,window.stop);
        }
        diagnostic.stage("receive_request");
        const auto request=receive_request(*channel,peer,writer_request_tag,hash.scope,deadline,window.stop);
        diagnostic.request_received();
        if(deferred_ready){
            diagnostic.stage("pre_reply_liveness");
            require(metadata->valid()&&records->valid()&&window.live(),Error::denied);
        }else{verify_inputs();}
        diagnostic.stage("send_reply");diagnostic.before_reply();
        send(*channel,std::string(writer_reply_tag)+request+lifetime(deadline),deadline,window.stop);
        diagnostic.reply_sent();diagnostic.stage("receive_attachment");
        const auto attached=receive_request(*channel,peer,writer_attached_tag,hash.scope,deadline,window.stop);
        diagnostic.stage("attachment");
        require(attached==request&&metadata->valid()&&records->valid()&&window.live(),Error::denied);
        diagnostic.stage("lease");
        auto state=std::make_unique<RootJobBrokerLease::Impl>(std::move(channel),hash.plan,deadline,window.stop,
            std::move(metadata),std::move(records),std::move(branch),std::move(readers));
        return {Error::none,std::shared_ptr<const RootJobBrokerLease>(new RootJobBrokerLease(std::move(state)))};
    }catch(Error error){diagnostic.report(error);return {error,{}};}
     catch(...){diagnostic.report(Error::io);return {Error::io,{}};}
}

RootJobBrokerResult request_root_branch_write_lease(int fd,RootJobBrokerPeer peer,RootBranchWriteScope scope,
    Clock::time_point deadline,std::stop_token stop) noexcept {
    BranchBrokerDiagnostic diagnostic("requester");
    try {
        diagnostic.stage("deadline");diagnostic.deadline(deadline);
        validate_window(deadline,peer);
        require(peer.uid==0&&peer.gid==0,Error::denied);
        diagnostic.stage("scope");
        const auto hash=writer_hash(scope);
        diagnostic.stage("channel");
        auto channel=std::make_unique<Channel>(fd);channel->initialize();
        std::string token;
        diagnostic.stage("exchange");
        const auto until=request_lease(*channel,peer,writer_request_tag,writer_reply_tag,hash.scope,deadline,stop,&token);
        diagnostic.stage("lease");
        auto state=std::make_unique<RootJobBrokerLease::Impl>(std::move(channel),hash.plan,until,stop,nullptr,nullptr,
            std::move(scope),RootBranchReaders{},std::move(token));
        return {Error::none,std::shared_ptr<const RootJobBrokerLease>(new RootJobBrokerLease(std::move(state)))};
    }catch(Error error){diagnostic.report(error);return {error,{}};}
     catch(...){diagnostic.report(Error::io);return {Error::io,{}};}
}
} // namespace sbk::edge::update
