#pragma once
#include "rauc_effect_instance.hpp"
#include "rauc_image_support.hpp"
#include "rauc_reader_source.hpp"
#include <sbk_edge/update/development/source_catalog.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sys/statvfs.h>

namespace sbk::edge::rauc_health_lab {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace channel = update::development;
template<class Bytes> Bytes unhex(const std::string& text) {
    Bytes out{}; need(boot_effect_record::hex(text, 2 * out.size()), "native digest identity");
    const auto digit = [](char c) { return c <= '9' ? static_cast<unsigned>(c - '0') : static_cast<unsigned>(c - 'a' + 10); };
    for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<unsigned char>(16 * digit(text[2*i]) + digit(text[2*i+1])); }
    return out;
}
inline native::ExecutableFileIdentity stamp(int fd) {
    struct stat s{}; need(!::fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_size > 0, "actual executable stamp");
    return {s.st_dev, s.st_ino, static_cast<std::uint64_t>(s.st_size), s.st_uid, s.st_gid, s.st_mode,
        static_cast<std::uint32_t>(s.st_nlink), s.st_mtim.tv_sec, s.st_ctim.tv_sec,
        static_cast<std::uint32_t>(s.st_mtim.tv_nsec), static_cast<std::uint32_t>(s.st_ctim.tv_nsec)};
}
inline void match_process(std::uint32_t pid, const native::ExecutableFileIdentity& expected) {
    // Intentional kernel magic link, never an API-provided file path.
    Fd exe(::open(("/proc/" + std::to_string(pid) + "/exe").c_str(), O_RDONLY | O_CLOEXEC));
    need(exe.get() >= 0 && stamp(exe.get()) == expected, "running executable differs from signed slot file");
}
inline void protected_write(int directory, const std::string& name, const std::string& bytes) {
    need(bytes.size() <= 4096, "native admission bound");
    Fd file(::openat(directory, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    need(file.get() >= 0 && !::fchmod(file.get(), 0600), "native admission create"); write_all(file.get(), bytes);
    need(!::fsync(file.get()) && !::fsync(directory), "native admission durability");
}
struct NativeSnapshot {
    std::shared_ptr<const native::ObservedLinuxSystem> system;
    std::shared_ptr<const channel::SupervisorStartupView> supervisor;
    std::shared_ptr<const native::ProtectedStartupFiles> startup;
    std::shared_ptr<const native::ObservedLinuxBoot> boot;
};
class NativeSource {
public:
    NativeSource(channel::StorageCatalogSettings settings, native::NorBootPolicy policy, Clock& clock, int journal)
        : settings_(std::move(settings)), policy_(std::move(policy)), clock_(clock) {
        need(settings_.startup && settings_.startup->supervisor, "protected supervisor required");
        const auto w = window(clock_);
        const auto captured = native::capture_linux_nor_boot(policy_, w); need(captured.boot != nullptr, "native owner boot");
        slot_ = captured.boot->facts().current_bootname; boot_ = captured.boot->facts().boot;
        need(slot_ == "A" || slot_ == "B", "closed slot");
        installed_ = rauc_install_support::installed_receipt(journal);
        const auto bytes = installed_.at("image_bytes").get<std::uint64_t>();
        need(installed_.at("version") == 2 && rauc_install_support::device_hash("/dev/vdb", bytes) == installed_.at("active_sha256").get<std::string>() &&
            rauc_install_support::device_hash("/dev/vdc", bytes) == installed_.at("candidate_sha256").get<std::string>(), "native current/fallback full image proof");
        paired_ = rauc_image_lab::verify_paired_image(installed_, slot_, read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36));
        readers_ = std::make_unique<root_reader_source::SlotPair>(slot_,installed_);
        match_process(static_cast<std::uint32_t>(::getpid()),stamp(readers_->current_helper_fd()));
        for (const auto& app : paired_.at("application_files")) {
            const auto id = app.at("id").get<std::string>(), path = '/' + app.at("path").get<std::string>();
            Fd file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)); need(file.get() >= 0, "slot application file");
            const auto identity = stamp(file.get()); need(identity.uid == 0 && !(identity.mode & 0022U) && identity.links == 1, "protected slot application");
            need(images_.emplace(id, identity).second, "unique slot application");
        }
        need(images_.size() == 4 && images_.contains("updater"), "four expected applications");
        const auto profile = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(settings_.hardware);
        need(profile.valid() && profile.profile->inventory().environment == domain::Environment::lab, "native LAB hardware profile");
        hardware_ = unhex<update::Digest>(profile.profile->sha256());
        auto pinned = native::read_pinned_configuration({settings_.hardware.parent_path(), settings_.hardware.filename().string(), 0}, window(clock_));
        need(pinned.configuration != nullptr, "protected hardware input"); hardware_file_ = std::move(pinned.configuration);
    }
    NativeSnapshot capture(const update::UpdateWindow& w) const {
        need(hardware_file_->check(w) == native::ReleaseFilesError::none, "hardware input changed");
        struct statvfs root{}; need(!::statvfs("/", &root) && (root.f_flag & ST_RDONLY), "running rootfs must be readonly");
        NativeSnapshot out;
        auto system = native::capture_linux_system(w); need(system.system != nullptr, "native system source"); out.system = std::move(system.system);
        need(out.system->facts().kernel_machine == "aarch64" && out.system->facts().memory.total_kib >= 196608 &&
            out.system->facts().memory.total_kib <= 262144, "explicit ARM64 256MiB LAB target");
        auto view = channel::capture_supervised_startup(*settings_.startup, out.system, w);
        need(view.view != nullptr, "supervised native process source"); out.supervisor = std::move(view.view);
        need(out.supervisor->startup().context.hardware == hardware_, "applied hardware differs from protected profile");
        std::vector<native::StartupFileBinding> files;
        for (std::size_t i = 0; i < out.supervisor->startup().services.size(); ++i) {
            const auto& source = out.supervisor->startup().services[i];
            files.push_back({source.component, settings_.startup->files[i], unhex<update::Digest>(source.metadata.sha256)});
        }
        auto startup = native::capture_startup_files(settings_.startup->root, 0, files, w);
        need(startup.files != nullptr, "persisted startup differs from applied receipts"); out.startup = std::move(startup.files);
        for (const auto& process : out.supervisor->processes()) {
            match_process(process.birth.pid, images_.at(process.component));
            Fd pidfd(static_cast<int>(::syscall(SYS_pidfd_open, process.birth.pid, 0)));
            rauc_confirmation_lab::check_requester(pidfd.get(), Json{{"pid", process.birth.pid}, {"birth", process.birth.start_ticks}, {"uid", process.uid}, {"gid", process.gid}});
        }
        auto boot = native::capture_linux_nor_boot(policy_, w); need(boot.boot != nullptr, "native boot recapture"); out.boot = std::move(boot.boot);
        need(out.boot->facts().boot == boot_ && out.boot->facts().current_bootname == slot_ && out.supervisor->check(w) == native::ReleaseFilesError::none &&
            out.startup->check(w) == native::ReleaseFilesError::none && w.live(), "native grant context expired");
        return out;
    }
    std::shared_ptr<const native::ProtectedPublication> publication(const update::UpdateWindow& w) const {
        return native::read_protected_publication({settings_.startup->supervisor->root, settings_.startup->supervisor->path, 0}, w).publication;
    }
    update::Digest digest(const channel::ServiceContext& c) const {
        const auto text = Json{{"format", "sbk.edge.qemu.native-health-admission"}, {"version", 1}, {"boot", hs(boot_)}, {"slot", slot_},
            {"active_sha256", installed_.at("active_sha256")}, {"candidate_sha256", installed_.at("candidate_sha256")},
            {"paired", paired_}, {"hardware", hs(c.hardware)}, {"config", hs(c.config)}, {"data", hs(c.data)}}.dump();
        return hash(text.data(), text.size());
    }
    void check_main(int pidfd, const Json& requester, const update::UpdateWindow& w) const {
        rauc_confirmation_lab::check_requester(pidfd, requester); match_process(requester.at("pid").get<std::uint32_t>(), images_.at("updater")); need(w.live(), "main check expired");
    }
    const native::NorBootPolicy& policy() const { return policy_; }
    const std::string& slot() const { return slot_; }
    const update::Identity& boot() const { return boot_; }
    const Json& paired() const { return paired_; }
    const root_reader_source::SlotPair& readers() const { return *readers_; }
    std::string release() const { return installed_.at(slot_ == "B" ? "candidate_sha256" : "active_sha256").get<std::string>(); }
private:
    channel::StorageCatalogSettings settings_; native::NorBootPolicy policy_; Clock& clock_;
    std::string slot_; update::Identity boot_{}; update::Digest hardware_{}; Json installed_, paired_;
    std::map<std::string, native::ExecutableFileIdentity> images_;
    std::shared_ptr<const native::PinnedConfiguration> hardware_file_;
    std::unique_ptr<root_reader_source::SlotPair> readers_;
};
}
