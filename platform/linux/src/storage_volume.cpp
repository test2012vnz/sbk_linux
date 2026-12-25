#include <sbk_edge/platform/linux/storage_volume.hpp>

#include <fcntl.h>
#include <linux/magic.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
namespace {

bool mount_info(const std::filesystem::path& path, struct statx& metadata) {
    constexpr auto mask = STATX_TYPE | STATX_MODE | STATX_UID | STATX_MNT_ID;
    return ::statx(AT_FDCWD, path.c_str(), AT_SYMLINK_NOFOLLOW, mask, &metadata) == 0 &&
        (metadata.stx_mask & mask) == mask && S_ISDIR(metadata.stx_mode);
}

}  // namespace

MountedStore::MountedStore(VolumeLocation location, std::string_view directory)
    : volume_(std::move(location)), directory_(volume_.mount / directory) {
    if (!volume_.mount.is_absolute() || volume_.mount == "/" || !volume_.device.is_absolute() ||
        directory.empty() || directory == "." || directory == ".." || directory.find('/') != directory.npos ||
        directory.find('\0') != directory.npos || volume_.mount.native().find('\0') != std::string::npos ||
        volume_.device.native().find('\0') != std::string::npos) {
        throw std::invalid_argument("storage volume location");
    }
}

std::optional<MountedStore::Location> MountedStore::locate() const noexcept {
    try {
        std::error_code error;
        if (std::filesystem::canonical(directory_, error) != directory_ || error) { return {}; }
        struct stat device{};
        struct statx mount{}, parent{}, directory{};
        struct statfs fs{};
        if (::stat(volume_.device.c_str(), &device) != 0 || !S_ISBLK(device.st_mode) ||
            !mount_info(volume_.mount, mount) || !mount_info(volume_.mount.parent_path(), parent) ||
            !mount_info(directory_, directory) || directory.stx_uid != ::geteuid() ||
            (directory.stx_mode & 0777) != 0700 || mount.stx_mnt_id == parent.stx_mnt_id ||
            mount.stx_mnt_id != directory.stx_mnt_id ||
            mount.stx_dev_major != major(device.st_rdev) || mount.stx_dev_minor != minor(device.st_rdev) ||
            ::statfs(directory_.c_str(), &fs) != 0 || fs.f_type != EXT4_SUPER_MAGIC || (fs.f_flags & ST_RDONLY) != 0) {
            return {};
        }
        return Location{directory_, mount.stx_mnt_id, device.st_rdev};
    } catch (...) {
        return {};
    }
}

bool MountedStore::matches(const Location& expected) const noexcept {
    const auto current = locate();
    return current && current->mount_id == expected.mount_id && current->device == expected.device;
}

}  // namespace sbk::edge::platform::linux
