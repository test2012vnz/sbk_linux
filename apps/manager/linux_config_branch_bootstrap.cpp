#include <sbk_edge/manager/linux/config_branch_bootstrap.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <algorithm>
#include <grp.h>
#include <linux/capability.h>
#include <new>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sbk::edge::manager::linux {
namespace {
namespace native=platform::linux;
using Error=native::ReleaseFilesError;
struct Failure {Error error;};
void need(bool condition,Error error=Error::invalid_document){if(!condition){throw Failure{error};}}
bool hex(std::string_view s,std::size_t n){return s.size()==n&&s.find_first_not_of('0')!=s.npos&&s.find_first_not_of("0123456789abcdef")==s.npos;}
template<class Bytes> std::string hex_bytes(const Bytes& bytes){
    constexpr char digits[]="0123456789abcdef";std::string out(bytes.size()*2,'0');
    for(std::size_t i=0;i<bytes.size();++i){out[2*i]=digits[bytes[i]>>4U];out[2*i+1]=digits[bytes[i]&15U];}return out;
}
bool matches_id(const std::optional<update::Identity>& reference,const std::optional<std::string>& context){
    return reference ? context && hex_bytes(*reference)==*context : !context;
}
void policy(const native::ProtectedFileLocation& location,std::string_view name){
    need(::geteuid()==0&&location.authority_uid==0,Error::unsafe);
    need(location.root.is_absolute()&&location.path==name,Error::invalid_policy);
}
void checked(Error error){if(error!=Error::none){throw Failure{error};}}
class NativeBootAuthority final : public ConfigBranchBootAuthority {
public:
    NativeBootAuthority(ConfigBranchBootIdentity identity,update::UpdateWindow window,std::int64_t until,
        std::shared_ptr<const RootInstallContext> context,std::unique_ptr<platform::DurableFiles> selection_lock,
        std::shared_ptr<const native::PinnedConfiguration> selection,std::shared_ptr<const native::ObservedLinuxBoot> boot,
        std::shared_ptr<const native::ObservedLinuxSystem> system,std::shared_ptr<const native::VerifiedReleaseFiles> release)
        :ConfigBranchBootAuthority(std::move(identity)),window_(window),until_(until),context_(std::move(context)),
         selection_lock_(std::move(selection_lock)),selection_(std::move(selection)),boot_(std::move(boot)),system_(std::move(system)),release_(std::move(release)) {}
    bool valid() const noexcept override {const auto now=window_.sample();return now&&now->monotonic_ms<until_;}
private:
    const update::UpdateWindow window_;
    const std::int64_t until_;
    const std::shared_ptr<const RootInstallContext> context_;
    const std::unique_ptr<platform::DurableFiles> selection_lock_;
    const std::shared_ptr<const native::PinnedConfiguration> selection_;
    const std::shared_ptr<const native::ObservedLinuxBoot> boot_;
    const std::shared_ptr<const native::ObservedLinuxSystem> system_;
    const std::shared_ptr<const native::VerifiedReleaseFiles> release_;
};
}
struct RootInstallContext::Impl {
    std::shared_ptr<const storage::ConfigInstallContext> parsed;
    std::unique_ptr<platform::DurableFiles> lock;
    std::shared_ptr<const native::PinnedConfiguration> pin;
};
RootInstallContext::RootInstallContext(std::unique_ptr<Impl> impl):impl_(std::move(impl)) {}
RootInstallContext::~RootInstallContext()=default;
std::string_view RootInstallContext::context_id() const noexcept {return impl_->parsed->context_id;}
std::uint64_t RootInstallContext::revision() const noexcept {return impl_->parsed->revision;}
std::span<const RootInstalledSlot> RootInstallContext::slots() const noexcept {return impl_->parsed->slots;}
Error RootInstallContext::check(const update::UpdateWindow& window) const noexcept {
    if(!window.live()){return Error::window_closed;}
    if(!impl_->lock->check_root().ok()){return Error::changed;}
    return impl_->pin->check(window);
}
RootInstallContextResult capture_root_install_context(const native::ProtectedFileLocation& location,const update::UpdateWindow& window) noexcept {
    try {
        policy(location,"install-context.json");need(window.live(),Error::window_closed);
        auto lock=native::open_existing_durable_files(location.root);need(lock.ok(),Error::unsafe);
        auto pin=native::read_pinned_configuration(location,window);checked(pin.error);need(bool(pin.configuration),Error::io);
        const auto parsed=storage::parse_config_install_context(pin.configuration->bytes());
        need(bool(parsed.context),parsed.error==storage::ConfigInstallContextError::capacity?Error::capacity:Error::invalid_document);
        auto impl=std::make_unique<RootInstallContext::Impl>();impl->parsed=parsed.context;
        impl->lock=std::move(lock.files);impl->pin=std::move(pin.configuration);
        auto context=std::shared_ptr<const RootInstallContext>(new RootInstallContext(std::move(impl)));checked(context->check(window));
        return {Error::none,std::move(context)};
    } catch(const Failure& e){return {e.error};}catch(const std::bad_alloc&){return {Error::capacity};}catch(...){return {Error::invalid_document};}
}
ConfigBranchNativeBootResult capture_config_branch_native_boot(const ConfigBranchNativeBootPaths& paths,
    std::shared_ptr<const native::ObservedLinuxBoot> boot,std::shared_ptr<const native::VerifiedReleaseFiles> release,
    const update::UpdateWindow& window) noexcept {
    try {
        policy(paths.install_context,"install-context.json");policy(paths.selection,"selection.json");
        need(paths.install_context.root!=paths.selection.root,Error::invalid_policy);
        const auto now=window.sample();need(now.has_value(),Error::window_closed);
        need(window.deadline_ms-now->monotonic_ms<=30000,Error::invalid_policy);
        need(boot&&release,Error::process_unavailable);checked(boot->check(window));checked(release->check(window));
        const auto system=native::capture_linux_system(window);checked(system.error);need(bool(system.system),Error::process_unavailable);
        const auto& facts=boot->facts();const auto& reference=release->reference().reference();
        need(facts.boot==system.system->facts().boot&&reference.slot==facts.current_slot&&release->role()==update::InstallationRole::current,Error::installation_pair);
        checked(release->match_executable("manager",system.system->facts().executable,window));
        checked(release->check_config_branch_reader(window));
        const auto context=capture_root_install_context(paths.install_context,window);checked(context.error);need(bool(context.context),Error::io);
        auto selection_lock=native::open_existing_durable_files(paths.selection.root);need(selection_lock.ok(),Error::unsafe);
        const auto pinned=native::read_pinned_configuration(paths.selection,window);checked(pinned.error);need(bool(pinned.configuration),Error::io);
        auto selection=storage::parse_config_branch_selections(pinned.configuration->bytes());
        need(bool(selection.document),selection.error==storage::ConfigBranchSelectionError::capacity?Error::capacity:Error::invalid_document);
        const auto installed=std::find_if(context.context->slots().begin(),context.context->slots().end(),[&](const auto& s){return s.slot==facts.current_slot;});
        need(installed!=context.context->slots().end(),Error::installation_pair);
        const auto digest=hex_bytes(reference.manifest);
        need(installed->release_sha256==digest,Error::manifest_mismatch);
        if(reference.installed_slot){
            const auto& lineage=reference.installed_slot->lineage;
            need(lineage.generation==installed->generation&&matches_id(lineage.install_operation,installed->operation_id)&&
                matches_id(lineage.job,installed->job_id),Error::installation_pair);
            const auto reader=release->config_branch_slot_reader(window);
            checked(reader.error);need(reader.device.has_value(),Error::installation_pair);
            checked(boot->check_slot_device(reference.slot,*reader.device,window));
        }
        const auto& slots=selection.document->selections().slots;
        const auto row=std::find_if(slots.begin(),slots.end(),[&](const auto& s){return s.slot==facts.current_slot;});
        need(row!=slots.end()&&row->release_sha256==digest&&row->install_generation==installed->generation&&
            row->install_operation_id==installed->operation_id&&row->job_id==installed->job_id,Error::installation_pair);
        checked(context.context->check(window));checked(pinned.configuration->check(window));
        checked(boot->check(window));checked(system.system->check(window));checked(release->check(window));
        need(selection_lock.files->check_root().ok(),Error::changed);
        const auto boot_id=hex_bytes(facts.boot);need(hex(boot_id,32),Error::invalid_document);
        const auto until=std::min({window.deadline_ms,boot->valid_until_ms(),system.system->valid_until_ms(),release->valid_until_ms()});
        auto authority=std::make_shared<NativeBootAuthority>(ConfigBranchBootIdentity{boot_id,facts.current_slot,digest,installed->generation,
            installed->operation_id,installed->job_id,selection.document->sha256()},window,until,context.context,std::move(selection_lock.files),
            pinned.configuration,std::move(boot),system.system,std::move(release));
        need(authority->valid(),Error::window_closed);return {Error::none,std::move(authority),std::move(selection.document)};
    } catch(const Failure& e){return {e.error};}catch(const std::bad_alloc&){return {Error::capacity};}catch(...){return {Error::invalid_document};}
}

bool drop_config_branch_privileges(uid_t uid,gid_t gid) noexcept {
    if(!uid||!gid||uid==static_cast<uid_t>(-1)||gid==static_cast<gid_t>(-1)||::getuid()||::geteuid()){
        return false;
    }
    if(::prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)||::prctl(PR_SET_KEEPCAPS,0,0,0,0)||
        ::prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0)||
        ::setgroups(0,nullptr)||::setresgid(gid,gid,gid)||::setresuid(uid,uid,uid)){
        return false;
    }
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3,0};
    const __user_cap_data_struct empty[_LINUX_CAPABILITY_U32S_3]{};
    if(::syscall(SYS_capset,&header,empty)){return false;}
    uid_t real_uid{},effective_uid{},saved_uid{};
    gid_t real_gid{},effective_gid{},saved_gid{};
    return !::getresuid(&real_uid,&effective_uid,&saved_uid)&&real_uid==uid&&effective_uid==uid&&saved_uid==uid&&
        !::getresgid(&real_gid,&effective_gid,&saved_gid)&&real_gid==gid&&effective_gid==gid&&saved_gid==gid&&
        ::getgroups(0,nullptr)==0;
}
} // namespace sbk::edge::manager::linux
