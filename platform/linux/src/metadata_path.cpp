#include <sbk_edge/platform/linux/metadata_path.hpp>

#include <cerrno>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
int open_walk(const std::filesystem::path& path, int flags, int directory) {
    constexpr int common = O_PATH | O_CLOEXEC | O_NOFOLLOW;
    auto current = path.is_absolute() ? ::open("/", common | O_DIRECTORY) :
        ::openat(directory, ".", common | O_DIRECTORY);
    if (current < 0) { return -1; }
    const auto relative = path.relative_path();
    if (relative.empty()) { return current; } // The validated absolute root.
    for (auto part = relative.begin(); part != relative.end();) {
        const auto name = *part++;
        const auto next = ::openat(current, name.c_str(), common | (part == relative.end() ? flags : O_DIRECTORY));
        const auto result = errno;
        (void)::close(current);
        if (next < 0) { errno = result; return -1; }
        current = next;
    }
    struct stat info{};
    if (::fstat(current, &info) == 0 && !S_ISLNK(info.st_mode)) { return current; }
    (void)::close(current);
    errno = ELOOP;
    return -1;
}
}  // namespace

int open_metadata_path(const std::filesystem::path& path, int flags, int directory) {
    if (path.empty() || path.native().size() >= 4096 || path.native().find('\0') != std::string::npos ||
        (path != "/" && !path.has_filename()) || path.lexically_normal() != path ||
        (flags != 0 && flags != O_DIRECTORY)) {
        errno = EINVAL;
        return -1;
    }
    for (const auto& part : path.relative_path()) {
        if (part == "." || part == "..") { errno = EINVAL; return -1; }
    }
    open_how how{};
    how.flags = static_cast<decltype(how.flags)>(flags | O_PATH | O_CLOEXEC);
    how.resolve = RESOLVE_NO_SYMLINKS;
    const auto fd = static_cast<int>(::syscall(SYS_openat2, directory, path.c_str(), &how, sizeof(how)));
    if (fd >= 0 || errno != ENOSYS) { return fd; }
    // QEMU linux-user can lack openat2. The walk uses the already-open parent
    // for each lookup and rejects both intermediate and final symlinks.
    return open_walk(path, flags, directory);
}

}  // namespace sbk::edge::platform::linux
