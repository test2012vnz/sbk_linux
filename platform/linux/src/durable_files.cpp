#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sbk_edge/platform/linux/durable_files.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
std::ptrdiff_t LinuxFileIo::write(int fd, const char* data, std::size_t bytes) { return ::write(fd, data, bytes); }
std::ptrdiff_t LinuxFileIo::read(int fd, char* data, std::size_t bytes) { return ::read(fd, data, bytes); }
int LinuxFileIo::sync(int fd) { return ::fsync(fd); }
int LinuxFileIo::close(int fd) { return ::close(fd); }
namespace {
constexpr unsigned interrupted_limit = 32;
constexpr std::size_t path_limit = 1024;
constexpr std::size_t entry_limit = 256;
class Fd {
public:
    Fd() = default;
    explicit Fd(int value) : value_(value) {}
    ~Fd() { if (value_ >= 0) { ::close(value_); } }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(std::exchange(other.value_, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { if (value_ >= 0) { ::close(value_); } value_ = std::exchange(other.value_, -1); }
        return *this;
    }
    int get() const { return value_; }
    int release() { return std::exchange(value_, -1); }
private:
    int value_{-1};
};
struct DirectoryCloser {
    void operator()(DIR* dir) const noexcept { (void)::closedir(dir); }
};
FileError system_error() {
    switch (errno) {
    case ENOENT: return FileError::missing;
    case EEXIST: case ENOTEMPTY: return FileError::exists;
    case ENOSPC: case EDQUOT: return FileError::no_space;
    case ELOOP: case ENOTDIR: case EACCES: case EPERM: return FileError::unsafe;
    case ENOSYS: case EOPNOTSUPP: case EXDEV: return FileError::unsupported;
    default: return FileError::io;
    }
}
bool private_directory(int fd) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
           (st.st_mode & 07777U) == 0700;
}
bool regular(int fd) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() &&
           st.st_nlink == 1 && (st.st_mode & 07777U) == 0600;
}
bool same(int a, int b) {
    struct stat x{}, y{};
    return ::fstat(a, &x) == 0 && ::fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
Fd absolute_directory(const std::filesystem::path& path) {
    Fd current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (current.get() < 0) { return {}; }
    for (const auto& component : path.relative_path()) {
        const auto part = component.string();
        if (part.empty() || part == "." || part == "..") { errno = EINVAL; return {}; }
        Fd next(::openat(current.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (next.get() < 0) { return {}; }
        struct stat st{};
        if (::fstat(next.get(), &st) != 0) { return {}; }
        const bool trusted_sticky = (st.st_mode & S_ISVTX) && (st.st_uid == 0 || st.st_uid == ::geteuid());
        if ((st.st_mode & 0022U) && !trusted_sticky) { errno = EACCES; return {}; }
        current = std::move(next);
    }
    return current;
}
bool path_valid(std::string_view path, bool empty = false) {
    if (path.empty()) { return empty; }
    if (path.size() > path_limit || path.front() == '/' || path.back() == '/') { return false; }
    std::size_t begin = 0;
    unsigned depth = 0;
    while (begin < path.size()) {
        const auto end = path.find('/', begin);
        const auto part = path.substr(begin, end == path.npos ? end : end - begin);
        if (part.empty() || part == "." || part == ".." || part.size() > 128 || ++depth > 8) { return false; }
        for (const char c : part) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) { return false; }
        }
        if (end == path.npos) { break; }
        begin = end + 1;
    }
    return path != "owner.lock";
}
class LinuxFiles final : public DurableFiles {
public:
    LinuxFiles(std::filesystem::path path, Fd root, Fd lock, std::shared_ptr<LinuxFileIo> io)
        : path_(std::move(path)), root_(std::move(root)), lock_(std::move(lock)), io_(std::move(io)) {}
    FileResult check_root() override {
        Fd actual = absolute_directory(path_);
        if (actual.get() < 0 || !same(actual.get(), root_.get()) || !private_directory(root_.get())) { return {FileError::unsafe}; }
        Fd lock(::openat(root_.get(), "owner.lock", O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (lock.get() < 0 || !regular(lock.get()) || !same(lock.get(), lock_.get())) { return {FileError::unsafe}; }
        return {};
    }
    FileResult create_directory(std::string_view path) override {
        auto p = parent(path);
        if (p.error != FileError::none) { return {p.error}; }
        if (::mkdirat(p.fd.get(), p.leaf.c_str(), 0700) != 0) { return {system_error()}; }
        return {};
    }
    FileResult write_new(std::string_view path, std::string_view bytes) override {
        auto p = parent(path);
        if (p.error != FileError::none) { return {p.error}; }
        Fd fd(::openat(p.fd.get(), p.leaf.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
        if (fd.get() < 0) { return {system_error()}; }
        FileError error = FileError::none;
        if (!regular(fd.get())) { error = FileError::unsafe; }
        std::size_t offset = 0;
        unsigned interrupted = 0;
        while (error == FileError::none && offset < bytes.size()) {
            const auto count = io_->write(fd.get(), bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR && ++interrupted < interrupted_limit) { continue; }
            if (count < 0) { error = system_error(); break; }
            if (count == 0 || static_cast<std::size_t>(count) > bytes.size() - offset) { error = FileError::io; break; }
            interrupted = 0; offset += static_cast<std::size_t>(count);
        }
        if (error == FileError::none) { error = sync(fd.get()); }
        if (io_->close(fd.release()) != 0 && error == FileError::none) { error = FileError::io; }
        if (error != FileError::none) { (void)::unlinkat(p.fd.get(), p.leaf.c_str(), 0); }
        return {error};
    }
    FileBytes read(std::string_view path, std::size_t max_bytes) override {
        if (max_bytes == 0 || max_bytes == std::numeric_limits<std::size_t>::max()) { return {{FileError::limit}, {}}; }
        auto [fd, size, error] = open_read(path, max_bytes);
        if (error != FileError::none) { return {{error}, {}}; }
        std::string bytes;
        bytes.reserve(size);
        std::array<char, 16384> buffer{};
        unsigned interrupted = 0;
        while (bytes.size() <= max_bytes) {
            const auto amount = std::min(buffer.size(), max_bytes + 1 - bytes.size());
            if (amount == 0) { break; }
            const auto count = io_->read(fd.get(), buffer.data(), amount);
            if (count < 0 && errno == EINTR && ++interrupted < interrupted_limit) { continue; }
            if (count < 0 || static_cast<std::uint64_t>(count) > amount) { return {{FileError::io}, {}}; }
            if (count == 0) { break; }
            interrupted = 0; bytes.append(buffer.data(), static_cast<std::size_t>(count));
        }
        if (bytes.size() > max_bytes) { return {{FileError::limit}, {}}; }
        if (bytes.size() != size) { return {{FileError::io}, {}}; }
        if (io_->close(fd.release()) != 0) { return {{FileError::io}, {}}; }
        return {{}, std::move(bytes)};
    }
    FileRead read_into(std::string_view path, std::span<char> output) override {
        if (output.empty()) { return {{FileError::limit}, 0}; }
        auto [fd, size, error] = open_read(path, output.size());
        if (error != FileError::none) { return {{error}, 0}; }
        unsigned interrupted = 0;
        std::size_t offset = 0;
        while (offset < size) {
            const auto amount = std::min(size - offset, std::size_t{16384});
            const auto count = io_->read(fd.get(), output.data() + offset, amount);
            if (count < 0 && errno == EINTR && ++interrupted < interrupted_limit) { continue; }
            if (count <= 0 || static_cast<std::size_t>(count) > amount) { return {{FileError::io}, 0}; }
            interrupted = 0;
            offset += static_cast<std::size_t>(count);
        }
        struct stat current{};
        if (::fstat(fd.get(), &current) != 0 || current.st_size < 0) { return {{FileError::io}, 0}; }
        const auto final_size = static_cast<std::uint64_t>(current.st_size);
        if (final_size > output.size()) { return {{FileError::limit}, 0}; }
        if (final_size != size || io_->close(fd.release()) != 0) { return {{FileError::io}, 0}; }
        return {{}, size};
    }
    FileResult sync_directory(std::string_view path) override {
        auto dir = directory(path);
        if (dir.error != FileError::none) { return {dir.error}; }
        return {sync(dir.fd.get())};
    }
    FileResult publish_directory(std::string_view from, std::string_view to) override {
        auto a = parent(from); if (a.error != FileError::none) { return {a.error}; }
        auto b = parent(to); if (b.error != FileError::none) { return {b.error}; }
        Fd source(::openat(a.fd.get(), a.leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (source.get() < 0 || !private_directory(source.get())) { return {FileError::unsafe}; }
        if (::syscall(SYS_renameat2, a.fd.get(), a.leaf.c_str(), b.fd.get(), b.leaf.c_str(), RENAME_NOREPLACE) != 0) {
            return {errno == EINVAL ? FileError::unsupported : system_error()};
        }
        return {};
    }
    FileResult replace_file(std::string_view from, std::string_view to) override {
        auto a = parent(from); if (a.error != FileError::none) { return {a.error}; }
        auto b = parent(to); if (b.error != FileError::none) { return {b.error}; }
        Fd source(::openat(a.fd.get(), a.leaf.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (source.get() < 0 || !regular(source.get())) { return {FileError::unsafe}; }
        Fd target(::openat(b.fd.get(), b.leaf.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (target.get() >= 0 ? !regular(target.get()) : errno != ENOENT) { return {FileError::unsafe}; }
        if (::renameat(a.fd.get(), a.leaf.c_str(), b.fd.get(), b.leaf.c_str()) != 0) { return {system_error()}; }
        return {};
    }
    FileResult remove_file(std::string_view path) override {
        auto p = parent(path); if (p.error != FileError::none) { return {p.error}; }
        Fd pin(::openat(p.fd.get(), p.leaf.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (pin.get() < 0) { return {system_error()}; }
        if (!regular(pin.get())) { return {FileError::unsafe}; }
        if (::unlinkat(p.fd.get(), p.leaf.c_str(), 0) != 0) { return {system_error()}; }
        return {};
    }
    FileResult remove_directory(std::string_view path) override {
        auto p = parent(path); if (p.error != FileError::none) { return {p.error}; }
        Fd pin(::openat(p.fd.get(), p.leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (pin.get() < 0 || !private_directory(pin.get())) { return {FileError::unsafe}; }
        if (::unlinkat(p.fd.get(), p.leaf.c_str(), AT_REMOVEDIR) != 0) { return {system_error()}; }
        return {};
    }
    FileEntries list(std::string_view path, std::size_t max_entries) override {
        if (max_entries == 0 || max_entries > entry_limit) { return {{FileError::limit}, {}}; }
        auto d = directory(path); if (d.error != FileError::none) { return {{d.error}, {}}; }
        std::unique_ptr<DIR, DirectoryCloser> owner(::fdopendir(d.fd.get()));
        if (!owner) { return {{FileError::io}, {}}; }
        (void)d.fd.release();
        DIR* dir = owner.get();
        FileEntries result;
        errno = 0;
        while (auto* item = ::readdir(dir)) {
            const std::string name(item->d_name);
            if (name == "." || name == "..") { continue; }
            if (result.entries.size() >= max_entries) { result.error = FileError::limit; break; }
            struct stat st{};
            if (::fstatat(::dirfd(dir), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) { result.error = FileError::io; break; }
            const bool is_dir = S_ISDIR(st.st_mode);
            if ((!is_dir && !S_ISREG(st.st_mode)) || st.st_uid != ::geteuid() ||
                (st.st_mode & 07777U) != (is_dir ? 0700U : 0600U) || (!is_dir && st.st_nlink != 1) || st.st_size < 0) {
                result.error = FileError::unsafe; break;
            }
            result.entries.push_back({name, is_dir, is_dir ? 0 : static_cast<std::uint64_t>(st.st_size)});
            errno = 0;
        }
        if (errno != 0 && result.ok()) { result.error = FileError::io; }
        if (::closedir(owner.release()) != 0 && result.ok()) { result.error = FileError::io; }
        if (!result.ok()) { result.entries.clear(); }
        return result;
    }
    FileSpace space() override {
        if (auto checked = check_root(); !checked.ok()) { return {{checked.error}, 0}; }
        struct statvfs info{};
        if (::fstatvfs(root_.get(), &info) != 0) { return {{system_error()}, 0}; }
        const auto blocks = static_cast<std::uint64_t>(info.f_bavail);
        const auto size = static_cast<std::uint64_t>(info.f_frsize);
        if (size == 0 || blocks > UINT64_MAX / size) { return {{FileError::io}, 0}; }
        return {{}, blocks * size};
    }
private:
    struct ReadDescriptor { Fd fd; std::size_t size{}; FileError error{FileError::none}; };
    ReadDescriptor open_read(std::string_view path, std::size_t max_bytes) {
        auto p = parent(path);
        if (p.error != FileError::none) { return {{}, 0, p.error}; }
        Fd pin(::openat(p.fd.get(), p.leaf.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (pin.get() < 0) { return {{}, 0, system_error()}; }
        if (!regular(pin.get())) { return {{}, 0, FileError::unsafe}; }
        struct stat st{};
        if (::fstat(pin.get(), &st) != 0 || st.st_size < 0) { return {{}, 0, FileError::io}; }
        if (static_cast<std::uint64_t>(st.st_size) > max_bytes) { return {{}, 0, FileError::limit}; }
        const auto name = "/proc/self/fd/" + std::to_string(pin.get());
        Fd fd(::open(name.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (fd.get() < 0 || !regular(fd.get()) || !same(fd.get(), pin.get())) { return {{}, 0, FileError::unsafe}; }
        return {std::move(fd), static_cast<std::size_t>(st.st_size), FileError::none};
    }
    struct Parent { Fd fd; std::string leaf; FileError error{FileError::none}; };
    Parent directory(std::string_view path) {
        if (!path_valid(path, true)) { return {{}, {}, FileError::invalid_path}; }
        if (auto check = check_root(); !check.ok()) { return {{}, {}, check.error}; }
        Fd current(::openat(root_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (current.get() < 0) { return {{}, {}, system_error()}; }
        std::size_t begin = 0;
        while (begin < path.size()) {
            const auto end = path.find('/', begin);
            const std::string part(path.substr(begin, end == path.npos ? end : end - begin));
            Fd next(::openat(current.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (next.get() < 0) { return {{}, {}, system_error()}; }
            if (!private_directory(next.get())) { return {{}, {}, FileError::unsafe}; }
            current = std::move(next);
            if (end == path.npos) { break; }
            begin = end + 1;
        }
        return {std::move(current), {}, FileError::none};
    }
    Parent parent(std::string_view path) {
        if (!path_valid(path)) { return {{}, {}, FileError::invalid_path}; }
        const auto slash = path.rfind('/');
        auto result = directory(slash == path.npos ? std::string_view{} : path.substr(0, slash));
        result.leaf = std::string(path.substr(slash == path.npos ? 0 : slash + 1));
        return result;
    }
    FileError sync(int fd) {
        for (unsigned n = 0; n < interrupted_limit; ++n) {
            if (io_->sync(fd) == 0) { return FileError::none; }
            if (errno != EINTR) { return system_error(); }
        }
        return FileError::io;
    }
    std::filesystem::path path_;
    Fd root_;
    Fd lock_;
    std::shared_ptr<LinuxFileIo> io_;
};
}
DurableFilesOpen open_durable_files(const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io) {
    if (!root.is_absolute() || root != root.lexically_normal() || root == "/" || root.string().find('\0') != std::string::npos) {
        return {{}, FileError::invalid_path};
    }
    Fd directory = absolute_directory(root);
    if (directory.get() < 0) { return {{}, system_error()}; }
    if (!private_directory(directory.get())) { return {{}, FileError::unsafe}; }
    Fd lock(::openat(directory.get(), "owner.lock", O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
    if (lock.get() < 0) {
        if (errno != EEXIST) { return {{}, system_error()}; }
        Fd pin(::openat(directory.get(), "owner.lock", O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (pin.get() < 0 || !regular(pin.get())) { return {{}, FileError::unsafe}; }
        const auto pinned_path = "/proc/self/fd/" + std::to_string(pin.get());
        lock = Fd(::open(pinned_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
        if (lock.get() < 0 || !same(lock.get(), pin.get())) { return {{}, FileError::unsafe}; }
    }
    if (!regular(lock.get())) { return {{}, FileError::unsafe}; }
    if (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) { return {{}, errno == EWOULDBLOCK ? FileError::locked : system_error()}; }
    if (!io) { io = std::make_shared<LinuxFileIo>(); }
    auto result = std::make_unique<LinuxFiles>(root, std::move(directory), std::move(lock), std::move(io));
    if (auto checked = result->check_root(); !checked.ok()) { return {{}, checked.error}; }
    return {std::move(result), FileError::none};
}
}  // namespace sbk::edge::platform::linux
