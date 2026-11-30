#include <sbk_edge/northbound/evn_telemetry.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace sbk::edge::northbound {
namespace {
using domain::DeviceSnapshot;
using domain::PointId;
using domain::PointKey;
using domain::PointQuality;
using domain::PointReading;
using TimePoint = DeviceSnapshot::TimePoint;

constexpr std::size_t index(EvnMetric metric) noexcept { return static_cast<std::size_t>(metric); }

constexpr bool valid_power_point(const EvnPowerSource& source) noexcept {
    if (source.power.instance != 0) { return false; }
    switch (source.role) {
        case EvnSourceRole::pcc:
            return source.power.id == PointId::active_power_total || source.power.id == PointId::grid_exchange_active_power;
        case EvnSourceRole::pv:
            return source.power.id == PointId::active_power_total;
        case EvnSourceRole::pcs:
            return source.power.id == PointId::battery_active_power;
    }
    return false;
}

struct FieldAccumulator {
    double sum{};
    std::size_t count{};
    TimePoint oldest{};
    TimePoint newest{};
    // Sources are visited in logical ID order, so mixed failures are reproducible.
    std::optional<PointQuality> first_failure;

    void add(PointReading reading, bool invert = false) noexcept {
        if (reading.quality != PointQuality::good || !reading.value || !reading.sampled_at) {
            if (!first_failure) { first_failure = reading.quality; }
            return;
        }
        const auto sampled_at = *reading.sampled_at;
        const auto watts = *reading.value;
        if (count == 0) { oldest = newest = sampled_at; }
        oldest = std::min(oldest, sampled_at);
        newest = std::max(newest, sampled_at);
        ++count;
        sum += invert ? -watts : watts;
    }

    [[nodiscard]] EvnField finish(double value, DeviceSnapshot::Duration max_skew) const noexcept {
        if (first_failure || count == 0) { return {first_failure.value_or(PointQuality::unknown), {}, {}, {}}; }
        if (newest - oldest > max_skew) { return {PointQuality::stale, {}, oldest, newest}; }
        constexpr auto float_max = std::numeric_limits<float>::max();
        if (!std::isfinite(value) || value < -float_max || value > float_max) {
            return {PointQuality::invalid_value, {}, oldest, newest};
        }
        return {PointQuality::good, static_cast<float>(value), oldest, newest};
    }
};

constexpr auto grid_points = std::array{
    std::pair{EvnMetric::reactive_out_kvar, PointId::reactive_power_total},
    std::pair{EvnMetric::voltage_l1_v, PointId::voltage_l1_n},
    std::pair{EvnMetric::voltage_l2_v, PointId::voltage_l2_n},
    std::pair{EvnMetric::voltage_l3_v, PointId::voltage_l3_n},
    std::pair{EvnMetric::current_l1_a, PointId::current_l1},
    std::pair{EvnMetric::current_l2_a, PointId::current_l2},
    std::pair{EvnMetric::current_l3_a, PointId::current_l3},
    std::pair{EvnMetric::frequency_hz, PointId::frequency},
};

PointReading take(const EvnPowerSource& source, PointKey point, EvnCapture capture) noexcept {
    if (!source.snapshot) { return {PointQuality::communication_error, {}, {}}; }
    if (source.snapshot->stamp().binding != source.binding) { return {PointQuality::configuration_error, {}, {}}; }
    return source.snapshot->read(point, capture.captured_at, capture.max_age).value_or(PointReading{});
}

PointReading production_sample(PointReading reading) noexcept {
    if (!reading.value) { return reading; }
    const auto value = *reading.value;
    if (value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::int32_t>::max()) {
        return {PointQuality::invalid_value, {}, reading.sampled_at};
    }
    reading.value = static_cast<double>(std::llround(value));
    return reading;
}

void project_reactive_and_pf(EvnProjection& output) noexcept {
    const auto& active = output.fields[index(EvnMetric::active_out_kw)];
    auto& reactive = output.fields[index(EvnMetric::reactive_out_kvar)];
    auto& factor = output.fields[index(EvnMetric::power_factor)];
    if (!active.value) {
        reactive = {active.quality, {}, active.oldest_sample_at, active.newest_sample_at};
        factor = reactive;
        return;
    }
    if (!reactive.value) {
        factor = reactive;
        return;
    }
    const auto oldest = std::min(*active.oldest_sample_at, *reactive.oldest_sample_at);
    const auto newest = std::max(*active.newest_sample_at, *reactive.newest_sample_at);
    if (newest - oldest > output.capture.max_skew) {
        reactive = {PointQuality::stale, {}, oldest, newest};
        factor = reactive;
        return;
    }
    const float signed_reactive = std::copysign(std::fabs(*reactive.value), *active.value);
    reactive = {PointQuality::good, signed_reactive, oldest, newest};
    const auto apparent = std::hypot(*active.value, signed_reactive);
    if (!std::isfinite(apparent) || apparent == 0.0F) {
        factor = {PointQuality::invalid_value, {}, oldest, newest};
        return;
    }
    factor = {PointQuality::good, *active.value / apparent, oldest, newest};
}

}  // namespace

EvnProjectionResult project_evn_telemetry(EvnCapture capture, std::span<const EvnPowerSource> sources,
    std::optional<std::chrono::year_month_day> expected_previous_day, std::optional<EvnDayEnergy> day_energy,
    std::optional<EvnExportPolicy> export_policy) noexcept {
    using Error = EvnProjectionError;
    if (!capture.scope.runtime_epoch.valid() || capture.scope.site_revision == 0 || capture.sequence == 0 ||
        capture.captured_at < TimePoint{} || capture.max_age <= DeviceSnapshot::Duration::zero() ||
        capture.max_skew < DeviceSnapshot::Duration::zero() || capture.max_skew > capture.max_age) {
        return {{}, Error::invalid_capture};
    }
    if (sources.size() > max_evn_sources) { return {{}, Error::too_many_sources}; }

    std::array<const EvnPowerSource*, max_evn_sources> ordered;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& source = sources[i];
        if (!source.binding.valid() || source.binding.runtime_epoch != capture.scope.runtime_epoch || !valid_power_point(source)) {
            return {{}, Error::invalid_source};
        }
        ordered[i] = &source;
    }
    const auto active_sources = std::span(ordered).first(sources.size());
    const auto device_id = [](const auto* source) { return source->binding.device_id; };
    std::ranges::sort(active_sources, {}, device_id);
    if (std::ranges::adjacent_find(active_sources, {}, device_id) != active_sources.end()) {
        return {{}, Error::duplicate_device};
    }

    std::array<FieldAccumulator, evn_metric_count> metrics{};
    std::size_t meter_count = 0;
    std::size_t usable_meters = 0;
    std::size_t pv_count = 0;
    std::size_t usable_pv = 0;
    for (const auto* source : active_sources) {
        const auto usable = [&] {
            return source->snapshot && source->snapshot->stamp().binding == source->binding &&
                source->snapshot->quality(capture.captured_at, capture.max_age) != domain::SnapshotQuality::unavailable;
        };
        const auto power = take(*source, source->power, capture);
        if (source->role == EvnSourceRole::pcc) {
            ++meter_count;
            if (usable()) { ++usable_meters; }
            metrics[index(EvnMetric::active_out_kw)].add(power, source->invert_power);
            for (const auto& [metric, point] : grid_points) {
                metrics[index(metric)].add(take(*source, {point}, capture));
            }
        } else {
            if (source->role == EvnSourceRole::pv) {
                ++pv_count;
                if (usable()) { ++usable_pv; }
            }
            metrics[index(EvnMetric::production_kw)].add(production_sample(power), source->invert_power);
        }
    }

    EvnProjection output{};
    output.capture = capture;
    const auto finish = [&](EvnMetric metric, double value) {
        output.fields[index(metric)] = metrics[index(metric)].finish(value, capture.max_skew);
    };
    const auto total = [&](EvnMetric metric) { return metrics[index(metric)].sum; };
    finish(EvnMetric::active_out_kw, -total(EvnMetric::active_out_kw) * 0.001);
    const auto production_w = std::clamp(total(EvnMetric::production_kw),
        static_cast<double>(std::numeric_limits<std::int32_t>::min()), static_cast<double>(std::numeric_limits<std::int32_t>::max()));
    // The Aster site boundary holds int32 watts before the float conversion.
    finish(EvnMetric::production_kw, static_cast<float>(production_w) / 1000.0F);
    finish(EvnMetric::reactive_out_kvar, total(EvnMetric::reactive_out_kvar) * 0.001);
    for (const auto metric : {EvnMetric::voltage_l1_v, EvnMetric::voltage_l2_v, EvnMetric::voltage_l3_v, EvnMetric::frequency_hz}) {
        const auto& item = metrics[index(metric)];
        finish(metric, item.count == 0 ? 0.0 : item.sum / static_cast<double>(item.count));
    }
    for (const auto metric : {EvnMetric::current_l1_a, EvnMetric::current_l2_a, EvnMetric::current_l3_a}) {
        finish(metric, std::fabs(total(metric)));
    }
    project_reactive_and_pf(output);

    if (expected_previous_day && expected_previous_day->ok() && day_energy && day_energy->scope == capture.scope &&
        day_energy->local_day == *expected_previous_day && day_energy->committed_at >= TimePoint{} &&
        day_energy->committed_at <= capture.captured_at) {
        output.fields[index(EvnMetric::previous_day_kwh)] = {PointQuality::good,
            static_cast<float>(day_energy->generated_wh) / 1000.0F, day_energy->committed_at, day_energy->committed_at};
    }
    output.device_status_fault = (meter_count != 0 && usable_meters == 0) || (pv_count != 0 && usable_pv == 0);
    if (export_policy && export_policy->scope == capture.scope &&
        export_policy->observed_at >= TimePoint{} && export_policy->observed_at <= capture.captured_at) {
        output.enable_applied = export_policy->setpoint_enabled && export_policy->control_ready;
        const auto applied = export_policy->setpoint_enabled
            ? evn_export_kw(export_policy->target_import_w)
            : 0.0F;
        output.limit_applied_kw = {PointQuality::good, applied, export_policy->observed_at, export_policy->observed_at};
    }
    return {output, {}};
}

}  // namespace sbk::edge::northbound
