#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace sbk::edge::analytics {

inline constexpr std::int64_t ledger_utc_min_ms = 946'684'800'000LL;   // 2000-01-01T00:00:00Z
inline constexpr std::int64_t ledger_utc_max_ms = 4'102'444'800'000LL; // 2100-01-01T00:00:00Z
inline constexpr std::size_t max_demand_samples_per_eval = 16'384;
inline constexpr std::size_t max_energy_samples_per_eval = 16'384;

enum class WindowQuality : std::uint8_t {
    complete,
    partial,
    invalid
};

enum class LedgerError : std::uint8_t {
    invalid_policy,
    invalid_binding,
    capacity_exceeded
};

enum class EnergyEventKind : std::uint8_t {
    normal,
    rollover,
    counter_reset,
    discontinuity
};

struct TrustedUtcStamp {
    std::int64_t utc_ms{};
    std::uint64_t clock_generation{};
    bool utc_trusted{};

    [[nodiscard]] bool valid() const noexcept {
        return utc_trusted && clock_generation != 0 &&
            utc_ms >= ledger_utc_min_ms && utc_ms < ledger_utc_max_ms;
    }
};

struct WindowAnomalies {
    bool has_gap{};
    bool has_reboot{};
    bool has_clock_jump{};
    bool has_untrusted_utc{};
    bool has_binding_mismatch{};
    bool has_invalid_sample{};
};

struct DemandWindowPolicy {
    // Fixed UTC-aligned demand window length in ms; must divide 3,600,000 ms (e.g. 900,000 = 15 min).
    std::int64_t window_duration_ms{900'000};
    // Maximum monotonic interval between consecutive GOOD samples without marking a gap.
    std::int64_t max_sample_gap_ms{30'000};
    // Maximum tolerated drift between monotonic delta and UTC delta inside a single continuous interval.
    std::int64_t max_clock_drift_ms{2'000};
    // Minimum covered duration fraction required for WindowQuality::complete.
    double min_coverage_ratio{0.80};
    // When true, demand_kw clamps negative (export) power to 0 W for import-demand billing.
    bool import_only_demand{false};
};

struct DemandPowerSample {
    domain::DeviceSnapshotBinding binding;
    std::uint64_t sequence{};
    domain::DeviceSnapshot::TimePoint monotonic_at{};
    TrustedUtcStamp utc;
    domain::PointQuality quality{domain::PointQuality::unknown};
    // Active power in Watts (positive = import/load/generation per meter convention, negative = reverse).
    std::optional<double> active_power_w;
};

struct DemandWindowRecord {
    std::int64_t start_utc_ms{};
    std::int64_t end_utc_ms{};
    WindowQuality quality{WindowQuality::invalid};
    WindowAnomalies anomalies;
    std::int64_t covered_ms{};
    std::int64_t missing_ms{};
    double coverage_ratio{};
    std::size_t accepted_samples{};
    // Integrated energy in Wh over covered intervals (nullopt when covered_ms == 0).
    std::optional<double> integrated_energy_wh;
    // Average demand power in kW over covered intervals (nullopt when covered_ms == 0).
    std::optional<double> average_demand_kw;
    // Signed net average power in kW over covered intervals (nullopt when covered_ms == 0).
    std::optional<double> net_average_power_kw;
    // Peak instantaneous sample power observed in kW inside this window.
    std::optional<double> peak_power_kw;
};

struct DemandWindowReport {
    std::optional<LedgerError> error;
    std::vector<DemandWindowRecord> windows;
    std::size_t rejected_untrusted_utc{};
    std::size_t rejected_binding_mismatch{};
    std::size_t rejected_invalid_quality{};
    std::size_t reboot_transitions{};
    std::size_t clock_jump_transitions{};
};

struct EnergyLedgerPolicy {
    std::int64_t window_duration_ms{900'000};
    std::int64_t max_sample_gap_ms{60'000};
    std::int64_t max_clock_drift_ms{2'000};
    // Upper bound on plausible energy accumulated in one valid step (Wh).
    double max_plausible_step_wh{500'000.0};
    // Optional counter modulus in Wh for detecting unsigned register rollover (e.g. 6,553,600 Wh or 1e9 Wh).
    std::optional<double> rollover_modulus_wh;
    // How close to rollover_modulus_wh the prior reading must be to treat wrap-around as rollover vs reset.
    double rollover_near_modulus_margin_wh{500'000.0};
    // Whether an explicit in-continuity counter drop to a small value (e.g. midnight daily reset) yields a partial delta.
    bool allow_reset_post_delta{true};
};

struct EnergyCounterSample {
    domain::DeviceSnapshotBinding binding;
    std::uint64_t sequence{};
    domain::DeviceSnapshot::TimePoint monotonic_at{};
    TrustedUtcStamp utc;
    domain::PointQuality quality{domain::PointQuality::unknown};
    // Cumulative energy counter in Wh (must be finite and >= 0 when quality == good).
    std::optional<double> cumulative_energy_wh;
};

struct EnergyLedgerWindow {
    std::int64_t start_utc_ms{};
    std::int64_t end_utc_ms{};
    WindowQuality quality{WindowQuality::invalid};
    WindowAnomalies anomalies;
    std::optional<double> start_counter_wh;
    std::optional<double> end_counter_wh;
    std::optional<double> delta_energy_wh;
    std::size_t valid_steps{};
    std::size_t rollover_events{};
    std::size_t counter_reset_events{};
    std::size_t discontinuity_events{};
};

struct EnergyLedgerReport {
    std::optional<LedgerError> error;
    std::vector<EnergyLedgerWindow> windows;
    std::size_t total_rollovers{};
    std::size_t total_counter_resets{};
    std::size_t total_discontinuities{};
};

struct EnergyReconciliationPolicy {
    double max_relative_error{0.02};      // 2% relative discrepancy tolerance
    double min_absolute_tolerance_wh{5.0}; // Floor tolerance for low-energy windows
};

struct EnergyReconciliationResult {
    bool comparable{};
    bool reconciled{};
    std::optional<double> meter_delta_wh;
    std::optional<double> integrated_energy_wh;
    std::optional<double> discrepancy_wh;
    std::optional<double> relative_error;
};

// Note: expected_device_id / config_revision / identity_generation anchor the logical series;
// runtime_epoch is allowed to change across gateway reboots and is tracked explicitly as a reboot anomaly.
[[nodiscard]] DemandWindowReport evaluate_demand_windows(std::uint32_t expected_device_id,
    std::uint64_t expected_config_revision, std::uint64_t expected_identity_generation,
    DemandWindowPolicy policy, std::span<const DemandPowerSample> samples);

[[nodiscard]] EnergyLedgerReport evaluate_energy_ledger(std::uint32_t expected_device_id,
    std::uint64_t expected_config_revision, std::uint64_t expected_identity_generation,
    EnergyLedgerPolicy policy, std::span<const EnergyCounterSample> samples);

[[nodiscard]] EnergyReconciliationResult reconcile_energy_with_power(
    const EnergyLedgerWindow& ledger_window, const DemandWindowRecord& demand_window,
    EnergyReconciliationPolicy policy = {});

[[nodiscard]] std::string_view to_string(WindowQuality) noexcept;
[[nodiscard]] std::string_view to_string(LedgerError) noexcept;
[[nodiscard]] std::string_view to_string(EnergyEventKind) noexcept;

}  // namespace sbk::edge::analytics
