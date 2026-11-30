#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

namespace sbk::edge::domain {

enum class StorageDirection { charging, idle, discharging };
enum class StorageReadiness { unavailable, inactive, faulted, ready };

struct StoragePowerLimits {
    double charge_w;
    double discharge_w;
};

struct StorageMeasurement {
    StorageDirection direction;
    double active_power_w;
    double state_of_charge_percent;
    double state_of_health_percent;
    StoragePowerLimits effective_limits;
    DeviceSnapshot::TimePoint oldest_sample_at;
};

struct StorageFeedback {
    StorageReadiness readiness;
    std::optional<StorageMeasurement> measurement;
};

// Evaluates an EH12-compatible canonical snapshot. Readiness describes
// telemetry and configured capability, not authority to issue a command.
[[nodiscard]] StorageFeedback assess_eh12_storage_feedback(const DeviceSnapshot&, const DeviceSnapshotBinding& expected,
    StoragePowerLimits configured_limits, DeviceSnapshot::TimePoint now, DeviceSnapshot::Duration max_age) noexcept;

}  // namespace sbk::edge::domain
