#include <sbk_edge/domain/storage_feedback.hpp>

#include <algorithm>
#include <cmath>

namespace sbk::edge::domain {

StorageFeedback assess_eh12_storage_feedback(const DeviceSnapshot& snapshot, const DeviceSnapshotBinding& expected,
    StoragePowerLimits configured_limits, DeviceSnapshot::TimePoint now, DeviceSnapshot::Duration max_age) noexcept {
    if (snapshot.stamp().binding != expected) { return {StorageReadiness::unavailable, {}}; }

    auto oldest_sample_at = now;
    const auto read = [&](PointId id) -> std::optional<double> {
        const auto sample = snapshot.read({id}, now, max_age);
        if (!sample || sample->quality != PointQuality::good || !sample->value || !sample->sampled_at) { return std::nullopt; }
        oldest_sample_at = std::min(oldest_sample_at, *sample->sampled_at);
        return sample->value;
    };
    const auto fault = read(PointId::battery_fault);
    if (fault == 1.0) { return {StorageReadiness::faulted, {}}; }
    if (fault != 0.0 || !std::isfinite(configured_limits.charge_w) || !std::isfinite(configured_limits.discharge_w) ||
        configured_limits.charge_w < 0.0 || configured_limits.discharge_w < 0.0) {
        return {StorageReadiness::unavailable, {}};
    }

    const auto state = read(PointId::battery_operating_state);
    const auto charge = read(PointId::battery_charge_power_limit);
    const auto discharge = read(PointId::battery_discharge_power_limit);
    const auto power = read(PointId::battery_active_power);
    const auto soc = read(PointId::battery_state_of_charge);
    const auto soh = read(PointId::battery_state_of_health);
    if (!state || *state < 0.0 || *state > 5.0 || std::trunc(*state) != *state || !charge || *charge < 0.0 ||
        !discharge || *discharge < 0.0 || !power || !soc || *soc < 0.0 || *soc > 100.0 || !soh || *soh < 0.0 || *soh > 100.0) {
        return {StorageReadiness::unavailable, {}};
    }

    const auto direction = *power == 0.0 ? StorageDirection::idle :
        (*power < 0.0 ? StorageDirection::charging : StorageDirection::discharging);
    const StoragePowerLimits effective_limits{std::min(*charge, configured_limits.charge_w),
        std::min(*discharge, configured_limits.discharge_w)};
    return {*state >= 2.0 ? StorageReadiness::ready : StorageReadiness::inactive,
        StorageMeasurement{direction, *power, *soc, *soh, effective_limits, oldest_sample_at}};
}

}  // namespace sbk::edge::domain
