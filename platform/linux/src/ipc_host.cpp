#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
struct Fd { int value{-1}; ~Fd() { if (value >= 0) { ::close(value); } } };
[[noreturn]] void invalid() { throw std::runtime_error("ipc_filesystem_policy"); }
std::size_t channel_index(IpcChannel channel) {
    switch (channel) { case IpcChannel::query: return 0; case IpcChannel::status: return 1; }
    invalid();
}
const char* socket_name(IpcChannel channel) { return channel_index(channel) == 0 ? "query.sock" : "status.sock"; }
std::optional<std::int64_t> now(clockid_t id) noexcept {
    timespec ts{};
    if (::clock_gettime(id, &ts) || ts.tv_sec < 0 || ts.tv_sec > INT64_MAX / 1'000'000'000 - 1) { return {}; }
    return static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}
bool directory_matches(int fd, const std::filesystem::path& path, std::uint64_t dev, std::uint64_t ino) {
    struct stat a{}, b{};
    return ::fstat(fd, &a) == 0 && ::lstat(path.c_str(), &b) == 0 && S_ISDIR(b.st_mode) &&
        a.st_dev == dev && a.st_ino == ino && b.st_dev == dev && b.st_ino == ino;
}
}
std::optional<HostClockSample> LinuxHostClock::sample() const noexcept {
    HostClockSample out;
    const auto before = now(CLOCK_MONOTONIC); const auto boot = now(CLOCK_BOOTTIME); const auto after = now(CLOCK_MONOTONIC);
    if (!before || !boot || !after) { return {}; }
    struct stat ns{};
    if (::stat("/proc/self/ns/time", &ns) || ns.st_ino == 0) { return {}; }
    Fd fd{::open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    std::array<char, 37> text{};
    if (fd.value < 0 || ::read(fd.value, text.data(), text.size()) != static_cast<ssize_t>(text.size()) || text[36] != '\n') { return {}; }
    std::size_t index = 0; int high = -1;
    for (std::size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (text[i] != '-') { return {}; } continue; }
        const auto c = text[i]; const int n = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (n < 0) { return {}; }
        if (high < 0) { high = n; } else { out.boot[index++] = static_cast<std::uint8_t>((high << 4) | n); high = -1; }
    }
    if (std::all_of(out.boot.begin(), out.boot.end(), [](auto v) { return v == 0; })) { return {}; }
    out.namespace_device = ns.st_dev; out.namespace_inode = ns.st_ino;
    out.monotonic_before_ns = *before; out.boottime_ns = *boot; out.monotonic_after_ns = *after;
    return out;
}
int open_private_directory(const std::filesystem::path& path, std::uint32_t owner, unsigned mode) {
    if (!path.is_absolute() || path != path.lexically_normal() || path.string().find('\0') != std::string::npos) { invalid(); }
    Fd current{::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    for (const auto& part : path.relative_path()) {
        if (part.empty() || part == "." || part == "..") { invalid(); }
        const int next = ::openat(current.value, part.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) { invalid(); }
        ::close(current.value); current.value = next;
    }
    struct stat st{};
    if (::fstat(current.value, &st) || st.st_uid != owner || (st.st_mode & 07777U) != mode) { invalid(); }
    const int result = current.value; current.value = -1; return result;
}
std::array<char, 41> read_curve_key(const std::filesystem::path& path) {
    Fd parent{open_private_directory(path.parent_path(), ::geteuid(), 0700)};
    const auto name = path.filename().string();
    if (name.empty() || name == "." || name == ".." || name.find('\0') != std::string::npos) { invalid(); }
    Fd fd{::openat(parent.value, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC)};
    struct stat st{}; std::array<char, 41> bytes{};
    if (fd.value < 0 || ::fstat(fd.value, &st) || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
        st.st_nlink != 1 || (st.st_mode & 07777U) != 0600 || st.st_size != 40 ||
        ::read(fd.value, bytes.data(), bytes.size()) != 40) { invalid(); }
    return bytes;
}
std::string ipc_endpoint_uri(const std::filesystem::path& directory, IpcChannel channel) {
    const auto name = socket_name(channel);
    if ((directory / name).string().size() > 100) { invalid(); }
    Fd parent{open_private_directory(directory, ::geteuid(), 0700)}; struct stat st{};
    if (::fstatat(parent.value, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 07777U) != 0600) { invalid(); }
    } else if (errno != ENOENT) { invalid(); }
    return "ipc://" + (directory / name).string();
}
std::string query_endpoint_uri(const std::filesystem::path& directory) { return ipc_endpoint_uri(directory, IpcChannel::query); }
IpcEndpoint::IpcEndpoint(const std::filesystem::path& directory) : path_(directory) {
    for (const auto channel : {IpcChannel::query, IpcChannel::status}) {
        const auto name = socket_name(channel);
        if ((directory / name).string().size() > 100) { invalid(); }
        sockets_[channel_index(channel)].uri = "ipc://" + (directory / name).string();
    }
    Fd dir{open_private_directory(directory, ::geteuid(), 0700)};
    Fd lock{::openat(dir.value, ".query.lock", O_RDWR | O_CREAT | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0600)};
    struct stat st{}, ds{};
    if (lock.value < 0 || ::fstat(lock.value, &st) || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
        st.st_nlink != 1 || (st.st_mode & 07777U) != 0600 || ::flock(lock.value, LOCK_EX | LOCK_NB) || ::fstat(dir.value, &ds)) { invalid(); }
    device_ = ds.st_dev; inode_ = ds.st_ino;
    directory_ = dir.value; dir.value = -1; lock_ = lock.value; lock.value = -1;
}
const std::string& IpcEndpoint::uri(IpcChannel channel) const { return sockets_[channel_index(channel)].uri; }
void IpcEndpoint::before_bind(IpcChannel channel) {
    const auto name = socket_name(channel); auto& socket = sockets_[channel_index(channel)];
    // Read without changing process-wide umask after worker threads exist.
    std::ifstream status("/proc/self/status"); std::string line; bool safe_mask = false;
    while (std::getline(status, line)) { if (line == "Umask:\t0177") { safe_mask = true; break; } }
    if (!safe_mask) { invalid(); }
    if (!directory_matches(directory_, path_, device_, inode_)) { invalid(); }
    struct stat st{};
    if (::fstatat(directory_, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != ::geteuid()) { invalid(); }
        if (::unlinkat(directory_, name, 0)) { invalid(); }
    } else if (errno != ENOENT) { invalid(); }
    socket.inode = 0;
}
void IpcEndpoint::bound(IpcChannel channel) {
    const auto name = socket_name(channel); auto& socket = sockets_[channel_index(channel)];
    struct stat st{};
    if (!directory_matches(directory_, path_, device_, inode_) ||
        ::fstatat(directory_, name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISSOCK(st.st_mode) ||
        st.st_uid != ::geteuid() || (st.st_mode & 0777U) != 0600) { invalid(); }
    socket.device = st.st_dev; socket.inode = st.st_ino;
}
IpcEndpoint::~IpcEndpoint() {
    for (const auto channel : {IpcChannel::query, IpcChannel::status}) {
        const auto name = socket_name(channel); const auto& socket = sockets_[channel_index(channel)]; struct stat st{};
        if (directory_ >= 0 && socket.inode && directory_matches(directory_, path_, device_, inode_) &&
            ::fstatat(directory_, name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISSOCK(st.st_mode) &&
            st.st_dev == socket.device && st.st_ino == socket.inode) { ::unlinkat(directory_, name, 0); }
    }
    if (lock_ >= 0) { ::close(lock_); }
    if (directory_ >= 0) { ::close(directory_); }
}
}  // namespace sbk::edge::platform::linux
