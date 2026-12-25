#include <sbk_edge/analytics/demand_ledger.hpp>

#include <algorithm>
#include <cmath>
#include <map>

namespace sbk::edge::analytics {
namespace {
using namespace std::chrono;

constexpr std::int64_t one_hour_ms = 3'600'000LL;
constexpr std::int64_t min_window_ms = 60'000LL;
constexpr double ms_per_hour = 3'600'000.0;

bool valid_window_duration(std::int64_t ms) noexcept {
    return ms >= min_window_ms && ms <= one_hour_ms && (one_hour_ms % ms) == 0;
}

bool demand_policy_valid(const DemandWindowPolicy& policy) noexcept {
    return valid_window_duration(policy.window_duration_ms) &&
        policy.max_sample_gap_ms > 0 &&
        policy.max_sample_gap_ms <= policy.window_duration_ms &&
        policy.max_clock_drift_ms >= 0 &&
        std::isfinite(policy.min_coverage_ratio) &&
        policy.min_coverage_ratio > 0.0 &&
        policy.min_coverage_ratio <= 1.0;
}

bool ledger_policy_valid(const EnergyLedgerPolicy& policy) noexcept {
    if (!valid_window_duration(policy.window_duration_ms) ||
        policy.max_sample_gap_ms <= 0 ||
        policy.max_sample_gap_ms > policy.window_duration_ms ||
        policy.max_clock_drift_ms < 0 ||
        !std::isfinite(policy.max_plausible_step_wh) ||
        policy.max_plausible_step_wh <= 0.0) {
        return false;
    }
    if (policy.rollover_modulus_wh) {
        if (!std::isfinite(*policy.rollover_modulus_wh) || *policy.rollover_modulus_wh <= 0.0 ||
            !std::isfinite(policy.rollover_near_modulus_margin_wh) ||
            policy.rollover_near_modulus_margin_wh <= 0.0 ||
            policy.rollover_near_modulus_margin_wh > *policy.rollover_modulus_wh) {
            return false;
        }
    }
    return true;
}

std::int64_t align_window_start(std::int64_t utc_ms, std::int64_t window_ms) noexcept {
    return (utc_ms / window_ms) * window_ms;
}

bool binding_matches_series(const domain::DeviceSnapshotBinding& binding, std::uint32_t expected_device_id,
    std::uint64_t expected_config_revision, std::uint64_t expected_identity_generation) noexcept {
    return binding.valid() &&
        binding.device_id == expected_device_id &&
        binding.config_revision == expected_config_revision &&
        binding.identity_generation == expected_identity_generation;
}

double effective_demand_power(double power_w, bool import_only) noexcept {
    return (import_only && power_w < 0.0) ? 0.0 : power_w;
}

struct DemandAccumulator {
    std::int64_t start_utc_ms{};
    std::int64_t end_utc_ms{};
    WindowAnomalies anomalies;
    std::int64_t covered_ms{};
    std::size_t accepted_samples{};
    double demand_wh_sum{};
    double net_wh_sum{};
    std::optional<double> peak_power_w;
};

struct LedgerAccumulator {
    std::int64_t start_utc_ms{};
    std::int64_t end_utc_ms{};
    WindowAnomalies anomalies;
    std::optional<double> start_counter_wh;
    std::optional<double> end_counter_wh;
    double delta_wh_sum{};
    std::size_t valid_steps{};
    std::size_t rollover_events{};
    std::size_t counter_reset_events{};
    std::size_t discontinuity_events{};
};

}  // namespace

DemandWindowReport evaluate_demand_windows(std::uint32_t expected_device_id,
    std::uint64_t expected_config_revision, std::uint64_t expected_identity_generation,
    DemandWindowPolicy policy, std::span<const DemandPowerSample> samples) {
    DemandWindowReport report;
    if (expected_device_id == 0 || expected_config_revision == 0 || expected_identity_generation == 0) {
        report.error = LedgerError::invalid_binding;
        return report;
    }
    if (!demand_policy_valid(policy)) {
        report.error = LedgerError::invalid_policy;
        return report;
    }
    if (samples.size() > max_demand_samples_per_eval) {
        report.error = LedgerError::capacity_exceeded;
        return report;
    }

    std::map<std::int64_t, DemandAccumulator> buckets;
    auto bucket_for = [&](std::int64_t utc_ms) -> DemandAccumulator& {
        const auto start = align_window_start(utc_ms, policy.window_duration_ms);
        auto& acc = buckets[start];
        acc.start_utc_ms = start;
        acc.end_utc_ms = start + policy.window_duration_ms;
        return acc;
    };

    const DemandPowerSample* previous_valid = nullptr;
    for (const auto& sample : samples) {
        if (!sample.utc.valid()) {
            ++report.rejected_untrusted_utc;
            if (previous_valid) {
                bucket_for(previous_valid->utc.utc_ms).anomalies.has_untrusted_utc = true;
                bucket_for(previous_valid->utc.utc_ms).anomalies.has_gap = true;
            }
            previous_valid = nullptr;
            continue;
        }

        auto& current_bucket = bucket_for(sample.utc.utc_ms);
        if (!binding_matches_series(sample.binding, expected_device_id, expected_config_revision,
                expected_identity_generation)) {
            ++report.rejected_binding_mismatch;
            current_bucket.anomalies.has_binding_mismatch = true;
            current_bucket.anomalies.has_gap = true;
            previous_valid = nullptr;
            continue;
        }
        if (sample.quality != domain::PointQuality::good || !sample.active_power_w ||
            !std::isfinite(*sample.active_power_w)) {
            ++report.rejected_invalid_quality;
            current_bucket.anomalies.has_invalid_sample = true;
            current_bucket.anomalies.has_gap = true;
            previous_valid = nullptr;
            continue;
        }

        ++current_bucket.accepted_samples;
        const double curr_net_w = *sample.active_power_w;
        const double curr_dem_w = effective_demand_power(curr_net_w, policy.import_only_demand);
        if (!current_bucket.peak_power_w || curr_dem_w > *current_bucket.peak_power_w) {
            current_bucket.peak_power_w = curr_dem_w;
        }

        if (previous_valid) {
            auto& prev_bucket = bucket_for(previous_valid->utc.utc_ms);
            const bool epoch_changed = sample.binding.runtime_epoch != previous_valid->binding.runtime_epoch;
            const bool gen_changed = sample.utc.clock_generation != previous_valid->utc.clock_generation;
            const auto dt_utc_ms = sample.utc.utc_ms - previous_valid->utc.utc_ms;
            const auto dt_mono_ms = duration_cast<milliseconds>(
                sample.monotonic_at - previous_valid->monotonic_at).count();

            if (epoch_changed) {
                ++report.reboot_transitions;
                prev_bucket.anomalies.has_reboot = true;
                prev_bucket.anomalies.has_gap = true;
                current_bucket.anomalies.has_reboot = true;
                current_bucket.anomalies.has_gap = true;
            } else if (gen_changed || dt_utc_ms <= 0 || dt_mono_ms <= 0 ||
                std::abs(dt_utc_ms - dt_mono_ms) > policy.max_clock_drift_ms) {
                ++report.clock_jump_transitions;
                prev_bucket.anomalies.has_clock_jump = true;
                prev_bucket.anomalies.has_gap = true;
                current_bucket.anomalies.has_clock_jump = true;
                current_bucket.anomalies.has_gap = true;
            } else if (dt_mono_ms > policy.max_sample_gap_ms || dt_utc_ms > policy.max_sample_gap_ms) {
                prev_bucket.anomalies.has_gap = true;
                current_bucket.anomalies.has_gap = true;
            } else {
                // Continuous valid interval: split cleanly across fixed UTC window boundaries.
                const double p0_net = *previous_valid->active_power_w;
                const double p1_net = curr_net_w;
                const double p0_dem = effective_demand_power(p0_net, policy.import_only_demand);
                const double p1_dem = curr_dem_w;
                const std::int64_t t0 = previous_valid->utc.utc_ms;
                const std::int64_t t1 = sample.utc.utc_ms;
                const double total_span = static_cast<double>(t1 - t0);

                std::int64_t cursor = t0;
                while (cursor < t1) {
                    auto& seg_bucket = bucket_for(cursor);
                    const std::int64_t seg_end = std::min(t1, seg_bucket.end_utc_ms);
                    const double f0 = static_cast<double>(cursor - t0) / total_span;
                    const double f1 = static_cast<double>(seg_end - t0) / total_span;
                    const double seg_ms = static_cast<double>(seg_end - cursor);
                    const double w_net_0 = p0_net + (p1_net - p0_net) * f0;
                    const double w_net_1 = p0_net + (p1_net - p0_net) * f1;
                    const double w_dem_0 = p0_dem + (p1_dem - p0_dem) * f0;
                    const double w_dem_1 = p0_dem + (p1_dem - p0_dem) * f1;

                    seg_bucket.covered_ms += (seg_end - cursor);
                    seg_bucket.net_wh_sum += 0.5 * (w_net_0 + w_net_1) * (seg_ms / ms_per_hour);
                    seg_bucket.demand_wh_sum += 0.5 * (w_dem_0 + w_dem_1) * (seg_ms / ms_per_hour);
                    cursor = seg_end;
                }
            }
        }
        previous_valid = &sample;
    }

    report.windows.reserve(buckets.size());
    for (const auto& [start, acc] : buckets) {
        DemandWindowRecord rec;
        rec.start_utc_ms = acc.start_utc_ms;
        rec.end_utc_ms = acc.end_utc_ms;
        rec.anomalies = acc.anomalies;
        rec.covered_ms = std::min(acc.covered_ms, policy.window_duration_ms);
        rec.missing_ms = policy.window_duration_ms - rec.covered_ms;
        rec.coverage_ratio = static_cast<double>(rec.covered_ms) / static_cast<double>(policy.window_duration_ms);
        rec.accepted_samples = acc.accepted_samples;
        if (acc.peak_power_w) { rec.peak_power_kw = *acc.peak_power_w / 1000.0; }

        if (rec.covered_ms <= 0) {
            rec.quality = WindowQuality::invalid;
        } else {
            const double covered_hours = static_cast<double>(rec.covered_ms) / ms_per_hour;
            rec.integrated_energy_wh = acc.demand_wh_sum;
            rec.average_demand_kw = (acc.demand_wh_sum / covered_hours) / 1000.0;
            rec.net_average_power_kw = (acc.net_wh_sum / covered_hours) / 1000.0;

            const bool clean = !rec.anomalies.has_gap && !rec.anomalies.has_reboot &&
                !rec.anomalies.has_clock_jump && !rec.anomalies.has_untrusted_utc &&
                !rec.anomalies.has_binding_mismatch && !rec.anomalies.has_invalid_sample;
            rec.quality = (clean && rec.coverage_ratio + 1e-12 >= policy.min_coverage_ratio)
                ? WindowQuality::complete
                : WindowQuality::partial;
        }
        report.windows.push_back(rec);
    }
    return report;
}

EnergyLedgerReport evaluate_energy_ledger(std::uint32_t expected_device_id,
    std::uint64_t expected_config_revision, std::uint64_t expected_identity_generation,
    EnergyLedgerPolicy policy, std::span<const EnergyCounterSample> samples) {
    EnergyLedgerReport report;
    if (expected_device_id == 0 || expected_config_revision == 0 || expected_identity_generation == 0) {
        report.error = LedgerError::invalid_binding;
        return report;
    }
    if (!ledger_policy_valid(policy)) {
        report.error = LedgerError::invalid_policy;
        return report;
    }
    if (samples.size() > max_energy_samples_per_eval) {
        report.error = LedgerError::capacity_exceeded;
        return report;
    }

    std::map<std::int64_t, LedgerAccumulator> buckets;
    auto bucket_for = [&](std::int64_t utc_ms) -> LedgerAccumulator& {
        const auto start = align_window_start(utc_ms, policy.window_duration_ms);
        auto& acc = buckets[start];
        acc.start_utc_ms = start;
        acc.end_utc_ms = start + policy.window_duration_ms;
        return acc;
    };

    const EnergyCounterSample* previous_valid = nullptr;
    for (const auto& sample : samples) {
        if (!sample.utc.valid()) {
            if (previous_valid) {
                bucket_for(previous_valid->utc.utc_ms).anomalies.has_untrusted_utc = true;
                bucket_for(previous_valid->utc.utc_ms).anomalies.has_gap = true;
            }
            previous_valid = nullptr;
            continue;
        }

        auto& current_bucket = bucket_for(sample.utc.utc_ms);
        if (!binding_matches_series(sample.binding, expected_device_id, expected_config_revision,
                expected_identity_generation)) {
            current_bucket.anomalies.has_binding_mismatch = true;
            current_bucket.anomalies.has_gap = true;
            previous_valid = nullptr;
            continue;
        }
        if (sample.quality != domain::PointQuality::good || !sample.cumulative_energy_wh ||
            !std::isfinite(*sample.cumulative_energy_wh) || *sample.cumulative_energy_wh < 0.0) {
            current_bucket.anomalies.has_invalid_sample = true;
            current_bucket.anomalies.has_gap = true;
            previous_valid = nullptr;
            continue;
        }
        if (policy.rollover_modulus_wh && *sample.cumulative_energy_wh >= *policy.rollover_modulus_wh) {
            current_bucket.anomalies.has_invalid_sample = true;
            current_bucket.anomalies.has_gap = true;
            previous_valid = nullptr;
            continue;
        }

        const double curr_wh = *sample.cumulative_energy_wh;
        if (!current_bucket.start_counter_wh) { current_bucket.start_counter_wh = curr_wh; }
        current_bucket.end_counter_wh = curr_wh;

        if (previous_valid) {
            auto& prev_bucket = bucket_for(previous_valid->utc.utc_ms);
            const bool epoch_changed = sample.binding.runtime_epoch != previous_valid->binding.runtime_epoch;
            const bool gen_changed = sample.utc.clock_generation != previous_valid->utc.clock_generation;
            const auto dt_utc_ms = sample.utc.utc_ms - previous_valid->utc.utc_ms;
            const auto dt_mono_ms = duration_cast<milliseconds>(
                sample.monotonic_at - previous_valid->monotonic_at).count();

            if (epoch_changed) {
                prev_bucket.anomalies.has_reboot = true;
                current_bucket.anomalies.has_reboot = true;
            }
            if (gen_changed || dt_utc_ms <= 0 ||
                (!epoch_changed && (dt_mono_ms <= 0 || std::abs(dt_utc_ms - dt_mono_ms) > policy.max_clock_drift_ms))) {
                prev_bucket.anomalies.has_clock_jump = true;
                current_bucket.anomalies.has_clock_jump = true;
                ++current_bucket.discontinuity_events;
                ++report.total_discontinuities;
                previous_valid = &sample;
                continue;
            }

            const bool large_gap = dt_utc_ms > policy.max_sample_gap_ms;
            if (large_gap) {
                prev_bucket.anomalies.has_gap = true;
                current_bucket.anomalies.has_gap = true;
            }

            const double prev_wh = *previous_valid->cumulative_energy_wh;
            std::optional<double> step_delta;
            if (curr_wh >= prev_wh) {
                const double raw_delta = curr_wh - prev_wh;
                if (raw_delta <= policy.max_plausible_step_wh) {
                    step_delta = raw_delta;
                } else {
                    ++current_bucket.discontinuity_events;
                    ++report.total_discontinuities;
                }
            } else {
                // Counter decreased: distinguish rollover from counter reset / discontinuity.
                bool handled = false;
                if (policy.rollover_modulus_wh) {
                    const double mod = *policy.rollover_modulus_wh;
                    const double wrapped = (mod - prev_wh) + curr_wh;
                    if (prev_wh >= (mod - policy.rollover_near_modulus_margin_wh) &&
                        wrapped >= 0.0 && wrapped <= policy.max_plausible_step_wh) {
                        step_delta = wrapped;
                        ++current_bucket.rollover_events;
                        ++report.total_rollovers;
                        handled = true;
                    }
                }
                if (!handled) {
                    if (policy.allow_reset_post_delta && !large_gap && !epoch_changed &&
                        curr_wh <= policy.max_plausible_step_wh) {
                        step_delta = curr_wh;
                        ++current_bucket.counter_reset_events;
                        ++report.total_counter_resets;
                    } else {
                        ++current_bucket.discontinuity_events;
                        ++report.total_discontinuities;
                    }
                }
            }

            if (step_delta) {
                // Attribute counter delta proportionally across UTC windows spanned by [t0, t1].
                const std::int64_t t0 = previous_valid->utc.utc_ms;
                const std::int64_t t1 = sample.utc.utc_ms;
                const double total_span = static_cast<double>(t1 - t0);
                std::int64_t cursor = t0;
                while (cursor < t1) {
                    auto& seg_bucket = bucket_for(cursor);
                    const std::int64_t seg_end = std::min(t1, seg_bucket.end_utc_ms);
                    const double share = static_cast<double>(seg_end - cursor) / total_span;
                    seg_bucket.delta_wh_sum += (*step_delta) * share;
                    ++seg_bucket.valid_steps;
                    cursor = seg_end;
                }
            }
        }
        previous_valid = &sample;
    }

    report.windows.reserve(buckets.size());
    for (const auto& [start, acc] : buckets) {
        EnergyLedgerWindow rec;
        rec.start_utc_ms = acc.start_utc_ms;
        rec.end_utc_ms = acc.end_utc_ms;
        rec.anomalies = acc.anomalies;
        rec.start_counter_wh = acc.start_counter_wh;
        rec.end_counter_wh = acc.end_counter_wh;
        rec.valid_steps = acc.valid_steps;
        rec.rollover_events = acc.rollover_events;
        rec.counter_reset_events = acc.counter_reset_events;
        rec.discontinuity_events = acc.discontinuity_events;

        if (acc.valid_steps == 0) {
            rec.quality = WindowQuality::invalid;
        } else {
            rec.delta_energy_wh = acc.delta_wh_sum;
            const bool clean = !rec.anomalies.has_gap && !rec.anomalies.has_reboot &&
                !rec.anomalies.has_clock_jump && !rec.anomalies.has_untrusted_utc &&
                !rec.anomalies.has_binding_mismatch && !rec.anomalies.has_invalid_sample &&
                rec.counter_reset_events == 0 && rec.discontinuity_events == 0;
            rec.quality = clean ? WindowQuality::complete : WindowQuality::partial;
        }
        report.windows.push_back(rec);
    }
    return report;
}

EnergyReconciliationResult reconcile_energy_with_power(const EnergyLedgerWindow& ledger_window,
    const DemandWindowRecord& demand_window, EnergyReconciliationPolicy policy) {
    EnergyReconciliationResult out;
    if (ledger_window.start_utc_ms != demand_window.start_utc_ms ||
        ledger_window.end_utc_ms != demand_window.end_utc_ms ||
        !ledger_window.delta_energy_wh || !demand_window.integrated_energy_wh ||
        ledger_window.quality == WindowQuality::invalid ||
        demand_window.quality == WindowQuality::invalid) {
        return out;
    }
    out.comparable = true;
    out.meter_delta_wh = *ledger_window.delta_energy_wh;
    out.integrated_energy_wh = *demand_window.integrated_energy_wh;
    out.discrepancy_wh = *out.integrated_energy_wh - *out.meter_delta_wh;

    const double abs_diff = std::abs(*out.discrepancy_wh);
    const double scale = std::max(std::abs(*out.meter_delta_wh), std::abs(*out.integrated_energy_wh));
    if (scale > 0.0) { out.relative_error = abs_diff / scale; }
    else { out.relative_error = 0.0; }

    const double allowed = std::max(policy.min_absolute_tolerance_wh, scale * policy.max_relative_error);
    out.reconciled = abs_diff <= allowed + 1e-9;
    return out;
}

std::string_view to_string(WindowQuality q) noexcept {
    switch (q) {
        case WindowQuality::complete: return "complete";
        case WindowQuality::partial: return "partial";
        case WindowQuality::invalid: return "invalid";
    }
    return "invalid";
}

std::string_view to_string(LedgerError err) noexcept {
    switch (err) {
        case LedgerError::invalid_policy: return "invalid_policy";
        case LedgerError::invalid_binding: return "invalid_binding";
        case LedgerError::capacity_exceeded: return "capacity_exceeded";
    }
    return "invalid_policy";
}

std::string_view to_string(EnergyEventKind kind) noexcept {
    switch (kind) {
        case EnergyEventKind::normal: return "normal";
        case EnergyEventKind::rollover: return "rollover";
        case EnergyEventKind::counter_reset: return "counter_reset";
        case EnergyEventKind::discontinuity: return "discontinuity";
    }
    return "discontinuity";
}

}  // namespace sbk::edge::analytics
