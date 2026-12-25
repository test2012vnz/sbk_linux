#pragma once

#include "rauc_install_support.hpp"
#include "rauc_reader_source.hpp"
#include <sbk_edge/update/development/installed_catalog.hpp>
#include <sbk_edge/update/development/root_branch_policy.hpp>
#include <dirent.h>
#include <sched.h>
#include <string>
#include <sys/mount.h>

namespace sbk::edge::rauc_config_slot_mount {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace reader = root_reader_source;

class MountNamespace final {
public:
    explicit MountNamespace(bool inherit_parent = false) {
        if (inherit_parent) {
            struct stat current{}, parent{};
            const auto parent_namespace = "/proc/" + std::to_string(::getppid()) + "/ns/mnt";
            need(!::stat("/proc/self/ns/mnt", &current) && !::stat(parent_namespace.c_str(), &parent) &&
                 current.st_dev == parent.st_dev && current.st_ino == parent.st_ino,
                 "inherited mount namespace parent");
        } else {
            need(!::unshare(CLONE_NEWNS), "inactive slot mount namespace");
        }
        need(!::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr),
             "inactive slot mount namespace propagation");
        identity_ = Fd(::open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC));
        stamp_ = reader::stat(identity_.get());
    }

    [[nodiscard]] bool current() const noexcept {
        struct stat actual{};
        return identity_.get() >= 0 && !::stat("/proc/self/ns/mnt", &actual) &&
            actual.st_dev == stamp_.st_dev && actual.st_ino == stamp_.st_ino;
    }

private:
    Fd identity_;
    struct stat stamp_{};
};

// Discover v2 before the actor captures authority. PinnedConfiguration binds
// its namespace, so fresh actor inputs must all be captured after this step.
inline std::unique_ptr<MountNamespace> enter_for_policy(std::string_view filename) {
    using update::development::root_branch_path;
    using update::development::load_installed_bootstrap;
    Clock clock;
    const auto operation = window(clock);
    const auto path = root_branch_path(Json(filename));
    const native::ProtectedFileLocation policy{path.parent_path(), path.filename().string(), 0};
    const auto before = native::read_pinned_configuration(policy, operation);
    need(before.configuration != nullptr, "mount namespace actor policy");
    const auto config = Json::parse(before.configuration->bytes());
    const bool inherit_parent = config.contains("mount_namespace");
    need(!inherit_parent || config.at("mount_namespace") == "inherited-private-lab",
         "mount namespace actor mode");
    if (!config.contains("installed_trust")) { return {}; }
    const auto trust_path = root_branch_path(config.at("installed_trust"));
    const auto trust = load_installed_bootstrap(trust_path, operation);
    need(trust.bootstrap != nullptr, "mount namespace installed trust");
    if (!trust.bootstrap->settings().slots) { return {}; }

    const auto digest = trust.bootstrap->sha256();
    auto scope = std::make_unique<MountNamespace>(inherit_parent);
    const auto after = native::read_pinned_configuration(policy, operation);
    const auto installed = load_installed_bootstrap(trust_path, operation);
    need(after.configuration && after.configuration->bytes() == before.configuration->bytes() &&
         installed.bootstrap && installed.bootstrap->sha256() == digest, "mount namespace actor inputs changed");
    return scope;
}

// The owning actor enters a private namespace. Its configured inactive-slot
// component_root is a protected, empty directory until the view is attached.
class View final {
public:
    View(const MountNamespace& scope, std::filesystem::path path, std::string device, dev_t identity)
        : scope_(scope), path_(std::move(path)), device_(std::move(device)), identity_(identity) {
        need(path_.is_absolute() && path_ != "/" && path_.lexically_normal() == path_, "inactive slot mount path");
    }
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    ~View() {
        if (mounted_ && scope_.current()) { (void)::umount2(path_.c_str(), UMOUNT_NOFOLLOW); }
    }

    void attach() {
        need(scope_.current() && !mounted_, "inactive slot mount namespace or view changed");
        const auto target = mountpoint();
        require_unclaimed();
        const auto mount = reader::readonly_block_mount(device_.c_str());
        const auto root = reader::readonly_mount_root(mount.get(), identity_);
        need(reader::stat(root.get()).st_ino == 2, "inactive slot ext4 root");
        need(!::syscall(SYS_move_mount, mount.get(), "", target.get(), "", MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_EMPTY_PATH),
             "attach inactive slot view");
        mounted_ = true;
        const Fd attached(::open(path_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        need(attached.get() >= 0 && reader::same_mount(root.get(), attached.get()), "inactive slot view changed on attach");
    }

    void release() {
        need(scope_.current() && mounted_ && !::umount2(path_.c_str(), UMOUNT_NOFOLLOW), "release inactive slot mount");
        mounted_ = false;
        require_unclaimed();
    }

    void require_unclaimed() const {
        need(scope_.current() && !mounted_, "inactive slot mount namespace or view changed");
        const Fd device(::open(device_.c_str(), O_RDONLY | O_EXCL | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        need(device.get() >= 0, "inactive slot block claim unavailable");
        const auto stamp = reader::stat(device.get());
        need(S_ISBLK(stamp.st_mode) && stamp.st_rdev == identity_, "inactive slot exclusive device identity");
    }

private:
    Fd mountpoint() const {
        constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
        Fd directory(::open("/", flags));
        const auto parts = path_.relative_path();
        for (auto part = parts.begin(); part != parts.end(); ++part) {
            Fd child(::openat(directory.get(), part->c_str(), flags));
            const auto stamp = reader::stat(child.get());
            need(stamp.st_uid == 0 && stamp.st_gid == 0 && (!(stamp.st_mode & 0022) || (stamp.st_mode & S_ISVTX)),
                 "inactive slot mount path owner");
            if (std::next(part) == parts.end()) {
                need(!(stamp.st_mode & 0022) && reader::same_mount(directory.get(), child.get()),
                     "inactive slot mountpoint already mounted or writable");
            }
            directory = std::move(child);
        }
        Fd scan_fd(::openat(directory.get(), ".", flags));
        auto* stream = ::fdopendir(scan_fd.get());
        need(stream != nullptr, "scan inactive slot mountpoint");
        (void)scan_fd.release();
        const std::unique_ptr<DIR, int (*)(DIR*)> scan(stream, ::closedir);
        errno = 0;
        while (const auto* entry = ::readdir(scan.get())) {
            const std::string_view leaf(entry->d_name);
            need(leaf == "." || leaf == "..", "inactive slot mountpoint must be empty");
            errno = 0;
        }
        need(errno == 0, "scan inactive slot mountpoint failed");
        return directory;
    }

    const MountNamespace& scope_;
    const std::filesystem::path path_;
    const std::string device_;
    const dev_t identity_;
    bool mounted_{};
};

inline std::unique_ptr<View> open(const update::development::InstalledTrustSettings& trust,
        const native::NorBootPolicy& nor, const native::ObservedLinuxBoot& boot, const update::UpdateWindow& operation,
        const MountNamespace* scope) {
    if (!trust.slots) { return {}; }
    rauc_effect_peer::lab_image();
    need(scope && scope->current(), "inactive slot needs the actor's private namespace");
    const auto& facts = boot.facts();
    const auto roles = rauc_install_support::roles(facts.current_bootname);
    need(roles && nor.slots.size() == 2, "inactive slot boot roles");
    const auto other = std::ranges::find(nor.slots, roles->target().name, &native::BootRootSlot::bootname);
    need(other != nor.slots.end() && other->id != facts.current_slot, "inactive slot boot binding");
    const auto configured = std::ranges::find(*trust.slots, other->id, &update::development::InstalledSlotSettings::slot);
    need(configured != trust.slots->end(), "inactive slot mount policy");
    const auto device = rauc_install_support::identity(roles->target());
    need(!device.readonly && boot.check_slot_device(other->id, {device.major_number, device.minor_number}, operation) ==
             native::ReleaseFilesError::none, "inactive slot mount device binding");
    auto view = std::make_unique<View>(*scope, configured->component_root, roles->target().device,
        ::makedev(device.major_number, device.minor_number));
    view->attach();
    return view;
}
}  // namespace sbk::edge::rauc_config_slot_mount
