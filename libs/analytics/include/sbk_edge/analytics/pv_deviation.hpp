#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::analytics {

inline constexpr std::size_t max_pv_analytics_devices = 60;
inline constexpr std::size_t max_pv_group_id_bytes = 64;
inline constexpr std::size_t max_mppt_channels = 64;

enum class PvSuppressionState : std::uint8_t {
    unknown,
    normal,
    curtailed,
    maintenance
};

enum class PvDeviationStatus : std::uint8_t {
    unavailable,
    excluded,
    within_threshold,
    deviation
};

enum class PvDeviationReason : std::uint8_t {
    none,
    invalid_metadata,
    missing_snapshot,
    binding_mismatch,
    missing_power_point,
    stale_sample,
    invalid_power_sample,
    suppression_unavailable,
    curtailed,
    maintenance,
    insufficient_peers,
    sample_skew,
    low_irradiance_reference,
    below_peer_median,
    above_peer_median
};

enum class PvAnalyticsError : std::uint8_t {
    invalid_scope,
    invalid_policy,
    too_many_devices,
    duplicate_device
};

struct PvAnalyticsScope {
    domain::RuntimeEpoch runtime_epoch;
    std::uint64_t config_revision{};

    [[nodiscard]] bool valid() const noexcept {
        return runtime_epoch.valid() && config_revision != 0;
    }
};

struct PvDeviationPolicy {
    domain::DeviceSnapshot::Duration max_age{std::chrono::milliseconds{1000}};
    domain::DeviceSnapshot::Duration max_sample_skew{std::chrono::milliseconds{500}};
    std::size_t min_peers{3};
    double min_reference_ratio_kw_per_kwp{0.20};
    double relative_deviation_threshold{0.20};
};

struct PvSuppressionEvidence {
    PvSuppressionState state{PvSuppressionState::unknown};
    domain::DeviceSnapshotBinding binding;
    domain::DeviceSnapshot::TimePoint observed_at{};
    domain::DeviceSnapshot::TimePoint expires_at{};
};

struct PvInverterMetadata {
    std::uint32_t device_id{};
    std::string_view group_id;
    // Positive installed DC capacity in kWp from validated metadata (never inferred from model/max reading).
    double installed_dc_kwp{};
};

struct PvInverterInput {
    PvInverterMetadata metadata;
    domain::DeviceSnapshotBinding expected_binding;
    domain::PointKey power_point{domain::PointId::active_power_total, 0};
    // Positive-generation convention: when true, raw watts are negated before kW conversion.
    bool power_inverted{false};
    // Caller keeps the immutable snapshot alive for the duration of this synchronous call.
    const domain::DeviceSnapshot* snapshot{};
    std::optional<PvSuppressionEvidence> suppression;
};

struct PvInverterAssessment {
    std::uint32_t device_id{};
    std::string group_id;
    double installed_dc_kwp{};
    PvDeviationStatus status{PvDeviationStatus::unavailable};
    PvDeviationReason reason{PvDeviationReason::none};
    std::optional<double> active_power_kw;
    std::optional<double> normalized_ratio_kw_per_kwp;
    std::optional<double> peer_reference_ratio_kw_per_kwp;
    // Signed relative deviation: (normalized_ratio - peer_reference) / peer_reference.
    std::optional<double> relative_deviation;
    std::size_t valid_peer_count{};
    std::uint64_t snapshot_sequence{};
    std::optional<domain::DeviceSnapshot::TimePoint> sampled_at;
};

struct PvDeviationReport {
    PvAnalyticsScope scope;
    domain::DeviceSnapshot::TimePoint evaluated_at{};
    std::optional<PvAnalyticsError> error;
    std::vector<PvInverterAssessment> assessments;
};

struct MpptChannelAssessment {
    std::uint16_t channel{};
    PvDeviationStatus status{PvDeviationStatus::unavailable};
    PvDeviationReason reason{PvDeviationReason::none};
    std::optional<double> power_kw;
    std::optional<double> peer_reference_kw;
    std::optional<double> relative_deviation;
    std::size_t valid_peer_count{};
    std::optional<domain::DeviceSnapshot::TimePoint> sampled_at;
};

struct MpptDeviationReport {
    domain::DeviceSnapshot::TimePoint evaluated_at{};
    std::optional<PvAnalyticsError> error;
    std::vector<MpptChannelAssessment> channels;
};

[[nodiscard]] PvDeviationReport evaluate_pv_deviation(PvAnalyticsScope scope,
    domain::DeviceSnapshot::TimePoint now, PvDeviationPolicy policy,
    std::span<const PvInverterInput> inputs);

[[nodiscard]] MpptDeviationReport evaluate_mppt_deviation(domain::DeviceSnapshotBinding expected_binding,
    domain::DeviceSnapshot::TimePoint now, PvDeviationPolicy policy,
    const domain::DeviceSnapshot* snapshot, std::span<const std::uint16_t> channels,
    std::optional<PvSuppressionEvidence> suppression);

[[nodiscard]] std::string_view to_string(PvSuppressionState) noexcept;
[[nodiscard]] std::string_view to_string(PvDeviationStatus) noexcept;
[[nodiscard]] std::string_view to_string(PvDeviationReason) noexcept;
[[nodiscard]] std::string_view to_string(PvAnalyticsError) noexcept;

}  // namespace sbk::edge::analytics
