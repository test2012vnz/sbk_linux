#include <sbk_edge/platform/linux/release_files.hpp>
#include <sbk_edge/platform/linux/config_branch_reader_note.hpp>
#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include "update_file_support.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <limits>
#include <linux/magic.h>
#include <linux/stat.h>
#include <set>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace sbk::edge::platform::linux {
namespace {
using namespace update_file_detail;
bool same_identity(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_uid == b.st_uid && a.st_gid == b.st_gid && a.st_mode == b.st_mode;
}
bool same_node(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
std::optional<std::uint64_t> mount_identity(int fd) noexcept {
    struct statx info{};
    if (::syscall(SYS_statx, fd, "", AT_EMPTY_PATH, STATX_MNT_ID, &info) || !(info.stx_mask & STATX_MNT_ID)) { return {}; }
    return info.stx_mnt_id;
}
bool same_file(const struct stat& a, const struct stat& b) {
    return same_identity(a, b) && a.st_size == b.st_size && a.st_nlink == b.st_nlink &&
        a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
bool absolute_root(const std::filesystem::path& path) {
    const auto text = path.string();
    return path.is_absolute() && path.lexically_normal() == path && text.size() <= 1024 && text.find('\0') == text.npos;
}
Fd directory(const std::filesystem::path& path, std::uint32_t authority) {
    need(absolute_root(path), Error::invalid_policy);
    Fd current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)); need(current.get() >= 0, Error::io);
    for (const auto& part : path.relative_path()) {
        if (part.empty()) { continue; }
        Fd next(::openat(current.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct stat stamp{};
        need(next.get() >= 0 && !::fstat(next.get(), &stamp), Error::unsafe);
        const bool trusted_sticky = stamp.st_uid == 0 && (stamp.st_mode & S_ISVTX);
        need((stamp.st_uid == 0 || stamp.st_uid == authority) && (!(stamp.st_mode & 0022U) || trusted_sticky), Error::unsafe);
        current = std::move(next);
    }
    return current;
}
struct DirectoryPin {
    Fd fd;
    struct stat stamp{};
};
struct OpenedFile {
    Fd fd;
    std::vector<DirectoryPin> parents;
};
struct Root {
    std::filesystem::path path;
    std::uint32_t authority;
    Fd fd;
    struct stat stamp{};
    std::optional<std::uint64_t> mount;
    Root(std::filesystem::path root, std::uint32_t uid, bool pin_mount = false)
        : path(std::move(root)), authority(uid), fd(directory(path, authority)) {
        need(!::fstat(fd.get(), &stamp) && stamp.st_uid == authority && !(stamp.st_mode & 0022U), Error::unsafe);
        if (pin_mount) { mount = mount_identity(fd.get()); need(mount.has_value(), Error::unsafe); }
    }
    void check_mount(int file, Error error) const {
        if (mount) { need(mount_identity(file) == mount, error); }
    }
    void check() const {
        auto reopened = directory(path, authority); struct stat now{}, pinned{};
        need(!::fstat(reopened.get(), &now) && !::fstat(fd.get(), &pinned), Error::io);
        need(same_identity(stamp, now) && same_identity(stamp, pinned), Error::changed);
        check_mount(reopened.get(), Error::changed);
        check_mount(fd.get(), Error::changed);
    }
    OpenedFile open(std::string_view relative) const {
        need(update::deployment_relative_path(relative), Error::invalid_policy);
        OpenedFile opened;
        int parent = fd.get();
        while (relative.find('/') != relative.npos) {
            const auto slash = relative.find('/'); const std::string part(relative.substr(0, slash));
            Fd next(::openat(parent, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            struct stat stamp_now{};
            need(next.get() >= 0 && !::fstat(next.get(), &stamp_now) && stamp_now.st_uid == authority && !(stamp_now.st_mode & 0022U), Error::unsafe);
            check_mount(next.get(), Error::unsafe);
            opened.parents.push_back({std::move(next), stamp_now});
            parent = opened.parents.back().fd.get(); relative.remove_prefix(slash + 1);
        }
        opened.fd = Fd(::openat(parent, std::string(relative).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (opened.fd.get() >= 0) { check_mount(opened.fd.get(), Error::unsafe); }
        return opened;
    }
};

bool complete_squashfs_mount(const Root& root, std::uint64_t mount, Guard& guard, const Window& window) {
    const auto path = root.path.string();
    if (path.find_first_of(" \t\r\n\\") != path.npos) { return false; }
    Fd info(::open("/proc/self/mountinfo", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    struct statfs fs{};
    need(info.get() >= 0 && !::fstatfs(info.get(), &fs) && fs.f_type == PROC_SUPER_MAGIC, Error::unsafe);
    std::string contents;
    std::array<char, 4096> bytes{};
    for (;;) {
        guard.live(window);
        const auto amount = ::read(info.get(), bytes.data(), bytes.size());
        if (amount < 0 && errno == EINTR) { continue; }
        if (amount == 0) { break; }
        need(amount > 0, Error::io);
        const auto size = static_cast<std::size_t>(amount);
        need(size <= 128U * 1024U - contents.size(), Error::limit);
        contents.append(bytes.data(), size);
    }
    const auto device = std::to_string(::major(root.stamp.st_dev)) + ':' + std::to_string(::minor(root.stamp.st_dev));
    const auto prefix = std::to_string(mount) + ' ';
    std::string_view rows(contents);
    while (!rows.empty()) {
        const auto newline = rows.find('\n');
        auto row = rows.substr(0, newline);
        if (row.starts_with(prefix)) {
            row.remove_prefix(prefix.size());
            const auto parent_end = row.find(' ');
            if (parent_end == row.npos) { return false; }
            row.remove_prefix(parent_end + 1);
            const auto fields = device + " / " + path + ' ';
            const auto separator = row.find(" - ");
            return row.starts_with(fields) && separator != row.npos && row.substr(separator + 3).starts_with("squashfs ");
        }
        rows.remove_prefix(newline == rows.npos ? rows.size() : newline + 1);
    }
    return false;
}

struct Input {
    std::string path;
    Fd fd;
    std::vector<DirectoryPin> parents;
    struct stat stamp{};
    Input(const Root& root, std::string relative, std::uint64_t maximum, bool publication = false) : path(std::move(relative)) {
        auto opened = root.open(path); fd = std::move(opened.fd); parents = std::move(opened.parents);
        need(fd.get() >= 0 && !::fstat(fd.get(), &stamp), Error::unsafe);
        need(S_ISREG(stamp.st_mode) && stamp.st_uid == root.authority && (stamp.st_nlink == 1 || (publication && stamp.st_nlink == 0)) && !(stamp.st_mode & 07022U), Error::unsafe);
        need(stamp.st_size > 0 && static_cast<std::uint64_t>(stamp.st_size) <= maximum, Error::limit);
    }
    void check(const Root& root) const {
        auto reopened = root.open(path); struct stat now{}, pinned{};
        need(reopened.fd.get() >= 0 && !::fstat(reopened.fd.get(), &now) && !::fstat(fd.get(), &pinned), Error::changed);
        need(same_file(stamp, now) && same_file(stamp, pinned), Error::changed);
        need(parents.size() == reopened.parents.size(), Error::changed);
        for (std::size_t i = 0; i < parents.size(); ++i) {
            struct stat pinned_parent{};
            need(!::fstat(parents[i].fd.get(), &pinned_parent), Error::io);
            need(same_identity(parents[i].stamp, reopened.parents[i].stamp) &&
                same_identity(parents[i].stamp, pinned_parent), Error::changed);
        }
    }
};
std::size_t read_chunk(const Input& input, char* bytes, std::size_t length, off_t offset, Guard& guard, const Window& window) {
    for (;;) {
        guard.live(window);
        const auto size = ::pread(input.fd.get(), bytes, length, offset);
        if (size < 0 && errno == EINTR) { continue; }
        need(size > 0, Error::io); return static_cast<std::size_t>(size);
    }
}
std::string read_document(const Input& input, const Root& root, Guard& guard, const Window& window) {
    std::string bytes(static_cast<std::size_t>(input.stamp.st_size), '\0'); std::size_t offset{};
    while (offset < bytes.size()) { offset += read_chunk(input, bytes.data() + offset, bytes.size() - offset, static_cast<off_t>(offset), guard, window); }
    input.check(root); guard.live(window); return bytes;
}
update::Digest hash_file(const Input& input, const Root& root, Guard& guard, const Window& window) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(::EVP_MD_CTX_new(), &::EVP_MD_CTX_free);
    need(hash && ::EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) == 1, Error::io);
    std::array<char, 65536> buffer{}; off_t offset{};
    while (offset < input.stamp.st_size) {
        const auto length = static_cast<std::size_t>(std::min<off_t>(static_cast<off_t>(buffer.size()), input.stamp.st_size - offset));
        const auto size = read_chunk(input, buffer.data(), length, offset, guard, window);
        need(::EVP_DigestUpdate(hash.get(), buffer.data(), size) == 1, Error::io); offset += static_cast<off_t>(size);
    }
    update::Digest result{}; unsigned size{};
    need(::EVP_DigestFinal_ex(hash.get(), result.data(), &size) == 1 && size == result.size(), Error::io);
    input.check(root); guard.live(window); return result;
}
void signed_live(const std::shared_ptr<const SignatureVerifiedRelease>& release, const Window& window) {
    need(release && release->check(window) == ReleaseVerifyError::none, Error::signature_unavailable);
}
}
struct ProtectedPlatformDeployment::Impl {
    Root root;
    Input record;
    std::shared_ptr<const update::PlatformDeploymentDocument> document;
    mutable Guard guard;
    mutable Error fenced{Error::none};
    Impl(const ProtectedFileLocation& location, const Window& window) : root(location.root, location.authority_uid),
        record(root, location.path, update::deployment_document_max_bytes), guard(window, 500) {}
};
ProtectedPlatformDeployment::ProtectedPlatformDeployment(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
ProtectedPlatformDeployment::~ProtectedPlatformDeployment() = default;
const update::PlatformDeploymentDocument& ProtectedPlatformDeployment::document() const noexcept { return *impl_->document; }
Error ProtectedPlatformDeployment::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try { p.guard.live(window); p.root.check(); p.record.check(p.root); p.guard.live(window); return Error::none; }
    catch (const Fault& f) { p.fenced = f.error; } catch (...) { p.fenced = Error::io; } return p.fenced;
}
ProtectedPlatformResult load_platform_deployment(const ProtectedFileLocation& location, const Window& window) noexcept {
    try {
        need(window.live(), Error::window_closed);
        auto p = std::make_unique<ProtectedPlatformDeployment::Impl>(location, window);
        const auto document = update::parse_platform_deployment(read_document(p->record, p->root, p->guard, window));
        need(document.document != nullptr, Error::invalid_document); p->document = document.document;
        p->root.check(); p->record.check(p->root); p->guard.finish(window);
        auto view = std::shared_ptr<const ProtectedPlatformDeployment>(new ProtectedPlatformDeployment(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
struct VerifiedReleaseFiles::Impl {
    Root record_root;
    Input record;
    std::optional<Root> component_root;
    update::InstallationRole role;
    std::shared_ptr<const update::InstalledReferenceDocument> reference;
    std::shared_ptr<const SignatureVerifiedRelease> release;
    std::vector<Input> files;
    mutable Guard guard;
    update::ClockPair sampled{};
    mutable Error fenced{Error::none};
    Impl(const ReleaseFilesPolicy& policy, const Window& window)
        : record_root(policy.record.root, policy.record.authority_uid, policy.installed_slot.has_value()),
        record(record_root, policy.record.path, update::deployment_document_max_bytes), role(policy.expected_role), guard(window, policy.maximum_wall_ms) {
        if (policy.installed_slot) {
            component_root.emplace(policy.installed_slot->component_root, policy.record.authority_uid, true);
            need(!same_node(record_root.stamp, component_root->stamp), Error::invalid_policy);
        }
    }
    const Root& components() const { return component_root ? *component_root : record_root; }
};
VerifiedReleaseFiles::VerifiedReleaseFiles(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
VerifiedReleaseFiles::~VerifiedReleaseFiles() = default;
const update::InstalledReferenceDocument& VerifiedReleaseFiles::reference() const noexcept { return *impl_->reference; }
update::InstallationRole VerifiedReleaseFiles::role() const noexcept { return impl_->role; }
const std::shared_ptr<const SignatureVerifiedRelease>& VerifiedReleaseFiles::release() const noexcept { return impl_->release; }
update::ClockPair VerifiedReleaseFiles::sampled() const noexcept { return impl_->sampled; }
std::int64_t VerifiedReleaseFiles::valid_until_ms() const noexcept { return impl_->guard.expiry; }
Error VerifiedReleaseFiles::match_executable(std::string_view component, const ExecutableFileIdentity& observed, const Window& window) const noexcept {
    if (const auto error = check(window); error != Error::none) { return error; }
    const auto& files = impl_->reference->reference().files;
    const auto found = std::find_if(files.begin(), files.end(), [&](const auto& file) { return file.component == component; });
    if (found == files.end()) { return Error::component_set; }
    const auto& stamp = impl_->files[static_cast<std::size_t>(found - files.begin())].stamp;
    const auto actual = file_identity(stamp);
    if (observed != actual) { return Error::process_identity_mismatch; }
    return check(window);
}
Error VerifiedReleaseFiles::check_config_branch_reader(const Window& window,bool require_registry_v3,bool require_abandonment) const noexcept {
    if (const auto error = check(window); error != Error::none) { return error; }
    try {
        const auto& files = impl_->reference->reference().files;
        const auto found = std::find_if(files.begin(), files.end(), [](const auto& file) { return file.component == "manager"; });
        if (found == files.end()) { return Error::component_set; }
        const auto& input = impl_->files[static_cast<std::size_t>(found - files.begin())];
        if (!(input.stamp.st_mode & S_IXUSR)) { return Error::reader_unsupported; }
        const auto valid = has_config_branch_reader_note(static_cast<std::uint64_t>(input.stamp.st_size),
            [&](std::uint64_t at, std::span<unsigned char> bytes) {
                std::size_t offset{};
                while (offset < bytes.size()) {
                    offset += read_chunk(input, reinterpret_cast<char*>(bytes.data() + offset), bytes.size() - offset,
                        static_cast<off_t>(at + offset), impl_->guard, window);
                }
                return true;
            }, impl_->component_root.has_value(), require_registry_v3, require_abandonment,
            impl_->release->retained_horus_evidence());
        if (const auto error = check(window); error != Error::none) { return error; }
        return valid ? Error::none : Error::reader_unsupported;
    } catch (const Fault& failure) { return failure.error; }
    catch (const std::bad_alloc&) { return Error::capacity; }
    catch (...) { return Error::io; }
}
ConfigBranchSlotReaderResult VerifiedReleaseFiles::config_branch_slot_reader(const Window& window) const noexcept {
    if (const auto error = check_config_branch_reader(window); error != Error::none) { return {error, {}}; }
    try {
        const auto& files = impl_->reference->reference().files;
        const auto manager = std::find_if(files.begin(), files.end(), [](const auto& item) { return item.component == "manager"; });
        const auto& root = impl_->components();
        const bool horus = impl_->release->horus_payloads().has_value();
        struct statfs fs{};
        struct statvfs mode{};
        const auto root_mount = mount_identity(root.fd.get());
        need(manager != files.end() && manager->path == (horus ? "usr/bin/sbk-edge-manager-config-lab" : "bin/sbk-edge-manager-config-lab") &&
            root_mount && !::fstatfs(root.fd.get(), &fs) && !::fstatvfs(root.fd.get(), &mode) && (mode.f_flag & ST_RDONLY), Error::installation_pair);
        // Require the complete filesystem on the same mount as the signed reader.
        need(horus ? fs.f_type == SQUASHFS_MAGIC && complete_squashfs_mount(root, *root_mount, impl_->guard, window) :
            fs.f_type == EXT4_SUPER_MAGIC && root.stamp.st_ino == 2, Error::installation_pair);
        const auto& executable = impl_->files[static_cast<std::size_t>(manager - files.begin())];
        need(executable.stamp.st_dev == root.stamp.st_dev && root_mount == mount_identity(executable.fd.get()), Error::installation_pair);
        if (const auto error = check(window); error != Error::none) { return {error, {}}; }
        return {Error::none, ConfigBranchSlotDevice{::major(root.stamp.st_dev), ::minor(root.stamp.st_dev)}};
    } catch (const Fault& failure) {
        return {failure.error, {}};
    } catch (...) {
        return {Error::io, {}};
    }
}
Error VerifiedReleaseFiles::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try {
        recheck(p, window); return Error::none;
    } catch (const Fault& f) { p.fenced = f.error; } catch (...) { p.fenced = Error::io; } return p.fenced;
}
void VerifiedReleaseFiles::recheck(Impl& p, const Window& window) {
    p.guard.live(window); signed_live(p.release, window); p.record_root.check(); p.record.check(p.record_root);
    const auto& components = p.components();
    if (p.component_root) { components.check(); }
    for (const auto& file : p.files) { p.guard.live(window); file.check(components); }
    components.check();
    if (p.component_root) { p.record_root.check(); p.record.check(p.record_root); }
    signed_live(p.release, window); p.guard.live(window);
}
std::unique_ptr<VerifiedReleaseFiles::Impl> VerifiedReleaseFiles::capture(const ReleaseFilesPolicy& policy,
    std::shared_ptr<const SignatureVerifiedRelease> release, const Window& window) {
        need(policy.maximum_component_bytes > 0 && policy.maximum_component_bytes <= 1024ULL * 1024U * 1024U &&
            policy.maximum_total_bytes >= policy.maximum_component_bytes && policy.maximum_total_bytes <= 4ULL * 1024U * 1024U * 1024U &&
            policy.maximum_wall_ms > 0 && policy.maximum_wall_ms <= 30000 &&
            (policy.expected_role == update::InstallationRole::current || policy.expected_role == update::InstallationRole::fallback), Error::invalid_policy);
        need(window.live(), Error::window_closed); signed_live(release, window);
        auto p = std::make_unique<VerifiedReleaseFiles::Impl>(policy, window); p->release = std::move(release);
        auto parsed = update::parse_installed_reference(read_document(p->record, p->record_root, p->guard, window));
        need(parsed.document != nullptr, Error::invalid_document); p->reference = std::move(parsed.document);
        const auto& record = p->reference->reference(); const auto& document = p->release->document();
        const auto& artifact = p->release->bundle_identity();
        need(record.installed_slot.has_value() == policy.installed_slot.has_value(), Error::invalid_policy);
        if (policy.installed_slot) {
            const auto& binding = *policy.installed_slot;
            need(record.slot == binding.slot && record.manifest == binding.manifest &&
                record.installed_slot->lineage == binding.lineage, Error::installation_pair);
            need(!binding.record_sha256 || *binding.record_sha256 == p->reference->sha256(), Error::changed);
            need(record.installed_slot->archive_job == artifact.job && record.installed_slot->bundle_bytes == artifact.bytes, Error::bundle_mismatch);
        } else { need(record.role == policy.expected_role, Error::manifest_mismatch); }
        need(record.manifest == document.sha256() && record.release_id == document.manifest().release_id, Error::manifest_mismatch);
        need(record.bundle == artifact.sha256, Error::bundle_mismatch);
        need(record.files.size() == document.manifest().components.size(), Error::component_set);
        std::uint64_t total{};
        for (const auto& mapping : record.files) {
            need(policy.installed_slot || mapping.path != policy.record.path, Error::component_set);
            const auto component = std::find_if(document.manifest().components.begin(), document.manifest().components.end(), [&](const auto& c) { return c.id == mapping.component; });
            need(component != document.manifest().components.end(), Error::component_set);
            Input input(p->components(), mapping.path, policy.maximum_component_bytes);
            const auto bytes = static_cast<std::uint64_t>(input.stamp.st_size);
            need(bytes <= policy.maximum_total_bytes - total, Error::limit); total += bytes;
            need(hash_file(input, p->components(), p->guard, window) == component->sha256, Error::component_hash);
            p->files.push_back(std::move(input)); signed_live(p->release, window);
        }
        recheck(*p, window); return p;
}
ReleaseFilesResult verify_release_files(const ReleaseFilesPolicy& policy, std::shared_ptr<const SignatureVerifiedRelease> release, const Window& window) noexcept {
    try {
        auto p = VerifiedReleaseFiles::capture(policy, std::move(release), window);
        p->guard.finish(window); p->sampled = p->guard.previous;
        auto view = std::shared_ptr<const VerifiedReleaseFiles>(new VerifiedReleaseFiles(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
std::int64_t VerifiedInstalledPair::valid_until_ms() const noexcept {
    return std::min(current().valid_until_ms(), fallback().valid_until_ms());
}
Error VerifiedInstalledPair::check(const Window& window) const noexcept {
    if (fenced_ != Error::none) { return fenced_; }
    for (const auto* file : {&current(), &fallback(), &current()}) {
        if (const auto error = file->check(window); error != Error::none) { fenced_ = error; return error; }
    }
    return Error::none;
}
InstalledPairResult verify_installed_pair(const ReleaseFilesPolicy& current,
    std::shared_ptr<const SignatureVerifiedRelease> current_release, const ReleaseFilesPolicy& fallback,
    std::shared_ptr<const SignatureVerifiedRelease> fallback_release, const Window& window) noexcept {
    try {
        need(current.expected_role == update::InstallationRole::current && fallback.expected_role == update::InstallationRole::fallback, Error::installation_pair);
        auto a = VerifiedReleaseFiles::capture(current, std::move(current_release), window);
        auto b = VerifiedReleaseFiles::capture(fallback, std::move(fallback_release), window);
        need(a->reference->reference().slot != b->reference->reference().slot &&
            !same_node(a->components().stamp, b->components().stamp), Error::installation_pair);
        VerifiedReleaseFiles::recheck(*a, window); VerifiedReleaseFiles::recheck(*b, window);
        a->guard.finish(window); b->guard.finish(window);
        a->sampled = a->guard.previous; b->sampled = b->guard.previous;
        std::array<std::shared_ptr<const VerifiedReleaseFiles>, 2> files{
            std::shared_ptr<const VerifiedReleaseFiles>(new VerifiedReleaseFiles(std::move(a))),
            std::shared_ptr<const VerifiedReleaseFiles>(new VerifiedReleaseFiles(std::move(b)))};
        auto view = std::shared_ptr<const VerifiedInstalledPair>(new VerifiedInstalledPair(std::move(files)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
InstalledStorageAssessment assess_installed_storage(const ProtectedPlatformDeployment& policy,
    const VerifiedInstalledPair& pair, const SignatureVerifiedRelease& candidate,
    std::span<const update::OwnerStorageRequirement> observed, std::span<const update::StartupConfigRequirement> startup,
    const Window& window) noexcept {
    try {
        const auto check = [&] {
            if (const auto error = policy.check(window); error != Error::none) { throw Fault{error}; }
            if (const auto error = pair.check(window); error != Error::none) { throw Fault{error}; }
            need(candidate.check(window) == ReleaseVerifyError::none, Error::signature_unavailable);
        };
        check();
        auto report = update::assess_storage_readers(candidate.document(), pair.current().release()->document(), pair.fallback().release()->document(),
            policy.document().settings().data_owners, observed, startup);
        check(); return {Error::none, std::move(report)};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
struct ProtectedStartupFiles::Impl {
    Root root;
    std::vector<StartupFileBinding> bindings;
    std::vector<Input> inputs;
    mutable Guard guard;
    mutable Error fenced{Error::none};
    Impl(const std::filesystem::path& path, std::uint32_t uid, const Window& window) : root(path, uid), guard(window, 500) {}
};
ProtectedStartupFiles::ProtectedStartupFiles(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
ProtectedStartupFiles::~ProtectedStartupFiles() = default;
std::span<const StartupFileBinding> ProtectedStartupFiles::bindings() const noexcept { return impl_->bindings; }
std::int64_t ProtectedStartupFiles::valid_until_ms() const noexcept { return impl_->guard.expiry; }
Error ProtectedStartupFiles::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try {
        p.guard.live(window); p.root.check();
        for (const auto& input : p.inputs) { p.guard.live(window); input.check(p.root); }
        p.root.check(); p.guard.live(window); return Error::none;
    } catch (const Fault& f) { p.fenced = f.error; } catch (...) { p.fenced = Error::io; } return p.fenced;
}
StartupFilesResult capture_startup_files(const std::filesystem::path& root, std::uint32_t authority,
    std::span<const StartupFileBinding> bindings, const Window& window) noexcept {
    try {
        need(!bindings.empty() && bindings.size() <= 8, Error::invalid_policy);
        need(window.live(), Error::window_closed);
        auto p = std::make_unique<ProtectedStartupFiles::Impl>(root, authority, window);
        std::set<std::string_view> components, paths;
        for (const auto& binding : bindings) {
            const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
            need(!binding.component.empty() && binding.component.size() <= 64 && alpha(binding.component.front()) &&
                std::all_of(binding.component.begin(), binding.component.end(), [&](char c) { return alpha(c) || c == '.' || c == '_' || c == '-'; }) &&
                components.insert(binding.component).second && paths.insert(binding.path).second &&
                std::any_of(binding.expected.begin(), binding.expected.end(), [](auto byte) { return byte != 0; }), Error::invalid_policy);
            Input input(p->root, binding.path, 16U * 1024U);
            need(hash_file(input, p->root, p->guard, window) == binding.expected, Error::startup_mismatch);
            p->bindings.push_back(binding); p->inputs.push_back(std::move(input));
        }
        p->root.check();
        for (const auto& input : p->inputs) { input.check(p->root); p->guard.live(window); }
        p->guard.finish(window);
        auto view = std::shared_ptr<const ProtectedStartupFiles>(new ProtectedStartupFiles(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
struct ProtectedPublication::Impl {
    Root root;
    std::string bytes;
    mutable Guard guard;
    mutable Error fenced{Error::none};
    Impl(const ProtectedFileLocation& location, const Window& window) : root(location.root, location.authority_uid), guard(window, 500) {}
};
ProtectedPublication::ProtectedPublication(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
ProtectedPublication::~ProtectedPublication() = default;
std::string_view ProtectedPublication::bytes() const noexcept { return impl_->bytes; }
std::int64_t ProtectedPublication::valid_until_ms() const noexcept { return impl_->guard.expiry; }
Error ProtectedPublication::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try { p.guard.live(window); p.root.check(); p.guard.live(window); return Error::none; }
    catch (const Fault& f) { p.fenced = f.error; } catch (...) { p.fenced = Error::io; } return p.fenced;
}
PublicationResult read_protected_publication(const ProtectedFileLocation& location, const Window& window) noexcept {
    try {
        need(window.live(), Error::window_closed);
        auto p = std::make_unique<ProtectedPublication::Impl>(location, window);
        Input input(p->root, location.path, 16U * 1024U, true);
        p->bytes.resize(static_cast<std::size_t>(input.stamp.st_size)); std::size_t offset{};
        while (offset < p->bytes.size()) { offset += read_chunk(input, p->bytes.data() + offset, p->bytes.size() - offset, static_cast<off_t>(offset), p->guard, window); }
        struct stat after{}; need(!::fstat(input.fd.get(), &after), Error::io);
        need(same_identity(input.stamp, after) && input.stamp.st_size == after.st_size && after.st_nlink <= 1 &&
            input.stamp.st_mtim.tv_sec == after.st_mtim.tv_sec && input.stamp.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
            (after.st_nlink == 0 || same_file(input.stamp, after)), Error::changed);
        p->root.check(); p->guard.finish(window);
        auto view = std::shared_ptr<const ProtectedPublication>(new ProtectedPublication(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
struct PinnedConfiguration::Impl {
    Root root;
    Input input;
    std::string bytes;
    struct stat mount{};
    mutable Error fenced{Error::none};
    explicit Impl(const ProtectedFileLocation& location) : root(location.root, location.authority_uid), input(root, location.path, 16U * 1024U) {
        need(!::stat("/proc/self/ns/mnt", &mount) && mount.st_ino != 0, Error::io);
    }
};
PinnedConfiguration::PinnedConfiguration(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
PinnedConfiguration::~PinnedConfiguration() = default;
std::string_view PinnedConfiguration::bytes() const noexcept { return impl_->bytes; }
FileNodeId PinnedConfiguration::node() const noexcept {
    return {static_cast<std::uint64_t>(impl_->input.stamp.st_dev), static_cast<std::uint64_t>(impl_->input.stamp.st_ino)};
}
Error PinnedConfiguration::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try {
        Guard guard(window, 500); struct stat now{};
        need(!::stat("/proc/self/ns/mnt", &now), Error::io);
        need(p.mount.st_dev == now.st_dev && p.mount.st_ino == now.st_ino, Error::changed);
        p.root.check(); p.input.check(p.root); guard.live(window); return Error::none;
    } catch (const Fault& f) {
        if (f.error == Error::window_closed) { return f.error; }
        p.fenced = f.error;
    } catch (...) { p.fenced = Error::io; } return p.fenced;
}
PinnedConfigurationResult read_pinned_configuration(const ProtectedFileLocation& location, const Window& window) noexcept {
    try {
        Guard guard(window, 500); auto p = std::make_unique<PinnedConfiguration::Impl>(location);
        p->bytes = read_document(p->input, p->root, guard, window); p->root.check(); p->input.check(p->root); guard.live(window);
        auto view = std::shared_ptr<const PinnedConfiguration>(new PinnedConfiguration(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
}  // namespace sbk::edge::platform::linux
