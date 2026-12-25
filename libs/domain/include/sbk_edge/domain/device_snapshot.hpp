#pragma once

#include <sbk_edge/domain/runtime_identity.hpp>

#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace sbk::edge::domain {

enum class PointId : std::uint16_t {
#define SBK_EDGE_POINT(name, id, key, unit, max_instances) name = id,
#include <sbk_edge/domain/point_catalog.def>
#undef SBK_EDGE_POINT
};

struct PointDefinition {
    PointId id;
    std::string_view key;
    std::string_view unit;
    std::uint16_t max_instances;
};

[[nodiscard]] const PointDefinition* find_point_definition(PointId) noexcept;
[[nodiscard]] const PointDefinition* find_point_definition(std::string_view key) noexcept;

struct PointKey {
    PointId id{};
    std::uint16_t instance{};
    auto operator<=>(const PointKey&) const = default;
};

enum class PointQuality : std::uint8_t {
    unknown = 0, good = 1, stale = 2, communication_error = 3, configuration_error = 4,
    unsupported_profile = 5, invalid_value = 6, disabled = 7, unsupported_variant = 9
};
enum class SnapshotQuality { unavailable, good, partial };

struct PointReading {
    PointQuality quality{PointQuality::unknown};
    std::optional<double> value;
    std::optional<std::chrono::steady_clock::time_point> sampled_at;
};

struct PointSample {
    PointKey key;
    PointReading reading;
};

struct DeviceSnapshotBinding {
    RuntimeEpoch runtime_epoch;
    std::uint32_t device_id{};
    std::uint64_t config_revision{};
    std::uint64_t identity_generation{};

    [[nodiscard]] bool valid() const noexcept {
        return runtime_epoch.valid() && device_id != 0 && config_revision != 0 && identity_generation != 0;
    }
    auto operator<=>(const DeviceSnapshotBinding&) const = default;
};

struct DeviceSnapshotStamp {
    std::uint16_t schema_version{1};
    DeviceSnapshotBinding binding;
    std::uint64_t sequence{};
    auto operator<=>(const DeviceSnapshotStamp&) const = default;
};

enum class SnapshotError { invalid_stamp, invalid_time, capacity_exceeded, invalid_point, duplicate_point };

class DeviceSnapshot;
struct SnapshotBuildResult {
    std::shared_ptr<const DeviceSnapshot> snapshot;
    std::optional<SnapshotError> error;
};

class DeviceSnapshot final {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    using Duration = std::chrono::steady_clock::duration;

    DeviceSnapshot(const DeviceSnapshot&) = delete;
    DeviceSnapshot& operator=(const DeviceSnapshot&) = delete;

    [[nodiscard]] const DeviceSnapshotStamp& stamp() const noexcept { return stamp_; }
    [[nodiscard]] TimePoint received_at() const noexcept { return received_at_; }
    [[nodiscard]] std::size_t size() const noexcept { return samples_.size(); }
    [[nodiscard]] std::span<const PointSample> samples() const noexcept { return samples_; }
    // A missing key has no reading. An expired good sample has a stale reading
    // with its timestamp and without its old value.
    [[nodiscard]] std::optional<PointReading> read(PointKey, TimePoint now, Duration max_age) const noexcept;
    [[nodiscard]] SnapshotQuality quality(TimePoint now, Duration max_age) const noexcept;

private:
    DeviceSnapshot(DeviceSnapshotStamp, TimePoint, std::vector<PointSample>);

    const DeviceSnapshotStamp stamp_;
    const TimePoint received_at_;
    const std::vector<PointSample> samples_;

    friend SnapshotBuildResult build_device_snapshot(DeviceSnapshotStamp, TimePoint, TimePoint,
        std::vector<PointSample>, std::size_t);
};

[[nodiscard]] SnapshotBuildResult build_device_snapshot(DeviceSnapshotStamp, DeviceSnapshot::TimePoint received_at,
    DeviceSnapshot::TimePoint now, std::vector<PointSample>, std::size_t max_points);

}  // namespace sbk::edge::domain
