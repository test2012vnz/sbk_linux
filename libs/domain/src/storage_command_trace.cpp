#include <sbk_edge/domain/storage_command_trace.hpp>

#include <cmath>

namespace sbk::edge::domain {
namespace {
using TimePoint = DeviceSnapshot::TimePoint;
using Duration = DeviceSnapshot::Duration;
using Progress = StorageCommandProgress;

bool within_limits(std::int32_t target_w, const StoragePowerLimits& limits) noexcept {
    const auto target = static_cast<double>(target_w);
    return target >= -limits.charge_w && target <= limits.discharge_w;
}
}  // namespace

StorageCommandTrace::StorageCommandTrace(StorageCommandRequest request, StoragePowerLimits limits, Duration max_age,
    std::uint64_t sequence, TimePoint now) noexcept
    : request_(request), configured_limits_(limits), max_age_(max_age), initial_sequence_(sequence), last_step_at_(now) {}

std::optional<StorageCommandTrace> StorageCommandTrace::accept(StorageCommandRequest request, const DeviceSnapshot& initial,
    StoragePowerLimits limits, TimePoint now, Duration max_age) noexcept {
    if (request.owner.generation == 0 || request.command_id == 0 || request.deadline <= now || request.deadline == TimePoint::max() ||
        !std::isfinite(request.effect_tolerance_w) || request.effect_tolerance_w < 0.0) {
        return std::nullopt;
    }
    const auto feedback = assess_eh12_storage_feedback(initial, request.owner.binding, limits, now, max_age);
    if (feedback.readiness != StorageReadiness::ready || !feedback.measurement ||
        !within_limits(request.target_w, feedback.measurement->effective_limits)) { return std::nullopt; }
    return StorageCommandTrace(request, limits, max_age, initial.stamp().sequence, now);
}

bool StorageCommandTrace::active_at(const StorageCommandOwner& current, TimePoint now) noexcept {
    if (progress_ == Progress::effect_observed || progress_ == Progress::expired || progress_ == Progress::cancelled) { return false; }
    if (current != request_.owner) {
        progress_ = Progress::cancelled;
        return false;
    }
    if (now >= request_.deadline) {
        progress_ = Progress::expired;
        return false;
    }
    return now >= last_step_at_;
}

void StorageCommandTrace::refresh(const StorageCommandOwner& current, TimePoint now) noexcept {
    (void)active_at(current, now);
}

bool StorageCommandTrace::mark_dispatched(const StorageCommandOwner& current, TimePoint now) noexcept {
    if (!active_at(current, now) || progress_ != Progress::accepted) { return false; }
    last_step_at_ = now;
    progress_ = Progress::dispatched;
    return true;
}

bool StorageCommandTrace::verify_readback(const StorageCommandOwner& current, StorageCommandReadback readback, TimePoint now) noexcept {
    if (!active_at(current, now) || progress_ != Progress::dispatched || readback.command_id != request_.command_id ||
        readback.target_w != request_.target_w || readback.observed_at < last_step_at_ || readback.observed_at > now ||
        now - readback.observed_at > max_age_) { return false; }
    last_step_at_ = now;
    readback_at_ = readback.observed_at;
    progress_ = Progress::readback_verified;
    return true;
}

bool StorageCommandTrace::observe_effect(const StorageCommandOwner& current, const DeviceSnapshot& snapshot, TimePoint now) noexcept {
    if (!active_at(current, now) || progress_ != Progress::readback_verified || snapshot.stamp().sequence <= initial_sequence_) {
        return false;
    }
    const auto feedback = assess_eh12_storage_feedback(snapshot, current.binding, configured_limits_, now, max_age_);
    if (feedback.readiness != StorageReadiness::ready || !feedback.measurement) { return false; }
    const auto& measurement = *feedback.measurement;
    const auto target = static_cast<double>(request_.target_w);
    if (measurement.oldest_sample_at <= readback_at_ || !within_limits(request_.target_w, measurement.effective_limits) ||
        (target > 0.0 && measurement.direction != StorageDirection::discharging) ||
        (target < 0.0 && measurement.direction != StorageDirection::charging) ||
        std::abs(measurement.active_power_w - target) > request_.effect_tolerance_w) { return false; }
    last_step_at_ = now;
    effect_ = StorageObservedEffect{snapshot.stamp(), measurement.oldest_sample_at, now};
    progress_ = Progress::effect_observed;
    return true;
}

}  // namespace sbk::edge::domain
