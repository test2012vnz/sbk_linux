#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <memory>
#include <mutex>

namespace sbk::edge::domain {

enum class SnapshotPublication { published, invalid_snapshot, binding_mismatch, stale_sequence, time_regression };

// Owned by the trusted device/config owner. Publishers can only supply data
// for the active binding. Rebinding retires the current immutable snapshot.
class DeviceSnapshotSlot final {
public:
    explicit DeviceSnapshotSlot(DeviceSnapshotBinding);

    [[nodiscard]] SnapshotPublication publish(std::shared_ptr<const DeviceSnapshot>);
    [[nodiscard]] std::shared_ptr<const DeviceSnapshot> acquire(const DeviceSnapshotBinding& expected) const;
    [[nodiscard]] bool rebind(const DeviceSnapshotBinding& expected, DeviceSnapshotBinding replacement);

private:
    mutable std::mutex mutex_;
    DeviceSnapshotBinding binding_;
    std::shared_ptr<const DeviceSnapshot> current_;
};

}  // namespace sbk::edge::domain
