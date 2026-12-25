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
std::optional<update::Digest> decode_digest(std::string_view text) {
    update::Digest digest{};
    if (text.size() != 2 * digest.size()) { return {}; }
    constexpr std::string_view alphabet = "0123456789abcdef";
    for (std::size_t i = 0; i < digest.size(); ++i) {
        const auto high = alphabet.find(text[2 * i]);
        const auto low = alphabet.find(text[2 * i + 1]);
        if (high == alphabet.npos || low == alphabet.npos) { return {}; }
        digest[i] = static_cast<std::uint8_t>(high * 16 + low);
    }
    return digest;
}
}
struct StagingState {
    std::filesystem::path path;
    Fd root, lock;
    StagingLimits limits;
    StagingAccess access{StagingAccess::owner};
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
    std::pair<std::string, Error> read_index(int dir) const {
        Fd index(::openat(dir, "identity.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (index.get() < 0 || !regular(index.get(), 0600)) { return {{}, Error::unsafe}; }
        struct stat st{};
        if (::fstat(index.get(), &st) || st.st_size <= 0 || st.st_size > static_cast<off_t>(index_limit)) { return {{}, Error::unsafe}; }
        std::string text(static_cast<std::size_t>(st.st_size), '\0');
        std::size_t offset = 0;
        while (offset < text.size()) {
            const auto count = ::pread(index.get(), text.data() + offset, text.size() - offset, static_cast<off_t>(offset));
            if (count < 0 && errno == EINTR) { continue; }
            if (count <= 0 || static_cast<std::size_t>(count) > text.size() - offset) { return {{}, Error::io}; }
            offset += static_cast<std::size_t>(count);
        }
        return {std::move(text), Error::none};
    }
    Error check_index(int dir, const ArtifactIdentity& expected) const {
        const auto [text, error] = read_index(dir);
        if (error != Error::none) { return error; }
        return text==index_bytes(expected)?Error::none:Error::hash_mismatch;
    }
    std::pair<Fd, Error> payload(int dir, const ArtifactIdentity& expected) const {
        Fd artifact(::openat(dir, "artifact.raucb", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        struct stat st{};
        if (artifact.get() < 0 || !regular(artifact.get(), 0400) || ::fstat(artifact.get(), &st) ||
                st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) != expected.bytes) { return {Fd{}, Error::unsafe}; }
        return {std::move(artifact), Error::none};
    }
    std::pair<Fd, Error> ready(const ArtifactIdentity& expected) const {
        Fd dir(::openat(root.get(), "ready", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (dir.get() < 0) { return {Fd{}, system_error()}; }
        if (!private_dir(dir.get())) { return {Fd{}, Error::unsafe}; }
        auto [names, error] = entries(dir.get(), 2);
        if (error != Error::none || names != std::set<std::string>{"artifact.raucb", "identity.json"}) { return {Fd{}, Error::unsafe}; }
        if (auto e=check_index(dir.get(),expected); e!=Error::none) { return {Fd{},e}; }
        return payload(dir.get(),expected);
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
std::optional<StagedArtifactNodes> StagedArtifact::nodes() const noexcept {
    struct stat root{}, lock{}, data{};
    if (::fstat(impl_->state->root.get(), &root) || ::fstat(impl_->state->lock.get(), &lock) ||
        ::fstat(impl_->fd.get(), &data)) { return {}; }
    const auto node = [](const struct stat& info) -> FileNodeId {
        return {static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino)};
    };
    return StagedArtifactNodes{node(root), node(lock), node(data)};
}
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
    return open_artifact_staging(path, limits, std::move(io), StagingAccess::owner);
}
StagingOpen open_artifact_staging(const std::filesystem::path& path, StagingLimits limits, std::shared_ptr<StagingIo> io,
                                 StagingAccess access) {
    if (!path.is_absolute() || path.string().size() > 1024 || path.string().find('\0') != std::string::npos || path.lexically_normal() != path || path.filename().empty() ||
            !valid_staging_limits(limits) || (access != StagingAccess::owner && access != StagingAccess::inspect &&
                access != StagingAccess::existing_owner && access != StagingAccess::retained_reader) ||
            (access == StagingAccess::retained_reader && limits.maximum_artifact_bytes > 256 * 1024)) {
        return {{}, Error::invalid_input};
    }
    auto root = absolute_dir(path);
    if (root.get() < 0 || !private_dir(root.get())) { return {{}, Error::unsafe}; }
    const auto flags = (access == StagingAccess::owner ? O_RDWR | O_CREAT : O_RDONLY) | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
    Fd lock(::openat(root.get(), "owner.lock", flags, 0600));
    if (lock.get() < 0 && access != StagingAccess::owner && errno == ENOENT) { return {{}, Error::missing}; }
    if (lock.get() < 0 || !empty_lock(lock.get())) { return {{}, Error::unsafe}; }
    const int operation = access == StagingAccess::retained_reader ? LOCK_SH : LOCK_EX;
    if (::flock(lock.get(), operation | LOCK_NB)) { return {{}, errno == EWOULDBLOCK ? Error::busy : Error::io}; }
    auto state = std::make_shared<StagingState>();
    state->path = path; state->root = std::move(root); state->lock = std::move(lock); state->limits = limits; state->access = access;
    state->io = io ? std::move(io) : std::make_shared<StagingIo>();
    if (auto e = state->check(); e != Error::none) { return {{}, e}; }
    if (access == StagingAccess::owner && (::fsync(state->lock.get()) || ::fsync(state->root.get()))) { return {{}, Error::io}; }
    return {std::unique_ptr<ArtifactStaging>(new ArtifactStaging(std::move(state))), Error::none};
}
Error ArtifactStaging::ready_status(const ArtifactIdentity& id, const Window& window) const {
    if (!state_->valid(id)) { return Error::invalid_input; }
    if (!window.live()) { return Error::window_closed; }
    if (const auto error = state_->check(); error != Error::none) { return error; }
    const auto ready = state_->ready(id);
    return window.live() ? ready.second : Error::window_closed;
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
    if (state_->access == StagingAccess::owner) {
        if (auto e = state_->sync(state_->root.get(), window); e != Error::none) { return {e, {}}; }
    }
    auto impl = std::make_unique<StagedArtifact::Impl>();
    impl->state = state_; impl->identity = id; impl->fd = std::move(fd); impl->stamp = after;
    auto pin = std::shared_ptr<const StagedArtifact>(new StagedArtifact(std::move(impl)));
    if (auto e = pin->check(window); e != Error::none) { return {e, {}}; }
    state_->pin = pin; return {Error::none, std::move(pin)};
}
StagingResult ArtifactStaging::acquire_retained_record(const update::Identity& job, const Window& window) {
    // This entry point is for bounded metadata, never for candidate admission.
    if (state_->access != StagingAccess::retained_reader) {
        return {Error::invalid_input, {}};
    }
    if (!window.live()) { return {Error::window_closed, {}}; }
    if (const auto error = state_->check(); error != Error::none) { return {error, {}}; }
    Fd dir(::openat(state_->root.get(), "ready", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (dir.get() < 0) { return {system_error(), {}}; }
    if (!private_dir(dir.get())) { return {Error::unsafe, {}}; }
    const auto [text, error] = state_->read_index(dir.get());
    if (error != Error::none) { return {error, {}}; }
    try {
        const auto value = nlohmann::json::parse(text);
        const auto sha = decode_digest(value.at("sha256").get<std::string>());
        if (!sha || !value.at("bytes").is_number_unsigned()) { return {Error::unsafe, {}}; }
        const ArtifactIdentity id{job, *sha, value.at("bytes").get<std::uint64_t>()};
        if (text != index_bytes(id)) { return {Error::hash_mismatch, {}}; }
        return acquire(id, window);
    } catch (const nlohmann::json::exception&) {
        return {Error::unsafe, {}};
    }
}
StagingResult ArtifactStaging::import_file(int source, const ArtifactIdentity& id, const Window& window) {
    struct stat before{};
    return import(id, window, [&](int writer) {
        auto [hash, copied] = state_->hash(source, writer, id, window);
        if (copied != Error::none) { return copied; }
        if (hash != id.sha256) { return Error::hash_mismatch; }
        struct stat after{};
        return !::fstat(source, &after) && stamp_equal(before, after) ? Error::none : Error::unsafe;
    }, [&] {
        const auto flags = ::fcntl(source, F_GETFL);
        if (flags < 0 || (flags & O_PATH) || (flags & O_ACCMODE) != O_RDONLY || ::fstat(source, &before)
                || !S_ISREG(before.st_mode) || before.st_size < 0 || static_cast<std::uint64_t>(before.st_size) != id.bytes) {
            return Error::invalid_input;
        }
        return Error::none;
    });
}
StagingResult ArtifactStaging::adopt_incoming(const std::filesystem::path& control,
        const ArtifactIdentity& id, const Window& window) {
    if (state_->access != StagingAccess::owner || !state_->valid(id) ||
        control != state_->path.parent_path() / "control") { return {Error::invalid_input, {}}; }
    if (!window.live()) { return {Error::window_closed, {}}; }
    if (const auto error = state_->check(); error != Error::none) { return {error, {}}; }
    auto present = acquire(id, window);
    if (present.error != Error::missing) { return present; }

    auto source = absolute_dir(control);
    if (source.get() < 0 || !private_dir(source.get())) { return {Error::unsafe, {}}; }
    if (::mkdirat(state_->root.get(), "incoming", 0700) && errno != EEXIST) { return {system_error(), {}}; }
    Fd incoming(::openat(state_->root.get(), "incoming", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (incoming.get() < 0 || !private_dir(incoming.get())) { return {Error::unsafe, {}}; }
    const auto [names, listed] = entries(incoming.get(), 2);
    if (listed != Error::none || std::ranges::any_of(names, [](const auto& name) {
        return name != "artifact.raucb" && name != "identity.json";
    })) { return {Error::unsafe, {}}; }
    struct stat stage_stat{}, control_stat{};
    if (::fstat(incoming.get(), &stage_stat) || ::fstat(source.get(), &control_stat) ||
        stage_stat.st_dev != control_stat.st_dev) { return {Error::unsafe, {}}; }
    const bool moved = names.contains("artifact.raucb");
    const int listed_root = moved ? incoming.get() : source.get();
    const char* leaf = moved ? "artifact.raucb" : "incoming.raucb";
    if (moved) {
        struct stat duplicate{};
        if (!::fstatat(source.get(), "incoming.raucb", &duplicate, AT_SYMLINK_NOFOLLOW) || errno != ENOENT) {
            return {Error::unsafe, {}};
        }
    }
    Fd bundle(::openat(listed_root, leaf, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (bundle.get() < 0) { return {system_error(), {}}; }
    struct stat before{}, after{};
    if (!(regular(bundle.get(), 0600) || (moved && regular(bundle.get(), 0400))) || ::fstat(bundle.get(), &before) ||
        before.st_size <= 0 || static_cast<std::uint64_t>(before.st_size) != id.bytes) { return {Error::unsafe, {}}; }
    struct statvfs space{};
    if (::fstatvfs(incoming.get(), &space) || !space.f_frsize ||
        space.f_bavail > std::numeric_limits<std::uint64_t>::max() / space.f_frsize) { return {Error::io, {}}; }
    if (space.f_bavail * space.f_frsize < state_->limits.reserve_free_bytes + metadata_reserve) { return {Error::no_space, {}}; }
    const auto [observed, hashed] = state_->hash(bundle.get(), -1, id, window);
    if (hashed != Error::none) { return {hashed, {}}; }
    if (observed != id.sha256) { return {Error::hash_mismatch, {}}; }
    if (::fstatat(listed_root, leaf, &after, AT_SYMLINK_NOFOLLOW) || !stamp_equal(before, after) ||
        state_->check() != Error::none || !window.live()) { return {Error::unsafe, {}}; }
    if (!moved) {
        if (::syscall(SYS_renameat2, source.get(), leaf, incoming.get(), "artifact.raucb", RENAME_NOREPLACE)) {
            return {system_error(), {}};
        }
        if (state_->sync(source.get(), window) != Error::none) { return {Error::commit_indeterminate, {}}; }
    }
    Fd named(::openat(incoming.get(), "artifact.raucb", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (named.get() < 0 || !same(bundle.get(), named.get()) || ::fchmod(bundle.get(), 0400) ||
        state_->sync(bundle.get(), window) != Error::none) { return {Error::commit_indeterminate, {}}; }

    if (names.contains("identity.json")) {
        Fd index(::openat(incoming.get(), "identity.json", O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (index.get() < 0 || !regular(index.get(), 0600) || ::unlinkat(incoming.get(), "identity.json", 0)) {
            return {Error::unsafe, {}};
        }
    }
    Fd index(::openat(incoming.get(), "identity.json", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (index.get() < 0 || !regular(index.get(), 0600)) { return {Error::io, {}}; }
    const auto canonical = index_bytes(id);
    if (state_->write(index.get(), canonical.data(), canonical.size(), window) != Error::none ||
        state_->sync(index.get(), window) != Error::none || state_->sync(incoming.get(), window) != Error::none ||
        state_->check() != Error::none || !window.live() ||
        state_->io->publish(state_->root.get(), "incoming", "ready") || state_->sync(state_->root.get(), window) != Error::none) {
        return {Error::commit_indeterminate, {}};
    }
    return acquire(id, window);
}
StagingResult ArtifactStaging::import_stream(const ArtifactIdentity& id, const Window& window,
        const StreamProducer& produce) {
    if (!produce) { return {Error::invalid_input, {}}; }
    return import(id, window, [&](int writer) {
        std::unique_ptr<EVP_MD_CTX, decltype(&::EVP_MD_CTX_free)> digest(::EVP_MD_CTX_new(), &::EVP_MD_CTX_free);
        if (!digest || ::EVP_DigestInit_ex(digest.get(), ::EVP_sha256(), nullptr) != 1) { return Error::io; }
        auto error = Error::none;
        std::uint64_t received = 0, synced = 0;
        // Flush periodically so a 512 MiB artifact never piles up as dirty pages on a
        // small-RAM board, and the final fsync only has the last interval to write.
        constexpr std::uint64_t sync_interval = 8ULL * 1024U * 1024U;
        const auto accept = [&](std::span<const char> bytes) {
            if (error != Error::none) { return false; }
            if (bytes.size() > id.bytes - received) { error = Error::limit; return false; }
            error = state_->write(writer, bytes.data(), bytes.size(), window);
            if (error != Error::none) { return false; }
            if (::EVP_DigestUpdate(digest.get(), bytes.data(), bytes.size()) != 1) { error = Error::io; return false; }
            received += bytes.size();
            if (received - synced >= sync_interval) {
                error = state_->sync(writer, window);
                if (error != Error::none) { return false; }
                synced = received;
            }
            return true;
        };
        const bool finished = produce(accept);
        if (error != Error::none) { return error; }
        if (!window.live()) { return Error::window_closed; }
        if (!finished || received != id.bytes) { return Error::transfer_interrupted; }
        update::Digest hash{};
        unsigned length{};
        if (::EVP_DigestFinal_ex(digest.get(), hash.data(), &length) != 1 || length != hash.size()) { return Error::io; }
        return hash == id.sha256 ? Error::none : Error::hash_mismatch;
    });
}
StagingResult ArtifactStaging::import(const ArtifactIdentity& id, const Window& window,
        const std::function<Error(int)>& copy, const std::function<Error()>& precheck) {
    if (state_->access != StagingAccess::owner) { return {Error::invalid_input, {}}; }
    if (!state_->valid(id)) { return {Error::invalid_input, {}}; }
    if (!window.live()) { return {Error::window_closed, {}}; }
    if (auto e = state_->check(); e != Error::none) { return {e, {}}; }
    auto [names, listed] = entries(state_->root.get(), 2);
    if (listed != Error::none) { return {listed, {}}; }
    if (names.contains("ready")) { return {Error::busy, {}}; }
    if (names.size() != 1) { return {Error::recovery_required, {}}; }
    if (precheck) { if (auto e = precheck(); e != Error::none) { return {e, {}}; } }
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
    if (auto copied = copy(writer.get()); copied != Error::none) { return {copied, {}}; }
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
    if (state_->access != StagingAccess::owner) { return Error::invalid_input; }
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
Error ArtifactStaging::reclaim_retired(const ArtifactIdentity& id, const StagedArtifactNodes& expected, const Window& window) {
    if (state_->access!=StagingAccess::existing_owner || !state_->valid(id)) { return Error::invalid_input; }
    if (!window.live()) { return Error::window_closed; }
    if (auto e=state_->check(); e!=Error::none) { return e; }
    if (!state_->pin.expired()) { return Error::busy; }
    struct stat root{},lock{};
    const auto node=[](const struct stat& info) {
        return FileNodeId{static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino)};
    };
    if (::fstat(state_->root.get(),&root) || ::fstat(state_->lock.get(),&lock) ||
        node(root)!=expected.root || node(lock)!=expected.owner_lock || !expected.artifact.inode ||
        expected.artifact.device!=expected.root.device) { return Error::unsafe; }
    auto [names,error]=entries(state_->root.get(),2);
    if (error!=Error::none) { return error; }
    if (names.size()==1 && names.contains("owner.lock")) { return state_->sync(state_->root.get(),window); }
    const bool attached=names.contains("ready");
    if (!names.contains("owner.lock") || (!attached && !names.contains("discarded"))) { return Error::unsafe; }
    const char* leaf=attached?"ready":"discarded";
    Fd directory(::openat(state_->root.get(),leaf,O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (directory.get()<0 || !private_dir(directory.get())) { return Error::unsafe; }
    const auto [children,listed]=entries(directory.get(),2);
    if (listed!=Error::none || std::ranges::any_of(children,[](const auto& name) {
        return name!="artifact.raucb" && name!="identity.json";
    }) || (attached && children.size()!=2)) { return Error::unsafe; }
    if (children.contains("identity.json")) {
        if (auto e=state_->check_index(directory.get(),id); e!=Error::none) { return e; }
    }
    if (children.contains("artifact.raucb")) {
        auto [file,opened]=state_->payload(directory.get(),id);
        if (opened!=Error::none) { return opened; }
        struct stat before{},after{};
        if (::fstat(file.get(),&before) || node(before)!=expected.artifact) { return Error::unsafe; }
        const auto [sha,hashed]=state_->hash(file.get(),-1,id,window);
        if (hashed!=Error::none) { return hashed; }
        if (sha!=id.sha256) { return Error::hash_mismatch; }
        auto [named,again]=state_->payload(directory.get(),id);
        if (again!=Error::none || !same(file.get(),named.get()) || ::fstat(file.get(),&after) ||
            !stamp_equal(before,after)) { return Error::unsafe; }
    }
    if (!window.live()) { return Error::window_closed; }
    if (auto e=state_->check(); e!=Error::none) { return e; }
    Fd current(::openat(state_->root.get(),leaf,O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    const auto [latest,relisted]=entries(directory.get(),2);
    if (current.get()<0 || !same(current.get(),directory.get()) || relisted!=Error::none ||
        latest!=children) { return Error::unsafe; }
    try {
        if (attached && state_->io->publish(state_->root.get(),"ready","discarded")) { return Error::commit_indeterminate; }
        if (state_->sync(state_->root.get(),window)!=Error::none) { return Error::commit_indeterminate; }
        return state_->clean("discarded",window);
    } catch (...) { return Error::commit_indeterminate; }
}
Error ArtifactStaging::recover(const Window& window) {
    if (state_->access != StagingAccess::owner) { return Error::invalid_input; }
    if (!window.live()) { return Error::window_closed; }
    if (auto e = state_->check(); e != Error::none) { return e; }
    auto [names, e] = entries(state_->root.get(), 2);
    if (e != Error::none) { return e; }
    if (names.contains("incoming")) { return state_->clean("incoming", window); }
    if (names.contains("discarded")) { return state_->clean("discarded", window); }
    return Error::none;
}
}
