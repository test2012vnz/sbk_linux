#include <sbk_edge/domain/device_snapshot_slot.hpp>

#include <stdexcept>
#include <utility>

namespace sbk::edge::domain {

DeviceSnapshotSlot::DeviceSnapshotSlot(DeviceSnapshotBinding binding) : binding_(binding) {
    if (!binding_.valid()) { throw std::invalid_argument("invalid device snapshot binding"); }
}

SnapshotPublication DeviceSnapshotSlot::publish(std::shared_ptr<const DeviceSnapshot> snapshot) {
    if (!snapshot) { return SnapshotPublication::invalid_snapshot; }
    std::shared_ptr<const DeviceSnapshot> retired;
    {
        const std::lock_guard lock(mutex_);
        if (snapshot->stamp().binding != binding_) { return SnapshotPublication::binding_mismatch; }
        if (current_ && snapshot->stamp().sequence <= current_->stamp().sequence) {
            return SnapshotPublication::stale_sequence;
        }
        if (current_ && snapshot->received_at() < current_->received_at()) { return SnapshotPublication::time_regression; }
        retired = std::exchange(current_, std::move(snapshot));
    }
    return SnapshotPublication::published;
}

std::shared_ptr<const DeviceSnapshot> DeviceSnapshotSlot::acquire(const DeviceSnapshotBinding& expected) const {
    const std::lock_guard lock(mutex_);
    return expected == binding_ ? current_ : nullptr;
}

bool DeviceSnapshotSlot::rebind(const DeviceSnapshotBinding& expected, DeviceSnapshotBinding replacement) {
    if (!replacement.valid() || replacement.device_id != expected.device_id || replacement == expected) { return false; }
    if (replacement.runtime_epoch == expected.runtime_epoch &&
        (replacement.config_revision < expected.config_revision || replacement.identity_generation < expected.identity_generation)) {
        return false;
    }
    std::shared_ptr<const DeviceSnapshot> retired;
    {
        const std::lock_guard lock(mutex_);
        if (expected != binding_) { return false; }
        binding_ = replacement;
        retired = std::move(current_);
    }
    return true;
}

}  // namespace sbk::edge::domain
