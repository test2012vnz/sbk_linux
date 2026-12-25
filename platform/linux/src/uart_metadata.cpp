#include "uart_metadata.hpp"
#include <sbk_edge/platform/linux/metadata_path.hpp>

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
namespace {
using domain::ResourceErrorCode;

bool physical_sysfs_directory(const MetadataFd& fd, const std::filesystem::path& sys_root) {
    std::error_code error;
    const auto path = std::filesystem::read_symlink("/proc/self/fd/" + std::to_string(fd.get()), error);
    if (error) { return false; }
    const auto relative = path.lexically_relative(sys_root / "devices");
    return !relative.empty() && !relative.is_absolute() && *relative.begin() != "." &&
        *relative.begin() != ".." && *relative.begin() != "virtual";
}

bool sysfs_dev_matches(const MetadataFd& tty, dev_t device) {
    const MetadataFd attribute(::openat(tty.get(), "dev", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat info{};
    if (attribute.get() < 0 || ::fstat(attribute.get(), &info) != 0 || !S_ISREG(info.st_mode)) { return false; }
    std::array<char, 64> data{};
    const auto count = ::read(attribute.get(), data.data(), data.size());
    const auto expected = std::to_string(major(device)) + ":" + std::to_string(minor(device)) + "\n";
    return count > 0 && std::string_view(data.data(), static_cast<std::size_t>(count)) == expected;
}
}  // namespace

MetadataFd::~MetadataFd() { if (fd_ >= 0) { (void)::close(fd_); } }
MetadataFd::MetadataFd(MetadataFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

UartMetadataResult read_uart_metadata(const std::filesystem::path& path, const ResourceOperation& operation,
                                     const std::filesystem::path& sys_root) {
    if (const auto interrupted = operation.interruption()) { return {{}, *interrupted}; }
    if (path.parent_path() != "/dev" || path.lexically_normal() != path || !path.has_filename()) { return {}; }
    MetadataFd node(open_metadata_path(path));
    if (node.get() < 0) {
        return {{}, errno == ENOENT ? ResourceErrorCode::resource_not_found : ResourceErrorCode::resource_unavailable};
    }
    struct stat node_info{}, tty_info{}, parent_info{};
    if (::fstat(node.get(), &node_info) != 0 || !S_ISCHR(node_info.st_mode)) { return {}; }
    const auto tty_path = sys_root / "class/tty" / path.filename();
    MetadataFd tty(::open(tty_path.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
    MetadataFd parent(tty.get() < 0 ? -1 : ::openat(tty.get(), "device", O_PATH | O_DIRECTORY | O_CLOEXEC));
    if (parent.get() < 0 || ::fstat(tty.get(), &tty_info) != 0 || ::fstat(parent.get(), &parent_info) != 0 ||
        !physical_sysfs_directory(tty, sys_root) || !physical_sysfs_directory(parent, sys_root) ||
        !sysfs_dev_matches(tty, node_info.st_rdev)) { return {}; }
    if (const auto interrupted = operation.interruption()) { return {{}, *interrupted}; }
    return {UartMetadata{std::move(node), std::move(tty), std::move(parent),
        {node_info.st_dev, node_info.st_ino, node_info.st_rdev, parent_info.st_dev, parent_info.st_ino},
        tty_info.st_dev, tty_info.st_ino}};
}

bool same_uart_metadata(const UartMetadata& original, const UartMetadata& current) noexcept {
    return original.identity == current.identity && original.tty_device == current.tty_device &&
        original.tty_inode == current.tty_inode;
}

}  // namespace sbk::edge::platform::linux
