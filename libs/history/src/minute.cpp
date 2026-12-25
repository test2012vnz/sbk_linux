#include <sbk_edge/history/history_store.hpp>

#include <cmath>
#include <limits>

namespace sbk::edge::history {
namespace {

bool good(const Observation& reading) noexcept {
    return reading.quality == domain::PointQuality::good && reading.value && std::isfinite(*reading.value);
}

}  // namespace

std::optional<Observation> observe(const domain::DeviceSnapshot& snapshot, const Segment& segment,
    domain::DeviceSnapshot::TimePoint now, domain::DeviceSnapshot::Duration max_age,
    std::int64_t sampled_utc_ms) noexcept {
    const auto& stamp = snapshot.stamp();
    const auto& binding = stamp.binding;
    if (sampled_utc_ms <= 0 || binding.runtime_epoch != segment.epoch ||
        binding.device_id != segment.series.device || binding.identity_generation != segment.series.identity_generation ||
        binding.config_revision != segment.config_revision) {
        return {};
    }
    const auto reading = snapshot.read(segment.series.point, now, max_age);
    if (!reading || !reading->sampled_at) { return {}; }
    return Observation{sampled_utc_ms, stamp.sequence, reading->quality, reading->value};
}

std::optional<Minute> summarize_minute(const Segment& segment, std::int64_t start, std::int64_t max_age,
    std::span<const Observation> samples) noexcept {
    const auto* definition = domain::find_point_definition(segment.series.point.id);
    const auto instance = segment.series.point.instance;
    if (!definition || (definition->max_instances == 0 ? instance != 0 :
        instance == 0 || instance > definition->max_instances) || segment.series.device == 0 ||
        segment.series.identity_generation == 0 || segment.series.definition_revision == 0 ||
        !segment.epoch.valid() || segment.config_revision == 0 || start <= 0 || start % minute_ms != 0 ||
        start > std::numeric_limits<std::int64_t>::max() - minute_ms || max_age <= 0 || max_age > minute_ms ||
        samples.size() > max_minute_samples) {
        return {};
    }
    const auto end = start + minute_ms;
    const bool counter = definition->unit == "Wh" || definition->unit == "varh" || definition->unit == "VAh";
    Minute result{};
    result.segment = segment;
    result.start_utc_ms = start;
    long double sum{};
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        if (sample.utc_ms <= 0 || sample.utc_ms > end || sample.source_sequence == 0 ||
            (i != 0 && (sample.utc_ms < start || samples[i - 1].utc_ms >= sample.utc_ms ||
                samples[i - 1].source_sequence >= sample.source_sequence))) {
            return {};
        }
    }
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        const auto* next = i + 1 < samples.size() ? &samples[i + 1] : nullptr;
        if (sample.utc_ms >= start && sample.utc_ms < end && good(sample)) {
            ++result.good_samples;
        }
        if (!good(sample) || sample.utc_ms == end) { continue; }
        if (counter) {
            if (sample.utc_ms < start || !next || !good(*next) ||
                next->utc_ms - sample.utc_ms > max_age || *sample.value < 0 || *next->value < *sample.value) {
                continue;
            }
            sum += static_cast<long double>(*next->value) - *sample.value;
            result.covered_ms += next->utc_ms - sample.utc_ms;
        } else {
            const auto available = std::min(next ? next->utc_ms : end, end) - sample.utc_ms;
            const auto duration = std::min(available, max_age) - (std::max(start, sample.utc_ms) - sample.utc_ms);
            if (duration <= 0) { continue; }
            const auto value = *sample.value;
            result.minimum = result.minimum ? std::min(value, *result.minimum) : value;
            result.maximum = result.maximum ? std::max(value, *result.maximum) : value;
            result.last = value;
            sum += static_cast<long double>(value) * duration;
            result.covered_ms += duration;
        }
    }
    if (counter) {
        const auto delta = static_cast<double>(sum);
        result.discontinuity = result.covered_ms != minute_ms || !std::isfinite(delta);
        if (!result.discontinuity) { result.delta = delta; }
    } else if (result.covered_ms > 0) {
        const auto mean = static_cast<double>(sum / result.covered_ms);
        if (!std::isfinite(mean)) { return {}; }
        result.mean = std::clamp(mean, *result.minimum, *result.maximum);
    }
    return result;
}

}  // namespace sbk::edge::history
