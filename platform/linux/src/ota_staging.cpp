#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sbk_edge/platform/linux/ota_staging.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <set>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
std::ptrdiff_t StagingIo::read_at(int fd, char* out, std::size_t n, std::uint64_t offset) {
    return ::pread(fd, out, n, static_cast<off_t>(offset));
}
int StagingIo::publish(int root, const char* from, const char* to) {
    return static_cast<int>(::syscall(SYS_renameat2, root, from, root, to, RENAME_NOREPLACE));
}
namespace {
using Error = StagingError;
using Window = update::UpdateWindow;
constexpr std::uint64_t metadata_reserve = 65536;
constexpr std::size_t index_limit = 1024, block_size = 65536;
constexpr unsigned interrupt_limit = 32;
class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) { (void)::close(fd_); } }
    Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete;
    Fd(Fd&& f) noexcept : fd_(std::exchange(f.fd_, -1)) {}
    Fd& operator=(Fd&& f) noexcept {
        if (this != &f) { if (fd_ >= 0) { (void)::close(fd_); } fd_ = std::exchange(f.fd_, -1); }
        return *this;
    }
    int get() const noexcept { return fd_; }
    int release() noexcept { return std::exchange(fd_, -1); }
private: int fd_;
};
Error system_error() {
    if (errno == ENOSPC || errno == EDQUOT) { return Error::no_space; }
    if (errno == ENOENT) { return Error::missing; }
    if (errno == ELOOP || errno == ENOTDIR || errno == EACCES || errno == EPERM) { return Error::unsafe; }
    return Error::io;
}
bool private_dir(int fd) {
    struct stat st{};
    return !::fstat(fd, &st) && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 07777U) == 0700;
}
bool regular(int fd, mode_t mode) {
    struct stat st{};
    return !::fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1 &&
        (st.st_mode & 07777U) == mode;
}
bool empty_lock(int fd) { struct stat st{}; return regular(fd, 0600) && !::fstat(fd, &st) && st.st_size == 0; }
bool same(int a, int b) {
    struct stat x{}, y{}; return !::fstat(a, &x) && !::fstat(b, &y) && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
bool stamp_equal(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size && a.st_mode == b.st_mode &&
        a.st_uid == b.st_uid && a.st_nlink == b.st_nlink &&
        a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
Fd absolute_dir(const std::filesystem::path& path) {
    Fd fd(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    for (const auto& part : path.relative_path()) {
        Fd next(::openat(fd.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct stat st{};
        if (next.get() < 0 || ::fstat(next.get(), &st)) { return Fd{}; }
        if (st.st_uid != 0 && st.st_uid != ::geteuid()) { errno = EACCES; return Fd{}; }
        const bool sticky = (st.st_mode & S_ISVTX) && (st.st_uid == 0 || st.st_uid == ::geteuid());
        if ((st.st_mode & 0022U) && !sticky) { errno = EACCES; return Fd{}; }
        fd = std::move(next);
    }
    return fd;
}
std::pair<std::set<std::string>, Error> entries(int fd, std::size_t maximum) {
    Fd scan(::openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (scan.get() < 0) { return {{}, Error::io}; }
    struct DirectoryCloser { void operator()(DIR* p) const { (void)::closedir(p); } };
    std::unique_ptr<DIR, DirectoryCloser> directory(::fdopendir(scan.get()));
    if (!directory) { return {{}, Error::io}; }
    (void)scan.release(); // fdopendir owns the FD only on success.
    std::set<std::string> result;
    errno = 0;
    while (auto* entry = ::readdir(directory.get())) {
        std::string name(entry->d_name);
        if (name != "." && name != "..") {
            if (result.size() == maximum) { return {{}, Error::unsafe}; }
            result.insert(std::move(name));
        }
    }
    return {std::move(result), errno ? Error::io : Error::none};
}
template<class T> bool nonzero(const T& value) { return std::any_of(value.begin(), value.end(), [](auto x) { return x != 0; }); }
template<class T> std::string hex(const T& value) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out; out.reserve(value.size() * 2);
    for (auto x : value) { out += digits[x >> 4U]; out += digits[x & 15U]; } return out;
}
std::string index_bytes(const ArtifactIdentity& id) {
    return nlohmann::json{{"format", "sbk.edge.staged-artifact.v1"}, {"job", hex(id.job)},
        {"sha256", hex(id.sha256)}, {"bytes", id.bytes}}.dump() + '\n';
}
}
struct StagingState {
    std::filesystem::path path;
    Fd root, lock;
    StagingLimits limits;
    std::shared_ptr<StagingIo> io;
    std::weak_ptr<const StagedArtifact> pin;
    Error check() const {
        auto actual = absolute_dir(path);
        Fd current(::openat(root.get(), "owner.lock", O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (actual.get() < 0 || !same(actual.get(), root.get()) || !private_dir(root.get()) ||
                current.get() < 0 || !empty_lock(current.get()) || !same(current.get(), lock.get())) { return Error::unsafe; }
        auto [names, error] = entries(root.get(), 2);
        if (error != Error::none || !names.contains("owner.lock")) { return Error::unsafe; }
        for (const auto& name : names) {
            if (name != "owner.lock" && name != "ready" && name != "incoming" && name != "discarded") { return Error::unsafe; }
        }
        return Error::none;
    }
    bool valid(const ArtifactIdentity& id) const {
        return nonzero(id.job) && nonzero(id.sha256) && id.bytes > 0 && id.bytes <= limits.maximum_artifact_bytes;
    }
    Error sync(int fd, const Window& window) const {
        for (unsigned n = 0; n < interrupt_limit; ++n) {
            if (!window.live()) { return Error::window_closed; }
            if (!io->sync(fd)) { return window.live() ? Error::none : Error::window_closed; }
            if (errno != EINTR) { return system_error(); }
        }
        return Error::io;
    }
    Error write(int fd, const char* bytes, std::size_t size, const Window& window) const {
        std::size_t offset = 0; unsigned interrupted = 0;
        while (offset < size) {
            if (!window.live()) { return Error::window_closed; }
            const auto count = io->write(fd, bytes + offset, size - offset);
            if (count < 0 && errno == EINTR && ++interrupted < interrupt_limit) { continue; }
            if (count <= 0 || static_cast<std::size_t>(count) > size - offset) { return count < 0 ? system_error() : Error::io; }
            interrupted = 0; offset += static_cast<std::size_t>(count);
        }
        return window.live() ? Error::none : Error::window_closed;
    }
    std::pair<update::Digest, Error> hash(int input, int output, const ArtifactIdentity& id, const Window& window) const {
        std::unique_ptr<EVP_MD_CTX, decltype(&::EVP_MD_CTX_free)> digest(::EVP_MD_CTX_new(), &::EVP_MD_CTX_free);
        if (!digest || ::EVP_DigestInit_ex(digest.get(), ::EVP_sha256(), nullptr) != 1) { return {{}, Error::io}; }
        std::array<char, block_size> buffer{}; std::uint64_t offset = 0; unsigned interrupted = 0;
        while (offset < id.bytes) {
            if (!window.live()) { return {{}, Error::window_closed}; }
            const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), id.bytes - offset));
            const auto count = io->read_at(input, buffer.data(), size, offset);
            if (count < 0 && errno == EINTR && ++interrupted < interrupt_limit) { continue; }
            if (count <= 0 || static_cast<std::size_t>(count) > size) { return {{}, count < 0 ? system_error() : Error::io}; }
            interrupted = 0;
            const auto actual = static_cast<std::size_t>(count);
            if (::EVP_DigestUpdate(digest.get(), buffer.data(), actual) != 1) { return {{}, Error::io}; }
            if (output >= 0) { if (auto e = write(output, buffer.data(), actual, window); e != Error::none) { return {{}, e}; } }
            offset += static_cast<std::uint64_t>(actual);
        }
        update::Digest result{}; unsigned length{};
        if (::EVP_DigestFinal_ex(digest.get(), result.data(), &length) != 1 || length != result.size()) { return {{}, Error::io}; }
        return {result, window.live() ? Error::none : Error::window_closed};
    }
    std::pair<Fd, Error> ready(const ArtifactIdentity& expected) const {
        Fd dir(::openat(root.get(), "ready", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (dir.get() < 0) { return {Fd{}, system_error()}; }
        if (!private_dir(dir.get())) { return {Fd{}, Error::unsafe}; }
        auto [names, error] = entries(dir.get(), 2);
        if (error != Error::none || names != std::set<std::string>{"artifact.raucb", "identity.json"}) { return {Fd{}, Error::unsafe}; }
        Fd index(::openat(dir.get(), "identity.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (index.get() < 0 || !regular(index.get(), 0600)) { return {Fd{}, Error::unsafe}; }
        struct stat st{};
        if (::fstat(index.get(), &st) || st.st_size <= 0 || st.st_size > static_cast<off_t>(index_limit)) { return {Fd{}, Error::unsafe}; }
        std::string text(static_cast<std::size_t>(st.st_size), '\0');
        std::size_t offset = 0;
        while (offset < text.size()) {
            const auto count = ::pread(index.get(), text.data() + offset, text.size() - offset, static_cast<off_t>(offset));
            if (count <= 0 || static_cast<std::size_t>(count) > text.size() - offset) { return {Fd{}, Error::io}; }
            offset += static_cast<std::size_t>(count);
        }
        // Identity is supplied by the job owner, not loaded from mutable JSON.
        // Exact canonical bytes also reject duplicate keys/type/field ambiguity.
        if (text != index_bytes(expected)) { return {Fd{}, Error::hash_mismatch}; }
        Fd artifact(::openat(dir.get(), "artifact.raucb", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (artifact.get() < 0 || !regular(artifact.get(), 0400) || ::fstat(artifact.get(), &st) ||
                st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) != expected.bytes) { return {Fd{}, Error::unsafe}; }
        return {std::move(artifact), Error::none};
    }
    Error clean(const char* name, const Window& window) const {
        Fd dir(::openat(root.get(), name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (dir.get() < 0 || !private_dir(dir.get())) { return Error::unsafe; }
        auto [names, error] = entries(dir.get(), 2);
        if (error != Error::none) { return error; }
        for (const auto& leaf : names) {
            if (leaf != "artifact.raucb" && leaf != "identity.json") { return Error::unsafe; }
            Fd fd(::openat(dir.get(), leaf.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
            if (fd.get() < 0 || !(regular(fd.get(), 0600) || (leaf == "artifact.raucb" && regular(fd.get(), 0400)))) { return Error::unsafe; }
        }
        for (const auto& leaf : names) {
            if (!window.live()) { return Error::window_closed; }
            if (::unlinkat(dir.get(), leaf.c_str(), 0)) { return system_error(); }
        }
        if (auto e = sync(dir.get(), window); e != Error::none) { return e; }
        if (!window.live()) { return Error::window_closed; }
        if (::unlinkat(root.get(), name, AT_REMOVEDIR)) { return system_error(); }
        return sync(root.get(), window);
    }
};
struct StagedArtifact::Impl {
    std::shared_ptr<StagingState> state;
    ArtifactIdentity identity;
    Fd fd;
    struct stat stamp{};
};
StagedArtifact::StagedArtifact(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
StagedArtifact::~StagedArtifact() = default;
const ArtifactIdentity& StagedArtifact::identity() const noexcept { return impl_->identity; }
int StagedArtifact::borrow_native_fd() const noexcept { return impl_->fd.get(); }
int StagedArtifact::borrow_owner_lock_fd() const noexcept { return impl_->state->lock.get(); }
Error StagedArtifact::check(const Window& window) const {
    if (!window.live()) { return Error::window_closed; }
    if (auto e = impl_->state->check(); e != Error::none) { return e; }
    auto [actual, error] = impl_->state->ready(impl_->identity);
    struct stat current{};
    if (error != Error::none) { return error; }
    if (!same(actual.get(), impl_->fd.get()) || ::fstat(impl_->fd.get(), &current) || !stamp_equal(current, impl_->stamp)) { return Error::unsafe; }
    return window.live() ? Error::none : Error::window_closed;
}
ArtifactStaging::ArtifactStaging(std::shared_ptr<StagingState> state) : state_(std::move(state)) {}
ArtifactStaging::~ArtifactStaging() = default;
bool valid_staging_limits(StagingLimits limits) noexcept {
    static_assert(staged_artifact_metadata_version == 1); // Canonical codec above is staged-artifact.v1.
    return limits.maximum_artifact_bytes > 0 && limits.maximum_artifact_bytes <= 512ULL * 1024 * 1024 &&
        limits.quota_bytes >= limits.maximum_artifact_bytes + metadata_reserve && limits.quota_bytes <= 1024ULL * 1024 * 1024 &&
        limits.reserve_free_bytes <= (1ULL << 50U);
}
StagingOpen open_artifact_staging(const std::filesystem::path& path, StagingLimits limits, std::shared_ptr<StagingIo> io) {
    if (!path.is_absolute() || path.string().size() > 1024 || path.string().find('\0') != std::string::npos || path.lexically_normal() != path || path.filename().empty() ||
            !valid_staging_limits(limits)) { return {{}, Error::invalid_input}; }
    auto root = absolute_dir(path);
    if (root.get() < 0 || !private_dir(root.get())) { return {{}, Error::unsafe}; }
    Fd lock(::openat(root.get(), "owner.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
    if (lock.get() < 0 || !empty_lock(lock.get())) { return {{}, Error::unsafe}; }
    if (::flock(lock.get(), LOCK_EX | LOCK_NB)) { return {{}, errno == EWOULDBLOCK ? Error::busy : Error::io}; }
    auto state = std::make_shared<StagingState>();
    state->path = path; state->root = std::move(root); state->lock = std::move(lock); state->limits = limits;
    state->io = io ? std::move(io) : std::make_shared<StagingIo>();
    if (auto e = state->check(); e != Error::none) { return {{}, e}; }
    if (::fsync(state->lock.get()) || ::fsync(state->root.get())) { return {{}, Error::io}; }
    return {std::unique_ptr<ArtifactStaging>(new ArtifactStaging(std::move(state))), Error::none};
}
StagingResult ArtifactStaging::acquire(const ArtifactIdentity& id, const Window& window) {
    if (!state_->valid(id)) { return {Error::invalid_input, {}}; }
    if (!window.live()) { return {Error::window_closed, {}}; }
    if (auto e = state_->check(); e != Error::none) { return {e, {}}; }
    if (auto pin = state_->pin.lock()) {
        if (pin->identity() != id) { return {Error::busy, {}}; }
        if (auto e = pin->check(window); e != Error::none) { return {e, {}}; }
        return {Error::none, std::move(pin)};
    }
    auto [fd, error] = state_->ready(id);
    if (error != Error::none) { return {error, {}}; }
    struct stat before{}, after{};
    if (::fstat(fd.get(), &before)) { return {Error::io, {}}; }
    auto [hash, hashed] = state_->hash(fd.get(), -1, id, window);
    if (hashed != Error::none) { return {hashed, {}}; }
    if (hash != id.sha256) { return {Error::hash_mismatch, {}}; }
    if (::fstat(fd.get(), &after) || !stamp_equal(before, after)) { return {Error::unsafe, {}}; }
    if (auto e = state_->sync(state_->root.get(), window); e != Error::none) { return {e, {}}; }
    auto impl = std::make_unique<StagedArtifact::Impl>();
    impl->state = state_; impl->identity = id; impl->fd = std::move(fd); impl->stamp = after;
    auto pin = std::shared_ptr<const StagedArtifact>(new StagedArtifact(std::move(impl)));
    if (auto e = pin->check(window); e != Error::none) { return {e, {}}; }
    state_->pin = pin; return {Error::none, std::move(pin)};
}
StagingResult ArtifactStaging::import_file(int source, const ArtifactIdentity& id, const Window& window) {
    if (!state_->valid(id)) { return {Error::invalid_input, {}}; }
    if (!window.live()) { return {Error::window_closed, {}}; }
    if (auto e = state_->check(); e != Error::none) { return {e, {}}; }
    auto [names, listed] = entries(state_->root.get(), 2);
    if (listed != Error::none) { return {listed, {}}; }
    if (names.contains("ready")) { return {Error::busy, {}}; }
    if (names.size() != 1) { return {Error::recovery_required, {}}; }
    struct stat before{}, after{};
    const auto flags = ::fcntl(source, F_GETFL);
    if (flags < 0 || (flags & O_PATH) || (flags & O_ACCMODE) != O_RDONLY || ::fstat(source, &before) || !S_ISREG(before.st_mode) ||
            before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) != id.bytes) { return {Error::invalid_input, {}}; }
    struct statvfs space{};
    if (::fstatvfs(state_->root.get(), &space) || !space.f_frsize ||
            space.f_bavail > std::numeric_limits<std::uint64_t>::max() / space.f_frsize) { return {Error::io, {}}; }
    if (space.f_bavail * space.f_frsize < id.bytes + metadata_reserve + state_->limits.reserve_free_bytes) { return {Error::no_space, {}}; }
    if (::mkdirat(state_->root.get(), "incoming", 0700)) { return {system_error(), {}}; }
    Fd dir(::openat(state_->root.get(), "incoming", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat created{};
    if (dir.get() < 0 || ::fstat(dir.get(), &created) || !S_ISDIR(created.st_mode) || created.st_uid != ::geteuid() ||
            (created.st_mode & 07077U) != 0) { return {Error::unsafe, {}}; }
    // A private file-oriented umask (0177) removes directory search permission.
    // Normalize only the checked owner FD; never change the process-global mask.
    if (::fchmod(dir.get(), 0700)) { return {system_error(), {}}; }
    if (!private_dir(dir.get())) { return {Error::unsafe, {}}; }
    Fd writer(::openat(dir.get(), "artifact.raucb", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (writer.get() < 0 || !regular(writer.get(), 0600)) { return {Error::unsafe, {}}; }
    auto [hash, copied] = state_->hash(source, writer.get(), id, window);
    if (copied != Error::none) { return {copied, {}}; }
    if (hash != id.sha256) { return {Error::hash_mismatch, {}}; }
    if (::fstat(source, &after) || !stamp_equal(before, after)) { return {Error::unsafe, {}}; }
    if (::fchmod(writer.get(), 0400)) { return {Error::io, {}}; }
    if (auto e = state_->sync(writer.get(), window); e != Error::none) { return {e, {}}; }
    struct stat sealed{};
    if (::fstat(writer.get(), &sealed)) { return {Error::io, {}}; }
    if (state_->io->close(writer.release())) { return {Error::io, {}}; }
    const auto index = index_bytes(id);
    Fd metadata(::openat(dir.get(), "identity.json", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (metadata.get() < 0 || !regular(metadata.get(), 0600)) { return {Error::unsafe, {}}; }
    if (auto e = state_->write(metadata.get(), index.data(), index.size(), window); e != Error::none) { return {e, {}}; }
    if (auto e = state_->sync(metadata.get(), window); e != Error::none) { return {e, {}}; }
    if (state_->io->close(metadata.release())) { return {Error::io, {}}; }
    if (auto e = state_->sync(dir.get(), window); e != Error::none) { return {e, {}}; }
    if (auto e = state_->check(); e != Error::none) { return {e, {}}; }
    if (!window.live()) { return {Error::window_closed, {}}; }
    // After entering rename, an error may be an injected lost ACK. Reconcile.
    try {
        if (state_->io->publish(state_->root.get(), "incoming", "ready")) { return {Error::commit_indeterminate, {}}; }
        if (state_->sync(state_->root.get(), window) != Error::none) { return {Error::commit_indeterminate, {}}; }
        auto [fd, ready_error] = state_->ready(id);
        struct stat current{};
        if (ready_error != Error::none || ::fstat(fd.get(), &current) || !stamp_equal(sealed, current)) { return {Error::commit_indeterminate, {}}; }
        auto impl = std::make_unique<StagedArtifact::Impl>();
        impl->state = state_; impl->identity = id; impl->fd = std::move(fd); impl->stamp = current;
        auto pin = std::shared_ptr<const StagedArtifact>(new StagedArtifact(std::move(impl)));
        if (pin->check(window) != Error::none) { return {Error::commit_indeterminate, {}}; }
        state_->pin = pin; return {Error::none, std::move(pin)};
    } catch (...) { return {Error::commit_indeterminate, {}}; }
}
Error ArtifactStaging::discard(const ArtifactIdentity& id, const Window& window) {
    if (!state_->valid(id)) { return Error::invalid_input; }
    if (!window.live()) { return Error::window_closed; }
    if (auto e = state_->check(); e != Error::none) { return e; }
    if (!state_->pin.expired()) { return Error::busy; }
    auto [fd, e] = state_->ready(id);
    if (e != Error::none) { return e; }
    if (!window.live()) { return Error::window_closed; }
    try {
        if (state_->io->publish(state_->root.get(), "ready", "discarded")) { return Error::commit_indeterminate; }
        if (state_->sync(state_->root.get(), window) != Error::none) { return Error::commit_indeterminate; }
        return state_->clean("discarded", window);
    } catch (...) { return Error::commit_indeterminate; }
}
Error ArtifactStaging::recover(const Window& window) {
    if (!window.live()) { return Error::window_closed; }
    if (auto e = state_->check(); e != Error::none) { return e; }
    auto [names, e] = entries(state_->root.get(), 2);
    if (e != Error::none) { return e; }
    if (names.contains("incoming")) { return state_->clean("incoming", window); }
    if (names.contains("discarded")) { return state_->clean("discarded", window); }
    return Error::none;
}
}
