#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <sys/types.h>

namespace sbk::edge::platform::linux {

struct VolumeLocation {
    std::filesystem::path mount;
    std::filesystem::path device;
};

// The deployment owns mount and directory creation. Only a private directory on
// the exact mounted block device is eligible. A mount ID also fences reattachment.
class MountedStore {
public:
    MountedStore(VolumeLocation, std::string_view directory);
    struct Location {
        std::filesystem::path directory;
        std::uint64_t mount_id{};
        dev_t device{};
    };
    [[nodiscard]] std::optional<Location> locate() const noexcept;
    [[nodiscard]] bool matches(const Location&) const noexcept;

private:
    VolumeLocation volume_;
    std::filesystem::path directory_;
};

}  // namespace sbk::edge::platform::linux
