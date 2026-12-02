#pragma once
#include <sbk_edge/northbound/evn_telemetry.hpp>
#include <cmath>

namespace sbk::edge::northbound {
struct TelemetryHealth { bool fresh{}, good{}; };
// PCC power is the initial health scope. Other required metrics can be supplied
// explicitly; an empty span selects PCC, unknown metric IDs fail closed.
[[nodiscard]] inline TelemetryHealth telemetry_health(const EvnProjection* sample,
    domain::DeviceSnapshot::TimePoint now,
    std::span<const EvnMetric> required = std::span<const EvnMetric>{}) noexcept {
    constexpr std::array defaults{EvnMetric::active_out_kw};
    if (required.empty()) { required = defaults; }
    if (!sample || now < domain::DeviceSnapshot::TimePoint{} || sample->capture.captured_at < domain::DeviceSnapshot::TimePoint{} ||
        sample->capture.sequence == 0 || sample->capture.max_age <= domain::DeviceSnapshot::Duration::zero() ||
        sample->capture.max_skew < domain::DeviceSnapshot::Duration::zero() || now < sample->capture.captured_at) { return {}; }
    const bool fresh = now - sample->capture.captured_at <= sample->capture.max_age;
    if (!fresh) { return {}; }
    for (const auto metric : required) {
        const auto index = static_cast<std::size_t>(metric);
        if (index >= sample->fields.size()) { return {true, false}; }
        const auto& field = sample->fields[index];
        if (field.quality != domain::PointQuality::good || !field.value || !std::isfinite(*field.value) ||
            !field.oldest_sample_at || !field.newest_sample_at || *field.oldest_sample_at > *field.newest_sample_at ||
            *field.oldest_sample_at < domain::DeviceSnapshot::TimePoint{} ||
            *field.newest_sample_at > sample->capture.captured_at || now - *field.oldest_sample_at > sample->capture.max_age ||
            *field.newest_sample_at - *field.oldest_sample_at > sample->capture.max_skew) { return {true, false}; }
    }
    return {true, !sample->device_status_fault};
}
}  // namespace sbk::edge::northbound
