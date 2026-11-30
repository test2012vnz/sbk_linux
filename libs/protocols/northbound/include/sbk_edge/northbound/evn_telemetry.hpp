#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sbk::edge::northbound {

inline constexpr std::size_t max_evn_sources = 300;

enum class EvnSourceRole { pcc, pv, pcs };

struct EvnPowerSource {
    domain::DeviceSnapshotBinding binding;
    EvnSourceRole role{};
    domain::PointKey power;
    bool invert_power{};
    const domain::DeviceSnapshot* snapshot{};
};

struct EvnScope {
    domain::RuntimeEpoch runtime_epoch;
    std::uint64_t site_revision{};
    auto operator<=>(const EvnScope&) const = default;
};

struct EvnCapture {
    EvnScope scope;
    std::uint64_t sequence{};
    domain::DeviceSnapshot::TimePoint captured_at;
    domain::DeviceSnapshot::Duration max_age;
    domain::DeviceSnapshot::Duration max_skew;
    bool operator==(const EvnCapture&) const = default;
};

[[nodiscard]] inline bool newer_evn_capture(const EvnCapture& item, const EvnCapture& previous) noexcept {
    if (item.captured_at < previous.captured_at) { return false; }
    if (item.scope.runtime_epoch != previous.scope.runtime_epoch) { return item.captured_at > previous.captured_at; }
    return item.scope.site_revision >= previous.scope.site_revision && item.sequence > previous.sequence;
}

struct EvnDayEnergy {
    EvnScope scope;
    std::chrono::year_month_day local_day;
    std::uint64_t generated_wh{};
    domain::DeviceSnapshot::TimePoint committed_at;
};

struct EvnExportPolicy {
    EvnScope scope;
    std::int32_t target_import_w{};
    bool setpoint_enabled{};
    bool control_ready{};
    domain::DeviceSnapshot::TimePoint observed_at;
};

enum class EvnMetric : std::size_t {
    active_out_kw, production_kw, previous_day_kwh, reactive_out_kvar,
    voltage_l1_v, voltage_l2_v, voltage_l3_v, current_l1_a, current_l2_a, current_l3_a,
    frequency_hz, power_factor, count
};

inline constexpr std::size_t evn_metric_count = static_cast<std::size_t>(EvnMetric::count);

struct EvnField {
    domain::PointQuality quality{domain::PointQuality::unknown};
    std::optional<float> value;
    std::optional<domain::DeviceSnapshot::TimePoint> oldest_sample_at, newest_sample_at;
    bool operator==(const EvnField&) const = default;
};

struct EvnProjection {
    EvnCapture capture;
    std::array<EvnField, evn_metric_count> fields;
    EvnField limit_applied_kw;
    bool enable_applied{};
    bool device_status_fault{};
    bool operator==(const EvnProjection&) const = default;
};

enum class EvnProjectionError { invalid_capture, invalid_source, duplicate_device, too_many_sources };

struct EvnProjectionResult {
    std::optional<EvnProjection> value;
    std::optional<EvnProjectionError> error;
};

// The owner captures these immutable inputs together and keeps them alive
// until the projection returns. Historical energy comes from a committed day.
[[nodiscard]] EvnProjectionResult project_evn_telemetry(EvnCapture, std::span<const EvnPowerSource>,
    std::optional<std::chrono::year_month_day> expected_previous_day = {},
    std::optional<EvnDayEnergy> day_energy = {}, std::optional<EvnExportPolicy> export_policy = {}) noexcept;

}  // namespace sbk::edge::northbound
