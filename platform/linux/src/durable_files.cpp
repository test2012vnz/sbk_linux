#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sbk_edge/platform/linux/durable_files.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <set>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
FileResult LinuxFileIo::verify_allocation(int fd, std::uint64_t bytes) {
    constexpr std::uint32_t extent_limit = 128;
    constexpr unsigned retries = 32;
    if (!bytes || bytes > reserved_bytes_limit) { return {FileError::limit}; }
    alignas(fiemap) std::array<std::byte, sizeof(fiemap) + extent_limit * sizeof(fiemap_extent)> buffer{};
    fiemap header;
    std::memset(&header, 0, sizeof(header));
    header.fm_length = bytes; header.fm_extent_count = extent_limit;
    bool mapped = false;
    for (unsigned n = 0; n < retries; ++n) {
        buffer.fill(std::byte{}); std::memcpy(buffer.data(), &header, sizeof(header));
        if (::ioctl(fd, FS_IOC_FIEMAP, buffer.data()) == 0) { mapped = true; break; }
        if (errno != EINTR) { return {errno == EOPNOTSUPP || errno == ENOTTY || errno == ENOSYS ? FileError::unsupported : FileError::io}; }
    }
    if (!mapped) { return {FileError::io}; }
    std::memcpy(&header, buffer.data(), sizeof(header));
    if (!header.fm_mapped_extents || header.fm_mapped_extents > extent_limit) { return {FileError::unsafe}; }
    std::uint64_t covered{};
    constexpr std::uint32_t allowed = FIEMAP_EXTENT_LAST | FIEMAP_EXTENT_UNWRITTEN;
    for (std::uint32_t i = 0; i < header.fm_mapped_extents && covered < bytes; ++i) {
        fiemap_extent extent{};
        std::memcpy(&extent, buffer.data() + sizeof(fiemap) + i * sizeof(extent), sizeof(extent));
        if (extent.fe_flags & ~allowed) { return {FileError::unsupported}; }
        if (!extent.fe_length || extent.fe_logical != covered || extent.fe_length > std::numeric_limits<std::uint64_t>::max() - extent.fe_logical) { return {FileError::unsafe}; }
        const auto end = extent.fe_logical + extent.fe_length;
        if (end <= covered) { return {FileError::unsafe}; }
        covered = end;
    }
    return {covered >= bytes ? FileError::none : FileError::unsafe};
}
std::ptrdiff_t LinuxFileIo::write(int fd, const char* data, std::size_t bytes) { return ::write(fd, data, bytes); }
std::ptrdiff_t LinuxFileIo::read(int fd, char* data, std::size_t bytes) { return ::read(fd, data, bytes); }
int LinuxFileIo::sync(int fd) { return ::fsync(fd); }
int LinuxFileIo::close(int fd) { return ::close(fd); }
int LinuxFileIo::truncate(int fd,std::uint64_t bytes) { return ::ftruncate(fd,static_cast<off_t>(bytes)); }
int LinuxFileIo::allocate(int fd, std::uint64_t bytes) {
    return ::fallocate(fd, 0, 0, static_cast<off_t>(bytes));
}
int LinuxFileIo::create_reserved(int directory,const char* leaf) {
    return ::openat(directory,leaf,O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC,0600);
}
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
bool private_directory(const struct stat& st) {
    return S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 07777U) == 0700;
}
bool private_directory(int fd) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && private_directory(st);
}
bool regular(const struct stat& st) {
    return S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1 && (st.st_mode & 07777U) == 0600;
}
bool regular(int fd) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && regular(st);
}
bool same(const struct stat& x, const struct stat& y) {
    return x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
bool same(int a, int b) {
    struct stat x{}, y{};
    return ::fstat(a, &x) == 0 && ::fstat(b, &y) == 0 && same(x, y);
}
bool same_mount(const EmmcArchiveIdentity& scope, int fd, const char* name = "", int flags = AT_EMPTY_PATH) {
    struct statx info{};
    return !::statx(fd, name, flags, STATX_MNT_ID, &info) &&
        (info.stx_mask & STATX_MNT_ID) && info.stx_mnt_id == scope.mount_id();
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
    class Reservation;
public:
    LinuxFiles(std::filesystem::path path, Fd root, Fd lock, std::shared_ptr<LinuxFileIo> io,
        std::optional<EmmcArchiveIdentity> scope = {})
        : path_(std::move(path)), root_(std::move(root)), lock_(std::move(lock)), io_(std::move(io)),
          scope_(std::move(scope)) {}
    FileResult check_root() override {
        Fd actual = absolute_directory(path_);
        struct stat named_root{}, held_root{};
        if (actual.get() < 0 || ::fstat(actual.get(), &named_root) != 0 || ::fstat(root_.get(), &held_root) != 0 ||
            !same(named_root, held_root) || !private_directory(held_root) ||
            (scope_ && (held_root.st_dev != scope_->device() || !same_mount(*scope_, actual.get()) ||
                !same_mount(*scope_, root_.get())))) { return {FileError::unsafe}; }
        Fd lock(::openat(root_.get(), "owner.lock", O_PATH | O_NOFOLLOW | O_CLOEXEC));
        struct stat named_lock{}, held_lock{};
        if (lock.get() < 0 || ::fstat(lock.get(), &named_lock) != 0 || ::fstat(lock_.get(), &held_lock) != 0 ||
            !regular(named_lock) || !same(named_lock, held_lock) ||
            (scope_ && (!same_mount(*scope_, lock.get()) || !same_mount(*scope_, lock_.get())))) {
            return {FileError::unsafe};
        }
        return {};
    }
    FileRootIdentity root_identity() override {
        if (const auto checked=check_root(); !checked.ok()) { return {{checked.error}, {}}; }
        FileNodeId id;
        if (!node_id(root_.get(), id)) { return {{FileError::unsafe}, {}}; }
        return {{}, id};
    }
    FileReservation reserve_new_files(std::span<const FileAllocation>,std::uint64_t,FileWork) override;
    FileRootOpen open_root(std::string_view,FileRootMode) override;
    FileReservation confirm_existing_files(std::span<const FileAllocation>,std::uint64_t,FileWork) override;
    FileResult verify_allocated_file(const FileEntry&, FileWork) override;
    FileResult write_allocated_file(const FileEntry&, std::string_view, FileWork) override;
    FileResult exchange_allocated_files(const FileEntry&, const FileEntry&, FileWork) override;
    FileRecordReservation reserve_records(std::span<const FileAllocation>,std::uint64_t,FileWork) override;
    FileRecordReservation resume_unused_records(const RecordReservationInventory&,std::uint64_t,FileWork) override;
    FileResult verify_unused_records(const RecordReservationInventory&,FileWork) override;
    FileRecordReservation open_unused_records(const RecordReservationInventory&,std::uint64_t,FileWork) override;
    FileResult verify_reserved_record(const RecordReservationInventory&,std::string_view,std::string_view,
                                      std::span<const char>,FileWork) override;
    FileResult create_directory(std::string_view path) override {
        auto p = parent(path);
        if (p.error != FileError::none) { return {p.error}; }
        if (::mkdirat(p.fd.get(), p.leaf.c_str(), 0700) != 0) { return {system_error()}; }
        // IPC may require umask0177; it must not remove execute permission
        // from storage directories. Only the newly created inode is adjusted.
        Fd created(::openat(p.fd.get(),p.leaf.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        if (created.get()<0) { return {system_error()}; }
        struct stat info{};
        if (::fstat(created.get(),&info)!=0 || !S_ISDIR(info.st_mode) || info.st_uid!=::geteuid() || (info.st_mode&0077U)!=0 ||
            (scope_ && !same_mount(*scope_, created.get()))) { return {FileError::unsafe}; }
        if ((info.st_mode&07777U)!=0700 && ::fchmod(created.get(),0700)!=0) { return {system_error()}; }
        if (!private_directory(created.get())) { return {FileError::unsafe}; }
        auto current=parent(path);
        if (current.error!=FileError::none) { return {current.error}; }
        if (!same(p.fd.get(),current.fd.get())) { return {FileError::unsafe}; }
        Fd named(::openat(current.fd.get(),current.leaf.c_str(),O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        if (named.get()<0 || !same(created.get(),named.get())) { return {FileError::unsafe}; }
        return {};
    }
    FileResult write_new(std::string_view path, std::string_view bytes) override {
        auto p = parent(path);
        if (p.error != FileError::none) { return {p.error}; }
        Fd fd(::openat(p.fd.get(), p.leaf.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
        if (fd.get() < 0) { return {system_error()}; }
        auto error = regular(fd.get()) ? write_all(fd.get(), bytes, {}) : FileError::unsafe;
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
            if ((scope_ && (st.st_dev != scope_->device() ||
                    !same_mount(*scope_, ::dirfd(dir), name.c_str(), AT_SYMLINK_NOFOLLOW))) ||
                (!is_dir && !S_ISREG(st.st_mode)) || st.st_uid != ::geteuid() ||
                (st.st_mode & 07777U) != (is_dir ? 0700U : 0600U) || (!is_dir && st.st_nlink != 1) || st.st_size < 0) {
                result.error = FileError::unsafe; break;
            }
            result.entries.push_back({name, is_dir, is_dir ? 0 : static_cast<std::uint64_t>(st.st_size),
                identity(st)});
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
    FileNodeId identity(const struct stat& info) const {
        return {scope_ ? scope_->persistent_device() : static_cast<std::uint64_t>(info.st_dev),
            static_cast<std::uint64_t>(info.st_ino)};
    }
    bool node_id(int fd, FileNodeId& id) const {
        struct stat info{};
        if (::fstat(fd, &info) || (scope_ && (info.st_dev != scope_->device() || !same_mount(*scope_, fd)))) {
            return false;
        }
        id = identity(info);
        return true;
    }
    bool regular(int fd) const {
        return (!scope_ || same_mount(*scope_, fd)) && linux::regular(fd);
    }
    bool regular(const struct stat& info) const {
        return (!scope_ || info.st_dev == scope_->device()) && linux::regular(info);
    }
    FileReservation allocate_files(std::span<const FileAllocation>,std::uint64_t,FileWork,bool existing,
                                   bool records=false,const RecordReservationInventory* expected=nullptr,bool strict=false,bool read_only=false);
    FileRecordReservation finish_record_reservation(FileReservation,std::uint64_t,FileWork);
    struct ReadDescriptor { Fd fd; std::size_t size{}; FileError error{FileError::none}; };
    ReadDescriptor open_read(std::string_view path, std::size_t max_bytes, bool writable = false) {
        auto p = parent(path);
        if (p.error != FileError::none) { return {{}, 0, p.error}; }
        Fd pin(::openat(p.fd.get(), p.leaf.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (pin.get() < 0) { return {{}, 0, system_error()}; }
        if (!regular(pin.get())) { return {{}, 0, FileError::unsafe}; }
        struct stat st{};
        if (::fstat(pin.get(), &st) != 0 || st.st_size < 0) { return {{}, 0, FileError::io}; }
        if (static_cast<std::uint64_t>(st.st_size) > max_bytes) { return {{}, 0, FileError::limit}; }
        const auto name = "/proc/self/fd/" + std::to_string(pin.get());
        Fd fd(::open(name.c_str(), (writable ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC));
        if (fd.get() < 0 || !regular(fd.get()) || !same(fd.get(), pin.get())) { return {{}, 0, FileError::unsafe}; }
        return {std::move(fd), static_cast<std::size_t>(st.st_size), FileError::none};
    }
    ReadDescriptor open_allocated(const FileEntry&, bool writable, FileWork);
    static bool admitted(FileWork work) { return !work.admitted || work.admitted(work.context); }
    FileError write_all(int fd, std::string_view bytes, FileWork work) {
        std::size_t offset = 0;
        unsigned interrupted = 0;
        while (offset < bytes.size()) {
            if (!admitted(work)) { return FileError::cancelled; }
            const auto count = io_->write(fd, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR && ++interrupted < interrupted_limit) { continue; }
            if (count < 0) { return system_error(); }
            if (count == 0 || static_cast<std::size_t>(count) > bytes.size() - offset) { return FileError::io; }
            interrupted = 0;
            offset += static_cast<std::size_t>(count);
        }
        return FileError::none;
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
            if (!private_directory(next.get()) || (scope_ && !same_mount(*scope_, next.get()))) {
                return {{}, {}, FileError::unsafe};
            }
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
    std::optional<EmmcArchiveIdentity> scope_;
};

LinuxFiles::ReadDescriptor LinuxFiles::open_allocated(const FileEntry& expected, bool writable, FileWork work) {
    if (expected.name == "owner.lock" || expected.name.find('/') != std::string::npos || !path_valid(expected.name) ||
        expected.directory) { return {{}, 0, FileError::invalid_path}; }
    if (!expected.bytes || expected.bytes > reserved_bytes_limit) { return {{}, 0, FileError::limit}; }
    if (!admitted(work)) { return {{}, 0, FileError::cancelled}; }
    auto opened = open_read(expected.name, static_cast<std::size_t>(expected.bytes), writable);
    if (opened.error != FileError::none) { return opened; }
    FileNodeId id;
    if (!node_id(opened.fd.get(), id)) { return {{}, 0, FileError::io}; }
    if (id != expected.identity || opened.size != expected.bytes) { return {{}, 0, FileError::unsafe}; }
    if (const auto result = io_->verify_allocation(opened.fd.get(), expected.bytes); !result.ok()) {
        return {{}, 0, result.error};
    }
    return opened;
}

FileResult LinuxFiles::verify_allocated_file(const FileEntry& expected, FileWork work) {
    auto opened = open_allocated(expected, false, work);
    if (opened.error != FileError::none) { return {opened.error}; }
    if (io_->close(opened.fd.release()) != 0) { return {FileError::io}; }
    return {admitted(work) ? FileError::none : FileError::cancelled};
}

FileResult LinuxFiles::exchange_allocated_files(const FileEntry& left, const FileEntry& right, FileWork work) {
    if (left.name == right.name || left.identity == right.identity) { return {FileError::invalid_path}; }
    auto first = open_allocated(left, false, work);
    if (first.error != FileError::none) { return {first.error}; }
    auto second = open_allocated(right, false, work);
    if (second.error != FileError::none) { return {second.error}; }
    const auto matches = [&](const std::string& name, const FileNodeId& expected) {
        struct stat info{};
        return ::fstatat(root_.get(), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(info.st_mode) &&
            info.st_nlink == 1 && (info.st_mode & 07777U) == 0600U && info.st_uid == ::geteuid() && info.st_gid == ::getegid() &&
            (!scope_ || (info.st_dev == scope_->device() &&
                same_mount(*scope_, root_.get(), name.c_str(), AT_SYMLINK_NOFOLLOW))) &&
            identity(info) == expected;
    };
    if (!admitted(work)) { return {FileError::cancelled}; }
    if (!check_root().ok() || !matches(left.name, left.identity) || !matches(right.name, right.identity)) { return {FileError::unsafe}; }
    if (::syscall(SYS_renameat2, root_.get(), left.name.c_str(), root_.get(), right.name.c_str(), RENAME_EXCHANGE) != 0) {
        return {errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP ? FileError::unsupported : system_error()};
    }
    const bool valid = check_root().ok() && matches(left.name, right.identity) && matches(right.name, left.identity);
    const bool first_closed = io_->close(first.fd.release()) == 0;
    const bool second_closed = io_->close(second.fd.release()) == 0;
    if (!valid) { return {FileError::unsafe}; }
    if (!first_closed || !second_closed) { return {FileError::io}; }
    return {admitted(work) ? FileError::none : FileError::cancelled};
}

FileResult LinuxFiles::write_allocated_file(const FileEntry& expected, std::string_view bytes, FileWork work) {
    if (bytes.empty() || bytes.size() > expected.bytes) { return {FileError::limit}; }
    auto opened = open_allocated(expected, true, work);
    if (opened.error != FileError::none) { return {opened.error}; }
    if (const auto error = write_all(opened.fd.get(), bytes, work); error != FileError::none) { return {error}; }
    if (!admitted(work)) { return {FileError::cancelled}; }
    if (opened.size != bytes.size()) {
        unsigned retries = 0;
        while (io_->truncate(opened.fd.get(), bytes.size()) != 0) {
            if (errno != EINTR || ++retries >= interrupted_limit) { return {system_error()}; }
            if (!admitted(work)) { return {FileError::cancelled}; }
        }
    }
    if (const auto error = sync(opened.fd.get()); error != FileError::none) { return {error}; }
    if (io_->close(opened.fd.release()) != 0) { return {FileError::io}; }
    const FileEntry written{expected.name, false, bytes.size(), expected.identity};
    return verify_allocated_file(written, work);
}

class LinuxFiles::Reservation final : public ReservedFiles, public ReservedRecords {
public:
    struct Row {
        std::string path,leaf;
        Fd parent,fd;
        FileNodeId identity;
        std::uint64_t bytes{},offset{};
        bool removed{},sealed{};
    };
    Reservation(std::unique_ptr<LinuxFiles> owner,bool discard,bool records=false)
        : owner_(std::move(owner)),can_discard_(discard),writable_(discard||records),records_(records) { rows.reserve(reserved_file_limit); }
    std::vector<Row> rows;
    FileError failure{FileError::none};
    FileResult append(std::string_view path,std::span<const char> bytes,FileWork work) override {
        if (!writable_) { return {FileError::unsupported}; }
        if (failure!=FileError::none) { return {failure}; }
        if (finished_ || bytes.empty() || bytes.size()>reserved_chunk_bytes) { return {FileError::limit}; }
        const auto found=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.path==path;});
        if (found==rows.end()) { return {FileError::invalid_path}; }
        if (found->sealed) { return {FileError::exists}; }
        if (bytes.size()>found->bytes-found->offset) { return {FileError::limit}; }
        if (const auto error=check(*found); error!=FileError::none) { return fail(error); }
        std::size_t offset=0; unsigned interrupted=0;
        while (offset<bytes.size()) {
            if (!admitted(work)) { return fail(FileError::cancelled); }
            const auto count=owner_->io_->write(found->fd.get(),bytes.data()+offset,bytes.size()-offset);
            if (count<0 && errno==EINTR && ++interrupted<interrupted_limit) { continue; }
            if (count<0) { return fail(system_error()); }
            if (count==0 || static_cast<std::size_t>(count)>bytes.size()-offset) { return fail(FileError::io); }
            interrupted=0; offset+=static_cast<std::size_t>(count); found->offset+=static_cast<std::uint64_t>(count);
        }
        if (!admitted(work)) { return fail(FileError::cancelled); }
        return fail(check(*found));
    }
    FileResult finish(FileWork work) override {
        if (failure!=FileError::none) { return {failure}; }
        if (finished_) { return {FileError::exists}; }
        if (std::any_of(rows.begin(),rows.end(),[](const auto& row){return row.offset!=row.bytes;})) { return {FileError::limit}; }
        for (auto& row:rows) {
            if (!admitted(work)) { return fail(FileError::cancelled); }
            if (const auto error=check(row); error!=FileError::none) { return fail(error); }
            if (const auto error=owner_->sync(row.fd.get()); error!=FileError::none) { return fail(error); }
            if (owner_->io_->close(row.fd.release())!=0) { return fail(FileError::io); }
            if (const auto error=check(row); error!=FileError::none) { return fail(error); }
        }
        if (!admitted(work)) { return fail(FileError::cancelled); }
        finished_=true; return {};
    }
    FileResult discard() override {
        if (!can_discard_) { return {FileError::unsupported}; }
        if (finished_) { return {FileError::exists}; }
        failure=FileError::cancelled;
        for (auto& row:rows) {
            if (row.removed) { continue; }
            if (const auto error=check(row,false); error!=FileError::none) { return {error}; }
            if (::unlinkat(row.parent.get(),row.leaf.c_str(),0)!=0) { return {system_error()}; }
            row.removed=true;
            if (const auto error=owner_->sync(row.parent.get()); error!=FileError::none) { return {error}; }
            if (row.fd.get()>=0 && owner_->io_->close(row.fd.release())!=0) { return {FileError::io}; }
        }
        return {};
    }
    static bool admitted(FileWork work) { return !work.admitted || work.admitted(work.context); }
    const RecordReservationInventory& inventory() const noexcept override { return inventory_; }
    FileResult prepare_records(std::uint64_t floor,FileWork work) {
        if(!records_){return {FileError::unsupported};}
        if(failure!=FileError::none){return {failure};}
        if(!owner_->node_id(owner_->root_.get(),inventory_.root)||
            !owner_->node_id(owner_->lock_.get(),inventory_.owner_lock)){return fail(FileError::io);}
        if(!admitted(work)){return fail(FileError::cancelled);}
        if(const auto error=owner_->sync(owner_->lock_.get());error!=FileError::none){return fail(error);}
        inventory_.records.reserve(rows.size());std::set<std::pair<std::uint64_t,std::uint64_t>> synced;
        for(const auto& row:rows){
            if(!admitted(work)){return fail(FileError::cancelled);}
            if(const auto error=check(row);error!=FileError::none){return fail(error);}
            FileNodeId parent;if(!owner_->node_id(row.parent.get(),parent)){return fail(FileError::io);}
            inventory_.records.push_back({row.path,row.bytes,parent,row.identity});
            if(const auto error=owner_->sync(row.fd.get());error!=FileError::none){return fail(error);}
            if(const auto error=check(row);error!=FileError::none){return fail(error);}
        }
        for(const auto& row:rows){
            std::string_view prefix=row.path;const auto leaf=prefix.rfind('/');prefix=leaf==prefix.npos?std::string_view{}:prefix.substr(0,leaf);
            while(true){
                if(!admitted(work)){return fail(FileError::cancelled);}
                auto directory=owner_->directory(prefix);if(directory.error!=FileError::none){return fail(directory.error);}
                FileNodeId parent;if(!owner_->node_id(directory.fd.get(),parent)){return fail(FileError::io);}
                if(synced.emplace(parent.device,parent.inode).second){
                    if(const auto error=owner_->sync(directory.fd.get());error!=FileError::none){return fail(error);}
                }
                if(prefix.empty()){break;}
                const auto slash=prefix.rfind('/');prefix=slash==prefix.npos?std::string_view{}:prefix.substr(0,slash);
            }
        }
        const auto remaining=owner_->space();if(!remaining.ok()){return fail(remaining.error);}
        if(remaining.available_bytes<floor){return fail(FileError::no_space);}
        if(!admitted(work)){return fail(FileError::cancelled);}
        for(const auto& row:rows){if(const auto error=check(row);error!=FileError::none){return fail(error);}}
        return {};
    }
    FileResult write_record(std::string_view path,std::span<const char> bytes,FileWork work) override {
        if(!records_){return {FileError::unsupported};}
        if(failure!=FileError::none){return {failure};}
        const auto found=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.path==path;});
        if(found==rows.end()){return {FileError::invalid_path};}
        if(found->sealed){return {FileError::exists};}
        if(bytes.empty()||bytes.size()>found->bytes||bytes.size()>reserved_record_bytes_limit){return {FileError::limit};}
        if(const auto written=append(path,bytes,work);!written.ok()){return written;}
        bool truncated=false;
        for(unsigned i=0;i<interrupted_limit;++i){
            if(!admitted(work)){return fail(FileError::cancelled);}
            if(const auto error=check(*found);error!=FileError::none){return fail(error);}
            if(owner_->io_->truncate(found->fd.get(),found->offset)==0){truncated=true;break;}
            if(errno!=EINTR){return fail(system_error());}
        }
        if(!truncated){return fail(FileError::io);}
        found->bytes=found->offset;
        if(const auto error=check(*found);error!=FileError::none){return fail(error);}
        if(!admitted(work)){return fail(FileError::cancelled);}
        if(const auto error=owner_->sync(found->fd.get());error!=FileError::none){return fail(error);}
        if(owner_->io_->close(found->fd.release())!=0){return fail(FileError::io);}
        if(!admitted(work)){return fail(FileError::cancelled);}
        if(const auto error=check(*found);error!=FileError::none){return fail(error);}
        if(const auto error=owner_->sync(found->parent.get());error!=FileError::none){return fail(error);}
        if(!admitted(work)){return fail(FileError::cancelled);}
        if(const auto error=check(*found);error!=FileError::none){return fail(error);}
        found->sealed=true;return {};
    }
    FileError untouched(Row& row,FileWork work) {
        static constexpr std::array<char,reserved_chunk_bytes> zero_chunk{};
        std::array<char,reserved_chunk_bytes> buffer;
        std::uint64_t left=row.bytes;unsigned interrupted=0;
        while(left){
            if(!admitted(work)){return FileError::cancelled;}
            const auto wanted=static_cast<std::size_t>(std::min<std::uint64_t>(left,buffer.size()));
            const auto count=owner_->io_->read(row.fd.get(),buffer.data(),wanted);
            if(count<0&&errno==EINTR&&++interrupted<interrupted_limit){continue;}
            if(count<0){return system_error();}
            if(count==0||static_cast<std::size_t>(count)>wanted){return FileError::io;}
            if(std::memcmp(buffer.data(),zero_chunk.data(),static_cast<std::size_t>(count))!=0){return FileError::unsafe;}
            left-=static_cast<std::uint64_t>(count);interrupted=0;
        }
        if(::lseek(row.fd.get(),0,SEEK_SET)!=0){return FileError::io;}
        return check(row);
    }
    FileError check(const Row& row,bool check_size=true) {
        auto parent=owner_->parent(row.path);
        if (parent.error!=FileError::none) { return parent.error; }
        if (!same(parent.fd.get(),row.parent.get())) { return FileError::unsafe; }
        struct stat info{};
        if (::fstatat(parent.fd.get(),parent.leaf.c_str(),&info,AT_SYMLINK_NOFOLLOW)!=0 || !owner_->regular(info) ||
            (owner_->scope_ && !same_mount(*owner_->scope_, parent.fd.get(), parent.leaf.c_str(), AT_SYMLINK_NOFOLLOW))) {
            return FileError::unsafe;
        }
        if (info.st_size<0) { return FileError::io; }
        if (owner_->identity(info)!=row.identity ||
            (check_size && static_cast<std::uint64_t>(info.st_size)!=row.bytes)) { return FileError::unsafe; }
        return FileError::none;
    }
private:
    FileResult fail(FileError error) { if (error!=FileError::none) { failure=error; } return {error}; }
    std::unique_ptr<LinuxFiles> owner_;
    bool finished_{};
    bool can_discard_{};
    bool writable_{},records_{};
    RecordReservationInventory inventory_;
};

FileReservation LinuxFiles::reserve_new_files(std::span<const FileAllocation> allocations,std::uint64_t floor,FileWork work) {
    return allocate_files(allocations,floor,work,false);
}
FileReservation LinuxFiles::confirm_existing_files(std::span<const FileAllocation> allocations,std::uint64_t floor,FileWork work) {
    return allocate_files(allocations,floor,work,true);
}
FileRecordReservation LinuxFiles::finish_record_reservation(FileReservation allocated,std::uint64_t floor,FileWork work) {
    if(!allocated.files){return {{allocated.error},{}};}
    std::unique_ptr<Reservation> group(static_cast<Reservation*>(allocated.files.release()));
    auto error=allocated.error;if(error==FileError::none){error=group->prepare_records(floor,work).error;}
    return {{error},std::move(group)};
}
FileRecordReservation LinuxFiles::reserve_records(std::span<const FileAllocation> allocations,std::uint64_t floor,FileWork work) {
    return finish_record_reservation(allocate_files(allocations,floor,work,false,true),floor,work);
}
FileRecordReservation LinuxFiles::resume_unused_records(const RecordReservationInventory& expected,std::uint64_t floor,FileWork work) {
    if(expected.records.empty()||expected.records.size()>reserved_file_limit){return {{FileError::limit},{}};}
    std::vector<FileAllocation> allocations;allocations.reserve(expected.records.size());
    for(const auto& row:expected.records){
        if(!path_valid(row.path)){return {{FileError::invalid_path},{}};}
        if(!row.capacity_bytes||row.capacity_bytes>reserved_record_bytes_limit){return {{FileError::limit},{}};}
        allocations.push_back({row.path,row.capacity_bytes});
    }
    return finish_record_reservation(allocate_files(allocations,floor,work,true,true,&expected),floor,work);
}
FileRecordReservation LinuxFiles::open_unused_records(const RecordReservationInventory& expected,std::uint64_t floor,FileWork work) {
    if(expected.records.empty()||expected.records.size()>reserved_file_limit){return {{FileError::limit},{}};}
    std::vector<FileAllocation> allocations;allocations.reserve(expected.records.size());
    for(const auto& row:expected.records){
        if(!path_valid(row.path)){return {{FileError::invalid_path},{}};}
        if(!row.capacity_bytes||row.capacity_bytes>reserved_record_bytes_limit){return {{FileError::limit},{}};}
        allocations.push_back({row.path,row.capacity_bytes});
    }
    return finish_record_reservation(allocate_files(allocations,floor,work,true,true,&expected,true),floor,work);
}
FileResult LinuxFiles::verify_unused_records(const RecordReservationInventory& expected,FileWork work) {
    if(expected.records.empty()||expected.records.size()>reserved_file_limit){return {FileError::limit};}
    std::vector<FileAllocation> allocations;allocations.reserve(expected.records.size());
    for(const auto& row:expected.records){
        if(!path_valid(row.path)){return {FileError::invalid_path};}
        if(!row.capacity_bytes||row.capacity_bytes>reserved_record_bytes_limit){return {FileError::limit};}
        allocations.push_back({row.path,row.capacity_bytes});
    }
    auto opened=allocate_files(allocations,0,work,true,true,&expected,true,true);
    if(!opened.ok()){return {opened.error};}
    if(!opened.files){return {FileError::unsupported};}
    auto* group=static_cast<Reservation*>(opened.files.get());
    for(auto& row:group->rows){
        if(!Reservation::admitted(work)){return {FileError::cancelled};}
        if(const auto error=group->check(row);error!=FileError::none){return {error};}
        if(io_->close(row.fd.release())!=0){return {FileError::io};}
        if(const auto error=group->check(row);error!=FileError::none){return {error};}
    }
    if(!Reservation::admitted(work)){return {FileError::cancelled};}
    return check_root();
}
FileResult LinuxFiles::verify_reserved_record(const RecordReservationInventory& inventory,std::string_view original,
    std::string_view actual,std::span<const char> bytes,FileWork work) {
    if(inventory.records.empty()||inventory.records.size()>reserved_file_limit||bytes.empty()||bytes.size()>reserved_record_bytes_limit){return {FileError::limit};}
    if(!path_valid(original)||!path_valid(actual)){return {FileError::invalid_path};}
    const auto row=std::find_if(inventory.records.begin(),inventory.records.end(),[&](const auto& value){return value.path==original;});
    if(row==inventory.records.end()){return {FileError::invalid_path};}
    if(std::count_if(inventory.records.begin(),inventory.records.end(),[&](const auto& value){return value.path==original;})!=1){return {FileError::invalid_path};}
    if(!row->capacity_bytes||row->capacity_bytes>reserved_record_bytes_limit||bytes.size()>row->capacity_bytes){return {FileError::limit};}
    if(!Reservation::admitted(work)){return {FileError::cancelled};}
    if(const auto result=check_root();!result.ok()){return result;}
    FileNodeId root,lock;
    if(!node_id(root_.get(),root)||!node_id(lock_.get(),lock)){return {FileError::io};}
    if(root!=inventory.root||lock!=inventory.owner_lock){return {FileError::unsafe};}
    auto p=parent(actual);if(p.error!=FileError::none){return {p.error};}FileNodeId parent_id;
    if(!node_id(p.fd.get(),parent_id)){return {FileError::io};}if(parent_id!=row->parent){return {FileError::unsafe};}
    Fd pin(::openat(p.fd.get(),p.leaf.c_str(),O_PATH|O_NOFOLLOW|O_CLOEXEC));
    if(pin.get()<0){return {system_error()};}if(!regular(pin.get())){return {FileError::unsafe};}
    const auto descriptor="/proc/self/fd/"+std::to_string(pin.get());Fd file(::open(descriptor.c_str(),O_RDONLY|O_NONBLOCK|O_CLOEXEC));
    if(file.get()<0){return {system_error()};}if(!regular(file.get())||!same(pin.get(),file.get())){return {FileError::unsafe};}
    struct stat before{};FileNodeId id;if(::fstat(file.get(),&before)!=0||!node_id(file.get(),id)){return {FileError::io};}
    if(id!=row->file||before.st_size<0||static_cast<std::uint64_t>(before.st_size)!=bytes.size()){return {FileError::unsafe};}
    std::array<char,reserved_chunk_bytes> buffer{};std::size_t offset=0;unsigned interrupted=0;
    while(offset<bytes.size()){
        if(!Reservation::admitted(work)){return {FileError::cancelled};}
        const auto wanted=std::min(bytes.size()-offset,buffer.size());const auto count=io_->read(file.get(),buffer.data(),wanted);
        if(count<0&&errno==EINTR&&++interrupted<interrupted_limit){continue;}
        if(count<0){return {system_error()};}if(count==0||static_cast<std::size_t>(count)>wanted){return {FileError::io};}
        if(!std::equal(buffer.begin(),buffer.begin()+count,bytes.begin()+static_cast<std::ptrdiff_t>(offset))){return {FileError::unsafe};}
        offset+=static_cast<std::size_t>(count);interrupted=0;
    }
    struct stat after{};auto current=parent(actual);if(current.error!=FileError::none){return {current.error};}
    Fd named(::openat(current.fd.get(),current.leaf.c_str(),O_PATH|O_NOFOLLOW|O_CLOEXEC));
    if(named.get()<0||!same(current.fd.get(),p.fd.get())||!regular(named.get())||!same(named.get(),file.get())){return {FileError::unsafe};}
    if(::fstat(file.get(),&after)!=0){return {FileError::io};}
    if(before.st_size!=after.st_size||before.st_mtim.tv_sec!=after.st_mtim.tv_sec||before.st_mtim.tv_nsec!=after.st_mtim.tv_nsec||
       before.st_ctim.tv_sec!=after.st_ctim.tv_sec||before.st_ctim.tv_nsec!=after.st_ctim.tv_nsec){return {FileError::unsafe};}
    if(io_->close(file.release())!=0){return {FileError::io};}
    if(!Reservation::admitted(work)){return {FileError::cancelled};}return check_root();
}
FileReservation LinuxFiles::allocate_files(std::span<const FileAllocation> allocations,std::uint64_t floor,FileWork work,
                                          bool existing,bool records,const RecordReservationInventory* expected,bool strict,bool read_only) {
    if((strict||read_only)&&(!existing||!records||!expected||(!strict&&read_only))){return {{FileError::unsafe},{}};}
    if (allocations.empty() || allocations.size()>reserved_file_limit) { return {{FileError::limit}, {}}; }
    std::set<std::string_view> names; std::uint64_t total=0;
    for (const auto& row:allocations) {
        if (!path_valid(row.path) || !names.insert(row.path).second) { return {{FileError::invalid_path}, {}}; }
        if (!row.bytes || row.bytes>reserved_bytes_limit-total || (records&&row.bytes>reserved_record_bytes_limit)) { return {{FileError::limit}, {}}; }
        total+=row.bytes;
    }
    if (!Reservation::admitted(work)) { return {{FileError::cancelled}, {}}; }
    if (const auto checked=check_root(); !checked.ok()) { return {{checked.error}, {}}; }
    if(expected){
        FileNodeId root,lock;
        if(!node_id(root_.get(),root)||!node_id(lock_.get(),lock)){return {{FileError::io},{}};}
        if(!records||!existing||expected->records.size()!=allocations.size()||expected->root!=root||expected->owner_lock!=lock){return {{FileError::unsafe},{}};}
    }
    Fd root_copy(::fcntl(root_.get(),F_DUPFD_CLOEXEC,0)),lock_copy(::fcntl(lock_.get(),F_DUPFD_CLOEXEC,0));
    if (root_copy.get()<0 || lock_copy.get()<0) { return {{system_error()}, {}}; }
    auto group=std::make_unique<Reservation>(std::make_unique<LinuxFiles>(path_,std::move(root_copy),std::move(lock_copy),io_,scope_),!existing,records);
    const auto fail=[&](FileError error)->FileReservation {
        group->failure=error; return {{error},std::move(group)};
    };
    for (const auto& allocation:allocations) {
        if (!Reservation::admitted(work)) { return fail(FileError::cancelled); }
        auto p=parent(allocation.path); if (p.error!=FileError::none) { return fail(p.error); }
        const auto* wanted=expected?&expected->records[group->rows.size()]:nullptr;
        if(wanted){
            FileNodeId parent_id;if(!node_id(p.fd.get(),parent_id)){return fail(FileError::io);}
            if(wanted->path!=allocation.path||wanted->capacity_bytes!=allocation.bytes||wanted->parent!=parent_id){return fail(FileError::unsafe);}
        }
        Fd fd;
        struct stat info{};
        if (existing) {
            Fd pin(::openat(p.fd.get(),p.leaf.c_str(),O_PATH|O_NOFOLLOW|O_CLOEXEC));
            if (pin.get()<0) { return fail(system_error()); }
            struct stat pinned_info{};
            if (::fstat(pin.get(),&pinned_info)!=0 || !regular(pinned_info) ||
                (scope_ && !same_mount(*scope_, pin.get()))) { return fail(FileError::unsafe); }
            const auto pinned="/proc/self/fd/"+std::to_string(pin.get());
            fd=Fd(::open(pinned.c_str(),(read_only?O_RDONLY:O_RDWR)|O_NONBLOCK|O_CLOEXEC));
            if (fd.get()<0 || ::fstat(fd.get(),&info)!=0 || !regular(info) || !same(info,pinned_info)) { return fail(FileError::unsafe); }
        } else {
            fd=Fd(io_->create_reserved(p.fd.get(),p.leaf.c_str()));
            if (fd.get()<0) { return fail(system_error()); }
            if (::fstat(fd.get(),&info)!=0 || !regular(info) ||
                (scope_ && !same_mount(*scope_, fd.get()))) { return fail(FileError::unsafe); }
        }
        if (existing && (info.st_size<0 || static_cast<std::uint64_t>(info.st_size)!=allocation.bytes)) { return fail(strict?FileError::unsafe:FileError::limit); }
        if(wanted&&wanted->file!=identity(info)){return fail(FileError::unsafe);}
        group->rows.push_back({allocation.path,std::move(p.leaf),std::move(p.fd),std::move(fd),
            identity(info),allocation.bytes,existing&&!records?allocation.bytes:0,false});
        auto& row=group->rows.back();
        if(wanted){if(const auto error=group->untouched(row,work);error!=FileError::none){return fail(error);}}
        if(strict){
            if (!Reservation::admitted(work)) { return fail(FileError::cancelled); }
            if(const auto checked=io_->verify_allocation(row.fd.get(),allocation.bytes);!checked.ok()){return fail(checked.error);}
        }else{
            bool allocated=false;
            for (unsigned attempt=0;attempt<interrupted_limit;++attempt) {
                if (!Reservation::admitted(work)) { return fail(FileError::cancelled); }
                if (io_->allocate(row.fd.get(),allocation.bytes)==0) { allocated=true; break; }
                if (errno!=EINTR) { return fail(system_error()); }
            }
            if (!allocated) { return fail(FileError::io); }
        }
        if (const auto error=group->check(row); error!=FileError::none) { return fail(error); }
    }
    if (!Reservation::admitted(work)) { return fail(FileError::cancelled); }
    const auto remaining=space();
    if (!remaining.ok()) { return fail(remaining.error); }
    if (remaining.available_bytes<floor) { return fail(FileError::no_space); }
    return {{},std::move(group)};
}
enum class LockMode { create_or_open, create, existing };
struct LockResult { Fd lock;FileError error{FileError::none}; };
LockResult acquire_owner_lock(int directory,LockMode mode) {
    Fd lock;
    if (mode!=LockMode::existing) {
        lock = Fd(::openat(directory, "owner.lock", O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
        if (lock.get()<0 && (mode==LockMode::create || errno!=EEXIST)) { return {{},system_error()}; }
    }
    if (lock.get() < 0) {
        Fd pin(::openat(directory, "owner.lock", O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (pin.get() < 0) { return {{}, system_error()}; }
        if (!regular(pin.get())) { return {{}, FileError::unsafe}; }
        const auto pinned_path = "/proc/self/fd/" + std::to_string(pin.get());
        lock = Fd(::open(pinned_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
        if (lock.get() < 0 || !same(lock.get(), pin.get())) { return {{}, FileError::unsafe}; }
    }
    if (!regular(lock.get())) { return {{}, FileError::unsafe}; }
    if (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) { return {{}, errno == EWOULDBLOCK ? FileError::locked : system_error()}; }
    return {std::move(lock),FileError::none};
}
DurableFilesOpen open_files(const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io, bool create_lock,
    std::optional<EmmcArchiveIdentity> scope = {}) {
    if (!root.is_absolute() || root != root.lexically_normal() || root == "/" || root.string().find('\0') != std::string::npos) {
        return {{}, FileError::invalid_path};
    }
    Fd directory = absolute_directory(root);
    if (directory.get() < 0) { return {{}, system_error()}; }
    if (!private_directory(directory.get()) || (scope && !same_mount(*scope, directory.get()))) {
        return {{}, FileError::unsafe};
    }
    auto owned=acquire_owner_lock(directory.get(),create_lock?LockMode::create_or_open:LockMode::existing);
    if (owned.error!=FileError::none) { return {{},owned.error}; }
    if (!io) { io = std::make_shared<LinuxFileIo>(); }
    auto result = std::make_unique<LinuxFiles>(root, std::move(directory), std::move(owned.lock), std::move(io), std::move(scope));
    if (auto checked = result->check_root(); !checked.ok()) { return {{}, checked.error}; }
    return {std::move(result), FileError::none};
}
FileRootOpen LinuxFiles::open_root(std::string_view name,FileRootMode mode) {
    if (!path_valid(name) || name.find('/')!=name.npos || (mode!=FileRootMode::create && mode!=FileRootMode::existing)) {
        return {{FileError::invalid_path},{}};
    }
    if (mode==FileRootMode::create) {
        const auto created=create_directory(name);if(!created.ok()) {return {{created.error},{}};}
    }
    auto p=parent(name);if(p.error!=FileError::none) {return {{p.error},{}};}
    Fd directory(::openat(p.fd.get(),p.leaf.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    if (directory.get()<0) {return {{system_error()},{}};}
    if (!private_directory(directory.get()) || (scope_ && !same_mount(*scope_, directory.get()))) {
        return {{FileError::unsafe},{}};
    }
    auto owned=acquire_owner_lock(directory.get(),mode==FileRootMode::create?LockMode::create:LockMode::existing);
    if (owned.error!=FileError::none) {return {{owned.error},{}};}
    auto child=std::make_unique<LinuxFiles>(path_/std::string(name),std::move(directory),std::move(owned.lock),io_,scope_);
    if (const auto checked=check_root();!checked.ok()) {return {{checked.error},{}};}
    if (const auto checked=child->check_root();!checked.ok()) {return {{checked.error},{}};}
    if (mode==FileRootMode::create) {
        // The bootstrap opener may just have created the container lock too.
        for (const auto fd:{child->lock_.get(),child->root_.get(),lock_.get(),root_.get()}) {
            if (const auto error=sync(fd);error!=FileError::none) {return {{error},{}};}
        }
    }
    if (const auto checked=check_root();!checked.ok()) {return {{checked.error},{}};}
    if (const auto checked=child->check_root();!checked.ok()) {return {{checked.error},{}};}
    return {{},std::move(child)};
}
}
DurableFilesOpen open_durable_files(const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io) {
    return open_files(root, std::move(io), true);
}
DurableFilesOpen open_existing_durable_files(const std::filesystem::path& root, std::shared_ptr<LinuxFileIo> io) {
    return open_files(root, std::move(io), false);
}
DurableFilesOpen open_emmc_archive_owner(const EmmcArchiveIdentity& scope, std::string_view owner) {
    if (!path_valid(owner) || owner.find('/') != owner.npos) { return {{}, FileError::invalid_path}; }
    return open_files(scope.mount() / owner, {}, false, scope);
}
}  // namespace sbk::edge::platform::linux
