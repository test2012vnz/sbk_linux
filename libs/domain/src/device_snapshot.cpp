#include <sbk_edge/domain/device_snapshot.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace sbk::edge::domain {
namespace {
using TimePoint = DeviceSnapshot::TimePoint;
using Duration = DeviceSnapshot::Duration;

constexpr std::array catalog{
#define SBK_EDGE_POINT(name, id, key, unit, max_instances) PointDefinition{PointId::name, key, unit, max_instances},
#include <sbk_edge/domain/point_catalog.def>
#undef SBK_EDGE_POINT
};

constexpr bool catalog_is_valid() {
    for (std::size_t index = 0; index < catalog.size(); ++index) {
        const auto& item = catalog[index];
        const auto bits = static_cast<std::uint16_t>(item.id);
        const auto field = bits & 0x00ffU;
        const bool repeating = (bits & 0x4000U) != 0;
        if ((bits & 0x8000U) != 0 || repeating != (item.max_instances > 0) || (repeating ? field > 0x1fU : field == 0) ||
            item.key.empty() || item.unit.empty() || (index > 0 && catalog[index - 1].id >= item.id)) {
            return false;
        }
        for (std::size_t prior = 0; prior < index; ++prior) {
            if (catalog[prior].key == item.key) { return false; }
        }
    }
    return true;
}
static_assert(catalog_is_valid());

bool valid_reading(const PointReading& reading) noexcept {
    switch (reading.quality) {
        case PointQuality::good: return reading.value && std::isfinite(*reading.value) && reading.sampled_at;
        case PointQuality::unknown:
        case PointQuality::stale:
        case PointQuality::communication_error:
        case PointQuality::configuration_error:
        case PointQuality::unsupported_profile:
        case PointQuality::invalid_value:
        case PointQuality::disabled:
        case PointQuality::unsupported_variant: return !reading.value;
    }
    return false;
}

bool fresh(const PointReading& reading, TimePoint now, Duration max_age) noexcept {
    return reading.sampled_at && max_age > Duration::zero() && now >= *reading.sampled_at &&
        now - *reading.sampled_at <= max_age;
}
}  // namespace

const PointDefinition* find_point_definition(PointId id) noexcept {
    const auto found = std::ranges::lower_bound(catalog, id, {}, &PointDefinition::id);
    return found != catalog.end() && found->id == id ? &*found : nullptr;
}

const PointDefinition* find_point_definition(std::string_view key) noexcept {
    const auto found = std::ranges::find(catalog, key, &PointDefinition::key);
    return found == catalog.end() ? nullptr : &*found;
}

DeviceSnapshot::DeviceSnapshot(DeviceSnapshotStamp stamp, TimePoint received_at, std::vector<PointSample> samples)
    : stamp_(stamp), received_at_(received_at), samples_(std::move(samples)) {}

std::optional<PointReading> DeviceSnapshot::read(PointKey key, TimePoint now, Duration max_age) const noexcept {
    const auto found = std::ranges::lower_bound(samples_, key, {}, &PointSample::key);
    if (found == samples_.end() || found->key != key) { return std::nullopt; }
    const auto& sample = found->reading;
    if (sample.quality == PointQuality::good && (now < received_at_ || !fresh(sample, now, max_age))) {
        return PointReading{PointQuality::stale, std::nullopt, sample.sampled_at};
    }
    return sample;
}

SnapshotQuality DeviceSnapshot::quality(TimePoint now, Duration max_age) const noexcept {
    if (now < received_at_) { return SnapshotQuality::unavailable; }
    const auto available = std::ranges::count_if(samples_, [&](const PointSample& sample) {
        return sample.reading.quality == PointQuality::good && fresh(sample.reading, now, max_age);
    });
    if (available == 0) { return SnapshotQuality::unavailable; }
    return static_cast<std::size_t>(available) == samples_.size() ? SnapshotQuality::good : SnapshotQuality::partial;
}

SnapshotBuildResult build_device_snapshot(DeviceSnapshotStamp stamp, TimePoint received_at, TimePoint now,
    std::vector<PointSample> samples, std::size_t max_points) {
    if (stamp.schema_version != 1 || !stamp.binding.valid() || stamp.sequence == 0) {
        return {nullptr, SnapshotError::invalid_stamp};
    }
    if (received_at < TimePoint{} || received_at > now) { return {nullptr, SnapshotError::invalid_time}; }
    if (samples.size() > max_points) { return {nullptr, SnapshotError::capacity_exceeded}; }
    for (const auto& sample : samples) {
        const auto* definition = find_point_definition(sample.key.id);
        if (!definition || (definition->max_instances == 0 ? sample.key.instance != 0 :
            sample.key.instance == 0 || sample.key.instance > definition->max_instances) || !valid_reading(sample.reading)) {
            return {nullptr, SnapshotError::invalid_point};
        }
        const auto& time = sample.reading.sampled_at;
        if (time && (*time < TimePoint{} || *time > received_at)) { return {nullptr, SnapshotError::invalid_time}; }
    }
    std::ranges::sort(samples, {}, &PointSample::key);
    if (std::ranges::adjacent_find(samples, {}, &PointSample::key) != samples.end()) {
        return {nullptr, SnapshotError::duplicate_point};
    }
    return {std::shared_ptr<const DeviceSnapshot>(new DeviceSnapshot(stamp, received_at, std::move(samples))), {}};
}

}  // namespace sbk::edge::domain
