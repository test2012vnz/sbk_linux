#pragma once

#include <sbk_edge/manager/linux/config_branch_bootstrap.hpp>
#include <sbk_edge/manager/linux/config_branch_broker.hpp>
#include "config_branch_prepare_channel.hpp"
#include <sbk_edge/manager/config_branch_files.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/update/development/installed_bootstrap.hpp>
#include <sbk_edge/update/development/root_branch_policy.hpp>
#include <sbk_edge/update/root_job_broker.hpp>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <variant>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace sbk::edge::manager::development::branch_foreground {
namespace native = platform::linux;

inline void require(bool value, const char* error) {
    if (!value) { throw std::runtime_error(error); }
}

class Clock final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override {
        const auto host = native::LinuxHostClock{}.sample();
        if (!host) { return {}; }
        const auto middle = host->monotonic_before_ns + (host->monotonic_after_ns - host->monotonic_before_ns) / 2;
        return update::ClockPair{middle / 1'000'000, host->boottime_ns / 1'000'000};
    }
};

inline std::filesystem::path path(const nlohmann::json& value) {
    const auto text = value.get<std::string>();
    const std::filesystem::path result(text);
    require(text.size() <= 1024 && text.find('\0') == text.npos && result.is_absolute() &&
        result != "/" && result.lexically_normal() == result, "manager_branch_path");
    return result;
}

template<class Integer>
Integer number(const nlohmann::json& value) {
    require(value.is_number_unsigned() &&
        value.get<std::uint64_t>() <= std::numeric_limits<Integer>::max(), "manager_branch_number");
    return value.get<Integer>();
}

class BrokerDescriptor {
public:
    explicit BrokerDescriptor(int fd):fd_(fd) {}
    ~BrokerDescriptor(){(void)::close(fd_);}
    BrokerDescriptor(const BrokerDescriptor&)=delete;
    BrokerDescriptor& operator=(const BrokerDescriptor&)=delete;
    int get() const noexcept{return fd_;}
private:
    const int fd_;
};

struct RootHandoff {
    std::unique_ptr<BrokerDescriptor> socket;
    update::RootJobBrokerPeer root;
    std::optional<update::RootBranchWriteScope> scope;
    std::filesystem::path peer_key;
    std::filesystem::path prepared_peer_key;
    AuthContext principal;
    OwnerId actor;
    std::shared_ptr<const native::PinnedConfiguration> plan_input;
    std::string activation_plan_sha256;
    bool preflight_ready{};
    std::shared_ptr<const BrokerDescriptor> prepare_channel{};
};

inline AuthContext root_principal() {
    std::array<unsigned char,16> random{};
    require(RAND_bytes(random.data(),static_cast<int>(random.size()))==1,"manager_branch_principal");
    constexpr char digits[]="0123456789abcdef";
    OwnerId session{};
    for(std::size_t i=0;i<random.size();++i){
        session[2*i]=digits[random[i]>>4U];
        session[2*i+1]=digits[random[i]&15U];
    }
    require(valid_owner_id(session),"manager_branch_principal");
    return {session};
}

inline int checked_descriptor(const nlohmann::json& value) {
    const auto fd=number<int>(value);
    int domain{},type{},credentials{};
    socklen_t size=sizeof(domain);
    require(fd>STDERR_FILENO&&!::getsockopt(fd,SOL_SOCKET,SO_DOMAIN,&domain,&size)&&domain==AF_UNIX,
        "manager_branch_writer_descriptor");
    size=sizeof(type);
    require(!::getsockopt(fd,SOL_SOCKET,SO_TYPE,&type,&size)&&type==SOCK_SEQPACKET,"manager_branch_writer_descriptor");
    size=sizeof(credentials);
    require(!::getsockopt(fd,SOL_SOCKET,SO_PASSCRED,&credentials,&size)&&credentials==1&&
        !::fcntl(fd,F_SETFD,FD_CLOEXEC),"manager_branch_writer_descriptor");
    sockaddr_storage peer{};
    size=sizeof(peer);
    require(!::getpeername(fd,reinterpret_cast<sockaddr*>(&peer),&size)&&peer.ss_family==AF_UNIX,
        "manager_branch_writer_connected_descriptor");
    return fd;
}

inline RootHandoff broker(const nlohmann::json& settings) {
    auto socket=std::make_unique<BrokerDescriptor>(checked_descriptor(settings.at("descriptor")));
    const auto root_pid=number<std::int32_t>(settings.at("root_pid"));
    const auto actor=parse_owner_id(settings.at("actor_id").get<std::string>());
    require(root_pid>0&&actor.has_value(),"manager_branch_writer_identity");
    const bool preflight=settings.contains("preflight_ready");
    require(!preflight||(settings.at("preflight_ready").is_boolean()&&settings.at("preflight_ready")==true),
        "manager_branch_preflight_settings");
    return {std::move(socket),{root_pid,0,0},{},path(settings.at("peer_key")),{},root_principal(),*actor,{}, {},preflight};
}

inline RootHandoff writer(const nlohmann::json& settings,const update::UpdateWindow& window) {
    require(settings.is_object()&&settings.size()==14+settings.count("preflight_ready")+settings.count("prepare_descriptor"),
        "manager_branch_writer_settings");
    auto handoff=broker(settings);
    auto binding=update::development::read_root_branch_scope(settings,window);
    handoff.scope=std::move(binding.scope);
    handoff.plan_input=std::move(binding.plan);
    if(settings.contains("prepare_descriptor")){
        require(handoff.scope->action==update::RootBranchWrite::prepare||handoff.scope->action==update::RootBranchWrite::recover,
            "manager_branch_prepare_scope");
        const auto fd=checked_descriptor(settings.at("prepare_descriptor"));
        require(fd!=handoff.socket->get(),"manager_branch_prepare_descriptor_alias");
        handoff.prepare_channel=std::make_shared<const BrokerDescriptor>(fd);
    }
    return handoff;
}

inline void read_peers(RootHandoff& handoff,const nlohmann::json& settings) {
    handoff.prepared_peer_key=path(settings.at("prepared_peer_key"));
    require(handoff.prepared_peer_key!=handoff.peer_key,"manager_branch_activation_distinct_peers");
}

inline RootHandoff installation(const nlohmann::json& settings,const update::UpdateWindow& window) {
    require(settings.is_object()&&settings.size()==4,"manager_branch_install_settings");
    const auto actor=parse_owner_id(settings.at("actor_id").get<std::string>());
    require(actor.has_value(),"manager_branch_install_actor");
    auto plan=update::development::read_root_branch_plan(settings.at("plan_path"),window);
    RootHandoff handoff{{},{},{},path(settings.at("peer_key")),{},root_principal(),*actor,std::move(plan.input),{}};
    read_peers(handoff,settings);
    return handoff;
}

inline RootHandoff activation(const nlohmann::json& settings,const update::UpdateWindow& window) {
    require(settings.is_object()&&settings.size()==6+settings.count("preflight_ready"),"manager_branch_activation_settings");
    auto handoff=broker(settings);
    read_peers(handoff,settings);
    auto plan=update::development::read_root_branch_plan(settings.at("plan_path"),window);
    const auto canonical=storage::encode_config_branch_plan(plan.plan);
    require(canonical.has_value(),"manager_branch_activation_plan");
    const auto digest=config::OpenSslProfileHasher{}.digest(*canonical);
    require(digest.has_value(),"manager_branch_activation_plan_digest");
    handoff.activation_plan_sha256=*digest;
    handoff.plan_input=std::move(plan.input);
    return handoff;
}

using BootPolicy = std::variant<native::NorBootPolicy, native::EmmcBootPolicy>;

inline native::EmmcBootPartition emmc_partition(const nlohmann::json& object) {
    require(object.is_object() && object.size() == 3, "manager_branch_emmc_partition");
    return {number<std::uint32_t>(object.at("number")), number<std::uint64_t>(object.at("start_sector")),
        number<std::uint64_t>(object.at("sectors"))};
}

inline BootPolicy boot_policy(const nlohmann::json& object) {
    if (object.contains("backend")) {
        require(object.size() == 3 && object.at("backend") == "horus-emmc-misc-v1", "manager_branch_boot_backend");
        const auto& slots = object.at("slots");
        require(slots.is_array() && slots.size() == 2, "manager_branch_boot_slots");
        native::EmmcBootPolicy policy{emmc_partition(object.at("misc")), {}};
        for (std::size_t index = 0; index < policy.slots.size(); ++index) {
            const auto& slot = slots.at(index);
            require(slot.is_object() && slot.size() == 3, "manager_branch_boot_slot");
            policy.slots[index] = {slot.at("id").get<std::string>(), emmc_partition(slot.at("fit")),
                emmc_partition(slot.at("rootfs"))};
        }
        require(native::valid_emmc_boot_policy(policy), "manager_branch_boot_policy");
        return policy;
    }
    require(object.is_object() && object.size() == 7, "manager_branch_boot_policy");
    native::NorBootPolicy policy{object.at("mtd_name").get<std::string>(), number<std::uint32_t>(object.at("mtd_bytes")),
        number<std::uint32_t>(object.at("erase_bytes")), number<std::uint32_t>(object.at("environment_bytes")),
        number<std::uint32_t>(object.at("maximum_attempts")), number<std::uint64_t>(object.at("environment_offset")), {}};
    const auto& slots = object.at("slots");
    require(slots.is_array() && slots.size() <= 8, "manager_branch_boot_slots");
    for (const auto& slot : slots) {
        require(slot.is_object() && slot.size() == 3, "manager_branch_boot_slot");
        policy.slots.push_back({slot.at("id").get<std::string>(), slot.at("bootname").get<std::string>(),
            slot.at("serial").get<std::string>()});
    }
    require(native::valid_nor_boot_policy(policy), "manager_branch_boot_policy");
    return policy;
}

inline native::LinuxBootResult capture_boot(const BootPolicy& policy, const update::UpdateWindow& window) {
    if (const auto* emmc = std::get_if<native::EmmcBootPolicy>(&policy)) {
        return native::capture_linux_emmc_boot(*emmc, window);
    }
    return native::capture_linux_nor_boot(std::get<native::NorBootPolicy>(policy), window);
}

struct Handoff {
    std::filesystem::path legacy, registry, branches;
    std::string legacy_branch_id;
    linux::ConfigBranchNativeBootResult boot;
    std::chrono::steady_clock::time_point deadline;
    // Keeps Root's fence locked until Manager owns the registry. It is never
    // used as a writable store after the privilege drop.
    std::shared_ptr<storage::BranchAbandonmentIndex> boot_fence{};
    ConfigBranchPrepare::RecordTarget record_target{};
};

using ObserveVerifiedBoot = std::function<void(const BootPolicy&, const linux::ConfigBranchNativeBootPaths&,
    const update::development::InstalledBootstrap&, const native::SignatureVerifiedRelease&, const update::UpdateWindow&)>;

// The caller pins the root-owned startup document and retains the clock until
// the Manager handoff is complete. Only the archive for the running slot is
// verified here. The retained-reader and writer admission path is independent.
inline Handoff capture(const nlohmann::json& settings, const std::filesystem::path& legacy, const Clock& clock,
                       const native::PinnedConfiguration& startup, const update::UpdateWindow& operation,
                       const RootHandoff* root_handoff = nullptr, const ObserveVerifiedBoot& observe_boot = {}) {
    require(settings.is_object() && settings.size() == 9+settings.count("abandonment_root"), "manager_branch_settings");
    const auto uid = number<uid_t>(settings.at("uid"));
    const auto gid = number<gid_t>(settings.at("gid"));
    require(uid > 0 && gid > 0 && uid != static_cast<uid_t>(-1) && gid != static_cast<gid_t>(-1),
        "manager_branch_service_identity");
    const linux::ConfigBranchNativeBootPaths roots{
        {path(settings.at("install_context_root")), "install-context.json", 0},
        {path(settings.at("selection_root")), "selection.json", 0}};
    const auto registry = path(settings.at("registry_root"));
    const auto branches = path(settings.at("branches_root"));
    const auto legacy_id = settings.at("legacy_branch_id").get<std::string>();
    require(legacy_id.size()==32 && legacy_id.find_first_not_of('0')!=legacy_id.npos &&
        legacy_id.find_first_not_of("0123456789abcdef")==legacy_id.npos, "manager_branch_legacy_id");
    require(registry != branches && registry != legacy && branches != legacy, "manager_branch_data_roots");
    const auto policy = boot_policy(settings.at("boot_policy"));
    const auto trusted = update::development::load_installed_bootstrap(path(settings.at("installed_trust")), operation);
    require(trusted.bootstrap != nullptr, "manager_branch_installed_trust");

    const auto& trust = trusted.bootstrap->settings();
    const auto now = clock.now();
    require(now && operation.live(), "manager_branch_clock");
    const update::UpdateWindow verification{clock, *now, std::min(operation.deadline_ms,
        now->monotonic_ms + trust.prepare_timeout_ms), operation.suspend_ms, operation.stop};
    native::LinuxBootResult boot;
    auto current = trust.current;
    if (trust.slots) {
        boot = capture_boot(policy, verification);
        require(boot.boot != nullptr, "manager_branch_actual_boot");
        const auto committed = linux::capture_root_install_context(roots.install_context, verification);
        require(committed.context != nullptr, "manager_branch_install_context");
        const auto rows = committed.context->slots();
        const auto row = std::ranges::find(rows, boot.boot->facts().current_slot, &storage::ConfigInstalledSlot::slot);
        require(row != rows.end(), "manager_branch_installed_slot");
        auto archive = update::development::resolve_installed_slot_archive(*trusted.bootstrap, *row,
            update::InstallationRole::current, verification);
        require(archive && committed.context->check(verification) == native::ReleaseFilesError::none,
            "manager_branch_installed_slot");
        current = std::move(*archive);
    }
    auto signed_release = update::development::verify_retained_slot_archive(trust, current.stage_root,
        current.identity, verification, native::StagingAccess::owner);
    if (!signed_release.release) {
        throw std::runtime_error("manager_branch_signature_" +
            std::to_string(static_cast<unsigned>(signed_release.error)) + "_" + std::to_string(signed_release.child_exit_code));
    }
    if (observe_boot) { observe_boot(policy, roots, *trusted.bootstrap, *signed_release.release, verification); }
    auto files = native::verify_release_files(current.files, std::move(signed_release.release), verification);
    require(files.files != nullptr, "manager_branch_release_files");
    if(settings.contains("abandonment_root")){
        require(files.files->check_config_branch_reader(verification,true,true)==native::ReleaseFilesError::none,
            "manager_branch_abandonment_signed_reader");
    }
    // Signature and file hashing can outlive the initial 500 ms role sample.
    // Capture a fresh boot proof for the handoff. The issuer below binds it to
    // the already verified current reference, so a changed slot is rejected.
    boot = capture_boot(policy, verification);
    require(boot.boot != nullptr, "manager_branch_actual_boot");
    auto grant = linux::capture_config_branch_native_boot(roots, std::move(boot.boot), std::move(files.files), verification);
    if (!grant.authority || !grant.selection) {
        throw std::runtime_error("manager_branch_boot_authority_" + std::to_string(static_cast<unsigned>(grant.error)));
    }
    const auto startup_error = startup.check(verification);
    const auto trust_error = trusted.bootstrap->check(verification);
    const auto authority_live = grant.authority->valid();
    if (startup_error != native::ReleaseFilesError::none || trust_error != native::ReleaseFilesError::none || !authority_live) {
        throw std::runtime_error("manager_branch_boot_authority_inputs_" +
            std::to_string(static_cast<unsigned>(startup_error)) + "_" +
            std::to_string(static_cast<unsigned>(trust_error)) + "_" + (authority_live ? "live" : "expired"));
    }
    require(!root_handoff || root_handoff->plan_input->check(verification) == native::ReleaseFilesError::none,
        "manager_branch_writer_plan_changed");
    const auto sample = verification.sample();
    require(sample.has_value(), "manager_branch_clock");
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(verification.deadline_ms - sample->monotonic_ms);
    std::shared_ptr<storage::BranchAbandonmentIndex> fence;
    ConfigBranchPrepare::RecordTarget record_target;
    const auto prepare=root_handoff&&root_handoff->scope&&
        (root_handoff->scope->action==update::RootBranchWrite::prepare||root_handoff->scope->action==update::RootBranchWrite::recover);
    require(bool(root_handoff&&root_handoff->prepare_channel)==bool(prepare&&settings.contains("abandonment_root")),
        "manager_branch_prepare_channel_scope");
    if(root_handoff&&root_handoff->prepare_channel){
        record_target=[fd=root_handoff->prepare_channel,peer=root_handoff->root](const auto& target,bool recover,auto work){
            using namespace linux::branch_prepare_channel;
            const auto message=frame(recover?Kind::existing_target:Kind::new_target,target);
            if(send(fd->get(),message,work)&&receive(fd->get(),peer,work)==frame(Kind::durable,target)){
                return storage::StoreOutcome::saved;
            }
            return live(work)?storage::StoreOutcome::recovery_required:storage::StoreOutcome::cancelled;
        };
    }
    if(settings.contains("abandonment_root")){
        const auto root=path(settings.at("abandonment_root"));
        require(root!=registry&&root!=branches&&root!=legacy&&root!=roots.install_context.root&&root!=roots.selection.root,
            "manager_branch_abandonment_root_alias");
        if(!root_handoff||!root_handoff->socket){
            auto locked=native::open_existing_durable_files(root);
            require(locked.ok(),"manager_branch_abandonment_fence");
            fence=std::make_shared<storage::BranchAbandonmentIndex>(std::move(locked.files));
            const auto row=std::ranges::find(grant.selection->selections().slots,grant.authority->identity().slot,
                &storage::ConfigBranchSlotSelection::slot);
            require(row!=grant.selection->selections().slots.end()&&fence->admit(row->install_operation_id.value_or(""),
                row->job_id.value_or(""),row->branch_id,{deadline,verification.stop})==storage::StoreOutcome::loaded,
                "manager_branch_abandonment_boot_fenced");
        }
        // A broker-phase Root actor already owns the same exclusive fence.
        // Manager obtains write authority only from its authenticated broker.
    }
    require(linux::drop_config_branch_privileges(uid, gid), "manager_branch_drop_identity");
    require(grant.authority->valid(), "manager_branch_handoff_expired");
    return {legacy, registry, branches, legacy_id, std::move(grant), deadline,std::move(fence),std::move(record_target)};
}

inline ConfigBranchStartupResult open(Handoff handoff, std::string hardware_sha256) {
    auto registry = native::open_existing_durable_files(handoff.registry);
    auto branches = native::open_existing_durable_files(handoff.branches);
    require(registry.ok() && branches.ok(), "manager_branch_existing_data");
    ConfigBranchStartupOptions options{
        std::make_unique<storage::ConfigBranchRegistry>(std::move(registry.files)),
        make_config_branch_directory_factory(std::move(branches.files)), handoff.legacy_branch_id,
        [path = std::move(handoff.legacy)] {
            auto opened = native::open_existing_durable_files(path);
            return BranchFilesOpen{opened.error, std::move(opened.files)};
        }, std::move(hardware_sha256), {}, {},std::move(handoff.record_target)};
    storage::FileOperation operation;
    operation.deadline = handoff.deadline;
    auto selected = open_config_branch_startup(std::move(options), std::move(handoff.boot.selection),
        std::move(handoff.boot.authority), operation);
    require(selected.outcome == storage::StoreOutcome::loaded && selected.store && selected.branches &&
        selected.version && selected.authority && selected.authority->valid(), "manager_branch_selected_store");
    return selected;
}
} // namespace sbk::edge::manager::development::branch_foreground
