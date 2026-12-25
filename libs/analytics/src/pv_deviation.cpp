#include <sbk_edge/analytics/pv_deviation.hpp>

#include <algorithm>
#include <cmath>
#include <set>

namespace sbk::edge::analytics {
namespace {
using TimePoint = domain::DeviceSnapshot::TimePoint;
using Duration = domain::DeviceSnapshot::Duration;

constexpr double max_installed_dc_kwp = 1'000'000.0;
constexpr double boundary_epsilon = 1e-12;

bool policy_valid(const PvDeviationPolicy& policy) noexcept {
    return policy.max_age > Duration::zero() &&
        policy.max_sample_skew >= Duration::zero() &&
        policy.max_sample_skew <= policy.max_age &&
        policy.min_peers >= 1 &&
        std::isfinite(policy.min_reference_ratio_kw_per_kwp) &&
        policy.min_reference_ratio_kw_per_kwp > 0.0 &&
        std::isfinite(policy.relative_deviation_threshold) &&
        policy.relative_deviation_threshold > 0.0 &&
        policy.relative_deviation_threshold < 1.0;
}

bool metadata_valid(const PvInverterMetadata& metadata) noexcept {
    return metadata.device_id != 0 &&
        !metadata.group_id.empty() &&
        metadata.group_id.size() <= max_pv_group_id_bytes &&
        metadata.group_id.find('\0') == std::string_view::npos &&
        std::isfinite(metadata.installed_dc_kwp) &&
        metadata.installed_dc_kwp > 0.0 &&
        metadata.installed_dc_kwp <= max_installed_dc_kwp;
}

Duration abs_duration(TimePoint a, TimePoint b) noexcept {
    return a >= b ? (a - b) : (b - a);
}

bool suppression_valid_for_sample(const std::optional<PvSuppressionEvidence>& suppression,
    const domain::DeviceSnapshotBinding& expected_binding, TimePoint now, TimePoint sample_at,
    Duration max_age) noexcept {
    if (!suppression) { return false; }
    if (suppression->state == PvSuppressionState::unknown) { return false; }
    if (suppression->binding != expected_binding) { return false; }
    if (suppression->observed_at < TimePoint{} || suppression->observed_at > now) { return false; }
    if (suppression->expires_at < suppression->observed_at || now > suppression->expires_at) { return false; }
    if (sample_at > suppression->expires_at) { return false; }
    return sample_at >= suppression->observed_at || (suppression->observed_at - sample_at) <= max_age;
}

double compute_median(std::vector<double>& values) noexcept {
    std::ranges::sort(values);
    const std::size_t n = values.size();
    if ((n % 2U) == 1U) { return values[n / 2U]; }
    return 0.5 * (values[n / 2U - 1U] + values[n / 2U]);
}

bool power_point_is_watts(domain::PointKey key) noexcept {
    const auto* def = domain::find_point_definition(key.id);
    if (!def || def->unit != "W") { return false; }
    if (def->max_instances == 0) { return key.instance == 0; }
    return key.instance >= 1 && key.instance <= def->max_instances;
}

struct PreparedEntry {
    bool eligible{};
    std::string_view group_id;
    double ratio{};
    TimePoint sampled_at{};
};
}  // namespace

PvDeviationReport evaluate_pv_deviation(PvAnalyticsScope scope, TimePoint now, PvDeviationPolicy policy,
    std::span<const PvInverterInput> inputs) {
    PvDeviationReport report{scope, now, std::nullopt, {}};
    if (!scope.valid()) {
        report.error = PvAnalyticsError::invalid_scope;
        return report;
    }
    if (!policy_valid(policy)) {
        report.error = PvAnalyticsError::invalid_policy;
        return report;
    }
    if (inputs.size() > max_pv_analytics_devices) {
        report.error = PvAnalyticsError::too_many_devices;
        return report;
    }

    std::set<std::uint32_t> seen_ids;
    for (const auto& input : inputs) {
        if (input.metadata.device_id != 0 && !seen_ids.insert(input.metadata.device_id).second) {
            report.error = PvAnalyticsError::duplicate_device;
            return report;
        }
    }

    report.assessments.reserve(inputs.size());
    std::vector<PreparedEntry> prepared(inputs.size());

    for (std::size_t index = 0; index < inputs.size(); ++index) {
        const auto& input = inputs[index];
        PvInverterAssessment row;
        row.device_id = input.metadata.device_id;
        row.group_id = std::string(input.metadata.group_id);
        row.installed_dc_kwp = input.metadata.installed_dc_kwp;

        if (!metadata_valid(input.metadata)) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::invalid_metadata;
            report.assessments.push_back(std::move(row));
            continue;
        }
        if (!input.snapshot) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::missing_snapshot;
            report.assessments.push_back(std::move(row));
            continue;
        }
        const auto& stamp = input.snapshot->stamp();
        if (!input.expected_binding.valid() ||
            input.expected_binding.device_id != input.metadata.device_id ||
            input.expected_binding.runtime_epoch != scope.runtime_epoch ||
            input.expected_binding.config_revision != scope.config_revision ||
            stamp.schema_version != 1 || stamp.sequence == 0 ||
            stamp.binding != input.expected_binding) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::binding_mismatch;
            report.assessments.push_back(std::move(row));
            continue;
        }
        row.snapshot_sequence = stamp.sequence;

        if (!power_point_is_watts(input.power_point)) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::missing_power_point;
            report.assessments.push_back(std::move(row));
            continue;
        }
        const auto reading = input.snapshot->read(input.power_point, now, policy.max_age);
        if (!reading) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::missing_power_point;
            report.assessments.push_back(std::move(row));
            continue;
        }
        row.sampled_at = reading->sampled_at;
        if (reading->quality == domain::PointQuality::stale) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::stale_sample;
            report.assessments.push_back(std::move(row));
            continue;
        }
        if (reading->quality != domain::PointQuality::good || !reading->value || !reading->sampled_at ||
            !std::isfinite(*reading->value)) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::invalid_power_sample;
            report.assessments.push_back(std::move(row));
            continue;
        }

        double power_w = input.power_inverted ? -(*reading->value) : *reading->value;
        if (power_w == 0.0) { power_w = 0.0; }
        if (!std::isfinite(power_w) || power_w < 0.0) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::invalid_power_sample;
            report.assessments.push_back(std::move(row));
            continue;
        }

        const double power_kw = power_w / 1000.0;
        const double ratio = power_kw / input.metadata.installed_dc_kwp;
        if (!std::isfinite(power_kw) || !std::isfinite(ratio)) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::invalid_power_sample;
            report.assessments.push_back(std::move(row));
            continue;
        }
        row.active_power_kw = power_kw;
        row.normalized_ratio_kw_per_kwp = ratio;

        if (!suppression_valid_for_sample(input.suppression, input.expected_binding, now, *reading->sampled_at, policy.max_age)) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::suppression_unavailable;
            report.assessments.push_back(std::move(row));
            continue;
        }
        if (input.suppression->state == PvSuppressionState::curtailed) {
            row.status = PvDeviationStatus::excluded;
            row.reason = PvDeviationReason::curtailed;
            report.assessments.push_back(std::move(row));
            continue;
        }
        if (input.suppression->state == PvSuppressionState::maintenance) {
            row.status = PvDeviationStatus::excluded;
            row.reason = PvDeviationReason::maintenance;
            report.assessments.push_back(std::move(row));
            continue;
        }

        prepared[index] = {true, input.metadata.group_id, ratio, *reading->sampled_at};
        report.assessments.push_back(std::move(row));
    }

    std::vector<double> peer_ratios;
    peer_ratios.reserve(inputs.size());
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        if (!prepared[index].eligible) { continue; }
        peer_ratios.clear();
        std::size_t same_group_eligible = 0;
        for (std::size_t other = 0; other < inputs.size(); ++other) {
            if (other == index || !prepared[other].eligible) { continue; }
            if (prepared[other].group_id != prepared[index].group_id) { continue; }
            ++same_group_eligible;
            if (abs_duration(prepared[other].sampled_at, prepared[index].sampled_at) <= policy.max_sample_skew) {
                peer_ratios.push_back(prepared[other].ratio);
            }
        }

        auto& row = report.assessments[index];
        row.valid_peer_count = peer_ratios.size();
        if (peer_ratios.size() < policy.min_peers) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = same_group_eligible >= policy.min_peers
                ? PvDeviationReason::sample_skew
                : PvDeviationReason::insufficient_peers;
            continue;
        }

        const double reference = compute_median(peer_ratios);
        row.peer_reference_ratio_kw_per_kwp = reference;
        if (!std::isfinite(reference) || reference < policy.min_reference_ratio_kw_per_kwp) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::low_irradiance_reference;
            continue;
        }

        const double rel = (prepared[index].ratio - reference) / reference;
        row.relative_deviation = rel;
        if (std::abs(rel) > policy.relative_deviation_threshold + boundary_epsilon) {
            row.status = PvDeviationStatus::deviation;
            row.reason = rel < 0.0 ? PvDeviationReason::below_peer_median : PvDeviationReason::above_peer_median;
        } else {
            row.status = PvDeviationStatus::within_threshold;
            row.reason = PvDeviationReason::none;
        }
    }

    return report;
}

MpptDeviationReport evaluate_mppt_deviation(domain::DeviceSnapshotBinding expected_binding, TimePoint now,
    PvDeviationPolicy policy, const domain::DeviceSnapshot* snapshot, std::span<const std::uint16_t> channels,
    std::optional<PvSuppressionEvidence> suppression) {
    MpptDeviationReport report{now, std::nullopt, {}};
    if (!expected_binding.valid()) {
        report.error = PvAnalyticsError::invalid_scope;
        return report;
    }
    if (!policy_valid(policy)) {
        report.error = PvAnalyticsError::invalid_policy;
        return report;
    }
    if (channels.size() > max_mppt_channels) {
        report.error = PvAnalyticsError::too_many_devices;
        return report;
    }
    std::set<std::uint16_t> seen;
    for (const auto channel : channels) {
        if (channel != 0 && !seen.insert(channel).second) {
            report.error = PvAnalyticsError::duplicate_device;
            return report;
        }
    }

    struct PreparedChannel {
        bool eligible{};
        double power_kw{};
        TimePoint sampled_at{};
    };
    report.channels.reserve(channels.size());
    std::vector<PreparedChannel> prepared(channels.size());

    for (std::size_t index = 0; index < channels.size(); ++index) {
        const auto channel = channels[index];
        MpptChannelAssessment row;
        row.channel = channel;

        if (channel == 0 || channel > max_mppt_channels) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::invalid_metadata;
            report.channels.push_back(row);
            continue;
        }
        if (!snapshot) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::missing_snapshot;
            report.channels.push_back(row);
            continue;
        }
        if (snapshot->stamp().schema_version != 1 || snapshot->stamp().sequence == 0 ||
            snapshot->stamp().binding != expected_binding) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::binding_mismatch;
            report.channels.push_back(row);
            continue;
        }

        const auto reading = snapshot->read({domain::PointId::dc_mppt_power, channel}, now, policy.max_age);
        if (!reading) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::missing_power_point;
            report.channels.push_back(row);
            continue;
        }
        row.sampled_at = reading->sampled_at;
        if (reading->quality == domain::PointQuality::stale) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::stale_sample;
            report.channels.push_back(row);
            continue;
        }
        if (reading->quality != domain::PointQuality::good || !reading->value || !reading->sampled_at ||
            !std::isfinite(*reading->value) || *reading->value < 0.0) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::invalid_power_sample;
            report.channels.push_back(row);
            continue;
        }
        const double power_kw = *reading->value / 1000.0;
        row.power_kw = power_kw;

        if (!suppression_valid_for_sample(suppression, expected_binding, now, *reading->sampled_at, policy.max_age)) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::suppression_unavailable;
            report.channels.push_back(row);
            continue;
        }
        if (suppression->state == PvSuppressionState::curtailed) {
            row.status = PvDeviationStatus::excluded;
            row.reason = PvDeviationReason::curtailed;
            report.channels.push_back(row);
            continue;
        }
        if (suppression->state == PvSuppressionState::maintenance) {
            row.status = PvDeviationStatus::excluded;
            row.reason = PvDeviationReason::maintenance;
            report.channels.push_back(row);
            continue;
        }

        prepared[index] = {true, power_kw, *reading->sampled_at};
        report.channels.push_back(row);
    }

    std::vector<double> peer_powers;
    peer_powers.reserve(channels.size());
    for (std::size_t index = 0; index < channels.size(); ++index) {
        if (!prepared[index].eligible) { continue; }
        peer_powers.clear();
        std::size_t other_eligible = 0;
        for (std::size_t other = 0; other < channels.size(); ++other) {
            if (other == index || !prepared[other].eligible) { continue; }
            ++other_eligible;
            if (abs_duration(prepared[other].sampled_at, prepared[index].sampled_at) <= policy.max_sample_skew) {
                peer_powers.push_back(prepared[other].power_kw);
            }
        }
        auto& row = report.channels[index];
        row.valid_peer_count = peer_powers.size();
        if (peer_powers.size() < policy.min_peers) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = other_eligible >= policy.min_peers
                ? PvDeviationReason::sample_skew
                : PvDeviationReason::insufficient_peers;
            continue;
        }
        const double reference = compute_median(peer_powers);
        row.peer_reference_kw = reference;
        if (!std::isfinite(reference) || reference < policy.min_reference_ratio_kw_per_kwp) {
            row.status = PvDeviationStatus::unavailable;
            row.reason = PvDeviationReason::low_irradiance_reference;
            continue;
        }
        const double rel = (prepared[index].power_kw - reference) / reference;
        row.relative_deviation = rel;
        if (std::abs(rel) > policy.relative_deviation_threshold + boundary_epsilon) {
            row.status = PvDeviationStatus::deviation;
            row.reason = rel < 0.0 ? PvDeviationReason::below_peer_median : PvDeviationReason::above_peer_median;
        } else {
            row.status = PvDeviationStatus::within_threshold;
            row.reason = PvDeviationReason::none;
        }
    }
    return report;
}

std::string_view to_string(PvSuppressionState state) noexcept {
    switch (state) {
        case PvSuppressionState::unknown: return "unknown";
        case PvSuppressionState::normal: return "normal";
        case PvSuppressionState::curtailed: return "curtailed";
        case PvSuppressionState::maintenance: return "maintenance";
    }
    return "unknown";
}

std::string_view to_string(PvDeviationStatus status) noexcept {
    switch (status) {
        case PvDeviationStatus::unavailable: return "unavailable";
        case PvDeviationStatus::excluded: return "excluded";
        case PvDeviationStatus::within_threshold: return "within_threshold";
        case PvDeviationStatus::deviation: return "deviation";
    }
    return "unavailable";
}

std::string_view to_string(PvDeviationReason reason) noexcept {
    switch (reason) {
        case PvDeviationReason::none: return "none";
        case PvDeviationReason::invalid_metadata: return "invalid_metadata";
        case PvDeviationReason::missing_snapshot: return "missing_snapshot";
        case PvDeviationReason::binding_mismatch: return "binding_mismatch";
        case PvDeviationReason::missing_power_point: return "missing_power_point";
        case PvDeviationReason::stale_sample: return "stale_sample";
        case PvDeviationReason::invalid_power_sample: return "invalid_power_sample";
        case PvDeviationReason::suppression_unavailable: return "suppression_unavailable";
        case PvDeviationReason::curtailed: return "curtailed";
        case PvDeviationReason::maintenance: return "maintenance";
        case PvDeviationReason::insufficient_peers: return "insufficient_peers";
        case PvDeviationReason::sample_skew: return "sample_skew";
        case PvDeviationReason::low_irradiance_reference: return "low_irradiance_reference";
        case PvDeviationReason::below_peer_median: return "below_peer_median";
        case PvDeviationReason::above_peer_median: return "above_peer_median";
    }
    return "none";
}

std::string_view to_string(PvAnalyticsError error) noexcept {
    switch (error) {
        case PvAnalyticsError::invalid_scope: return "invalid_scope";
        case PvAnalyticsError::invalid_policy: return "invalid_policy";
        case PvAnalyticsError::too_many_devices: return "too_many_devices";
        case PvAnalyticsError::duplicate_device: return "duplicate_device";
    }
    return "invalid_scope";
}

}  // namespace sbk::edge::analytics
