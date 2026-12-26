#include "nb02_fake_storage_volume.hpp"

#include <sbk_edge/platform/linux/storage_volume.hpp>

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace {

std::atomic<bool> available{true};
std::atomic<std::uint64_t> mount_id{1};
std::mutex redirect_mutex;
std::optional<std::filesystem::path> redirected;

}  // namespace

namespace nb02_fake_volume {

void reset() {
    available = true;
    mount_id = 1;
    const std::lock_guard lock(redirect_mutex);
    redirected.reset();
}
void set_available(bool value) { available = value; }
void set_mount_id(std::uint64_t value) { mount_id = value; }
void redirect(std::optional<std::filesystem::path> directory) {
    const std::lock_guard lock(redirect_mutex);
    redirected = std::move(directory);
}

}  // namespace nb02_fake_volume

namespace sbk::edge::platform::linux {

MountedStore::MountedStore(VolumeLocation location, std::string_view directory)
    : volume_(std::move(location)), directory_(volume_.mount / directory) {
    if (!volume_.mount.is_absolute() || directory.empty()) { throw std::invalid_argument("storage volume location"); }
}

std::optional<MountedStore::Location> MountedStore::locate() const noexcept {
    if (!available) { return {}; }
    std::filesystem::path where = directory_;
    {
        const std::lock_guard lock(redirect_mutex);
        if (redirected) { where = *redirected; }
    }
    std::error_code error;
    if (!std::filesystem::is_directory(where, error)) { return {}; }
    return Location{where, mount_id.load(), 0};
}

bool MountedStore::matches(const Location& expected) const noexcept {
    const auto current = locate();
    return current && current->mount_id == expected.mount_id && current->device == expected.device;
}

}  // namespace sbk::edge::platform::linux
