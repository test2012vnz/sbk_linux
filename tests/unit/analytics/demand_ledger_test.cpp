#include <sbk_edge/analytics/demand_ledger.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <limits>
#include <vector>

namespace sbk::edge::analytics {
namespace {
using namespace std::chrono_literals;
using std::chrono::milliseconds;
using Clock = domain::DeviceSnapshot::TimePoint;

constexpr domain::RuntimeEpoch epoch_1{1, 10};
constexpr domain::RuntimeEpoch epoch_2{2, 20};
constexpr std::uint32_t meter_id = 101;
constexpr std::uint64_t cfg_rev = 5;
constexpr std::uint64_t id_gen = 1;
// 2026-12-25T00:00:00Z in ms
constexpr std::int64_t base_utc_ms = 1'798'156'800'000LL;

domain::DeviceSnapshotBinding make_binding(domain::RuntimeEpoch ep = epoch_1, std::uint32_t dev = meter_id) {
    return {ep, dev, cfg_rev, id_gen};
}

TEST(DemandLedgerTest, FifteenMinuteWindowTrapezoidalAndBoundarySplit) {
    // 15-minute window [base, base + 900s] with constant 12 kW, then ramps to 24 kW across next window.
    std::vector<DemandPowerSample> samples;
    const Clock mono0 = Clock{} + 100s;
    for (int step = 0; step <= 90; ++step) {
        const std::int64_t offset_ms = static_cast<std::int64_t>(step) * 10'000LL;  // every 10s
        const double watts = step < 90 ? 12'000.0 : 24'000.0;
        samples.push_back({make_binding(), static_cast<std::uint64_t>(step + 1),
            mono0 + milliseconds{offset_ms}, {base_utc_ms + offset_ms, 1, true},
            domain::PointQuality::good, watts});
    }
    // Add one sample 10s into the second window at 24 kW.
    samples.push_back({make_binding(), 92, mono0 + 910s, {base_utc_ms + 910'000LL, 1, true},
        domain::PointQuality::good, 24'000.0});

    const auto report = evaluate_demand_windows(meter_id, cfg_rev, id_gen, {}, samples);
    ASSERT_FALSE(report.error.has_value());
    ASSERT_EQ(report.windows.size(), 2U);

    // First window: 890s at 12 kW + 10s ramp 12->24 kW (avg 18 kW) = (890*12 + 10*18) / 3600 * 1000 Wh = 3016.6667 Wh
    const auto& w0 = report.windows[0];
    EXPECT_EQ(w0.start_utc_ms, base_utc_ms);
    EXPECT_EQ(w0.end_utc_ms, base_utc_ms + 900'000LL);
    EXPECT_EQ(w0.quality, WindowQuality::complete);
    EXPECT_EQ(w0.covered_ms, 900'000LL);
    EXPECT_EQ(w0.missing_ms, 0LL);
    EXPECT_NEAR(w0.coverage_ratio, 1.0, 1e-9);
    ASSERT_TRUE(w0.integrated_energy_wh.has_value());
    EXPECT_NEAR(*w0.integrated_energy_wh, (890.0 * 12'000.0 + 10.0 * 18'000.0) / 3600.0, 1e-6);
    ASSERT_TRUE(w0.average_demand_kw.has_value());
    EXPECT_NEAR(*w0.average_demand_kw, ((890.0 * 12.0 + 10.0 * 18.0) / 900.0), 1e-6);

    // Second window: only 10s covered -> partial (coverage 10/900 < 0.80), avg 24 kW.
    const auto& w1 = report.windows[1];
    EXPECT_EQ(w1.quality, WindowQuality::partial);
    EXPECT_EQ(w1.covered_ms, 10'000LL);
    ASSERT_TRUE(w1.average_demand_kw.has_value());
    EXPECT_NEAR(*w1.average_demand_kw, 24.0, 1e-6);
}

TEST(DemandLedgerTest, RebootClockJumpAndMissingSamplesNeverSynthesizeZero) {
    const Clock mono0 = Clock{} + 10s;
    std::vector<DemandPowerSample> samples;

    // Window 0: reboot mid-window (epoch_1 -> epoch_2)
    samples.push_back({make_binding(epoch_1), 1, mono0, {base_utc_ms, 1, true}, domain::PointQuality::good, 10'000.0});
    samples.push_back({make_binding(epoch_1), 2, mono0 + 10s, {base_utc_ms + 10'000LL, 1, true}, domain::PointQuality::good, 10'000.0});
    // Reboot: monotonic resets, epoch changes.
    samples.push_back({make_binding(epoch_2), 1, Clock{} + 2s, {base_utc_ms + 30'000LL, 1, true}, domain::PointQuality::good, 10'000.0});
    samples.push_back({make_binding(epoch_2), 2, Clock{} + 12s, {base_utc_ms + 40'000LL, 1, true}, domain::PointQuality::good, 10'000.0});

    // Window 1: UTC clock jump (generation 1 -> 2)
    const std::int64_t w1_start = base_utc_ms + 900'000LL;
    samples.push_back({make_binding(epoch_2), 3, Clock{} + 902s, {w1_start, 1, true}, domain::PointQuality::good, 20'000.0});
    samples.push_back({make_binding(epoch_2), 4, Clock{} + 912s, {w1_start + 15'000LL, 2, true}, domain::PointQuality::good, 20'000.0});

    // Window 2: only stale / untrusted samples -> must stay invalid with nullopt (never 0.0!).
    const std::int64_t w2_start = base_utc_ms + 1'800'000LL;
    samples.push_back({make_binding(epoch_2), 5, Clock{} + 1802s, {w2_start, 2, true}, domain::PointQuality::stale, std::nullopt});
    samples.push_back({make_binding(epoch_2), 6, Clock{} + 1812s, {w2_start + 10'000LL, 2, false}, domain::PointQuality::good, 5'000.0});

    const auto report = evaluate_demand_windows(meter_id, cfg_rev, id_gen, {}, samples);
    ASSERT_FALSE(report.error.has_value());
    ASSERT_EQ(report.windows.size(), 3U);
    EXPECT_EQ(report.reboot_transitions, 1U);
    EXPECT_GE(report.clock_jump_transitions, 1U);
    EXPECT_EQ(report.rejected_untrusted_utc, 1U);
    EXPECT_EQ(report.rejected_invalid_quality, 1U);

    // Window 0: only 20s valid (not 40s!), reboot flagged, partial.
    EXPECT_EQ(report.windows[0].quality, WindowQuality::partial);
    EXPECT_TRUE(report.windows[0].anomalies.has_reboot);
    EXPECT_EQ(report.windows[0].covered_ms, 20'000LL);
    ASSERT_TRUE(report.windows[0].average_demand_kw.has_value());
    EXPECT_NEAR(*report.windows[0].average_demand_kw, 10.0, 1e-6);

    // Window 1: clock jump broke the only interval -> covered_ms == 0 -> invalid, no fake 0.0!
    EXPECT_EQ(report.windows[1].quality, WindowQuality::invalid);
    EXPECT_TRUE(report.windows[1].anomalies.has_clock_jump);
    EXPECT_FALSE(report.windows[1].average_demand_kw.has_value());
    EXPECT_FALSE(report.windows[1].integrated_energy_wh.has_value());

    // Window 2: invalid sample -> invalid, nullopt!
    EXPECT_EQ(report.windows[2].quality, WindowQuality::invalid);
    EXPECT_TRUE(report.windows[2].anomalies.has_invalid_sample);
    EXPECT_FALSE(report.windows[2].average_demand_kw.has_value());
}

TEST(DemandLedgerTest, ImportOnlyDemandClampsExportWhileKeepingNetPower) {
    DemandWindowPolicy policy;
    policy.window_duration_ms = 60'000;
    policy.max_sample_gap_ms = 30'000;
    policy.import_only_demand = true;

    const Clock mono0 = Clock{} + 5s;
    const std::vector<DemandPowerSample> samples{
        {make_binding(), 1, mono0, {base_utc_ms, 1, true}, domain::PointQuality::good, -10'000.0},
        {make_binding(), 2, mono0 + 30s, {base_utc_ms + 30'000LL, 1, true}, domain::PointQuality::good, -10'000.0},
        {make_binding(), 3, mono0 + 60s, {base_utc_ms + 60'000LL, 1, true}, domain::PointQuality::good, 10'000.0},
    };
    const auto report = evaluate_demand_windows(meter_id, cfg_rev, id_gen, policy, samples);
    ASSERT_FALSE(report.error.has_value());
    ASSERT_EQ(report.windows.size(), 2U);
    const auto& w0 = report.windows[0];
    EXPECT_EQ(w0.quality, WindowQuality::complete);
    // First 30s: demand 0 kW, net -10 kW; second 30s: linear ramp demand 0->10 kW (avg 5 kW), net -10->10 (avg 0 kW).
    ASSERT_TRUE(w0.average_demand_kw.has_value());
    EXPECT_NEAR(*w0.average_demand_kw, 2.5, 1e-6);
    ASSERT_TRUE(w0.net_average_power_kw.has_value());
    EXPECT_NEAR(*w0.net_average_power_kw, -5.0, 1e-6);
}

TEST(DemandLedgerTest, EnergyCounterRolloverResetAndDiscontinuity) {
    EnergyLedgerPolicy policy;
    policy.window_duration_ms = 900'000;
    policy.max_sample_gap_ms = 60'000;
    policy.max_plausible_step_wh = 50'000.0;
    policy.rollover_modulus_wh = 1'000'000.0;
    policy.rollover_near_modulus_margin_wh = 50'000.0;

    const Clock mono0 = Clock{} + 10s;
    // Case A: clean rollover 998,500 -> 999,500 (+1000 Wh) -> 500 (+1000 Wh) = exact 2000 Wh.
    const std::vector<EnergyCounterSample> rollover_samples{
        {make_binding(), 1, mono0, {base_utc_ms, 1, true}, domain::PointQuality::good, 998'500.0},
        {make_binding(), 2, mono0 + 30s, {base_utc_ms + 30'000LL, 1, true}, domain::PointQuality::good, 999'500.0},
        {make_binding(), 3, mono0 + 60s, {base_utc_ms + 60'000LL, 1, true}, domain::PointQuality::good, 500.0},
    };
    const auto r_roll = evaluate_energy_ledger(meter_id, cfg_rev, id_gen, policy, rollover_samples);
    ASSERT_FALSE(r_roll.error.has_value());
    ASSERT_EQ(r_roll.windows.size(), 1U);
    EXPECT_EQ(r_roll.total_rollovers, 1U);
    EXPECT_EQ(r_roll.windows[0].rollover_events, 1U);
    EXPECT_EQ(r_roll.windows[0].quality, WindowQuality::complete);
    ASSERT_TRUE(r_roll.windows[0].delta_energy_wh.has_value());
    EXPECT_NEAR(*r_roll.windows[0].delta_energy_wh, 2000.0, 1e-6);

    // Case B: daily counter reset 40,000 -> 200 Wh in 30s -> partial with post-reset 200 Wh.
    const std::vector<EnergyCounterSample> reset_samples{
        {make_binding(), 1, mono0, {base_utc_ms, 1, true}, domain::PointQuality::good, 40'000.0},
        {make_binding(), 2, mono0 + 30s, {base_utc_ms + 30'000LL, 1, true}, domain::PointQuality::good, 200.0},
    };
    const auto r_reset = evaluate_energy_ledger(meter_id, cfg_rev, id_gen, policy, reset_samples);
    ASSERT_FALSE(r_reset.error.has_value());
    ASSERT_EQ(r_reset.windows.size(), 1U);
    EXPECT_EQ(r_reset.total_counter_resets, 1U);
    EXPECT_EQ(r_reset.windows[0].quality, WindowQuality::partial);
    ASSERT_TRUE(r_reset.windows[0].delta_energy_wh.has_value());
    EXPECT_NEAR(*r_reset.windows[0].delta_energy_wh, 200.0, 1e-6);

    // Case C: implausible jump (+200,000 Wh > 50,000 Wh) -> discontinuity, invalid (no fake delta!).
    const std::vector<EnergyCounterSample> jump_samples{
        {make_binding(), 1, mono0, {base_utc_ms, 1, true}, domain::PointQuality::good, 10'000.0},
        {make_binding(), 2, mono0 + 30s, {base_utc_ms + 30'000LL, 1, true}, domain::PointQuality::good, 210'000.0},
    };
    const auto r_jump = evaluate_energy_ledger(meter_id, cfg_rev, id_gen, policy, jump_samples);
    ASSERT_FALSE(r_jump.error.has_value());
    ASSERT_EQ(r_jump.windows.size(), 1U);
    EXPECT_EQ(r_jump.total_discontinuities, 1U);
    EXPECT_EQ(r_jump.windows[0].quality, WindowQuality::invalid);
    EXPECT_FALSE(r_jump.windows[0].delta_energy_wh.has_value());
}

TEST(DemandLedgerTest, ReconcilesPm5300MeterCounterAgainstPowerIntegration) {
    // Realistic 15-minute PM5300 fixture: 18 kW steady import -> exact 4,500 Wh.
    // Meter counter has +0.5% metering offset (4,522.5 Wh) -> reconciles within 2%.
    // Corrupt meter counter (+10% offset = 4,950 Wh) -> fails reconciliation.
    const Clock mono0 = Clock{} + 50s;
    std::vector<DemandPowerSample> power_samples;
    std::vector<EnergyCounterSample> good_meter;
    std::vector<EnergyCounterSample> drifted_meter;

    for (int step = 0; step <= 90; ++step) {
        const std::int64_t off_ms = static_cast<std::int64_t>(step) * 10'000LL;
        const double expected_wh = (18'000.0 * static_cast<double>(off_ms)) / 3'600'000.0;
        power_samples.push_back({make_binding(), static_cast<std::uint64_t>(step + 1),
            mono0 + milliseconds{off_ms}, {base_utc_ms + off_ms, 1, true},
            domain::PointQuality::good, 18'000.0});
        good_meter.push_back({make_binding(), static_cast<std::uint64_t>(step + 1),
            mono0 + milliseconds{off_ms}, {base_utc_ms + off_ms, 1, true},
            domain::PointQuality::good, 100'000.0 + expected_wh * 1.005});
        drifted_meter.push_back({make_binding(), static_cast<std::uint64_t>(step + 1),
            mono0 + milliseconds{off_ms}, {base_utc_ms + off_ms, 1, true},
            domain::PointQuality::good, 100'000.0 + expected_wh * 1.10});
    }

    const auto dem = evaluate_demand_windows(meter_id, cfg_rev, id_gen, {}, power_samples);
    const auto led_ok = evaluate_energy_ledger(meter_id, cfg_rev, id_gen, {}, good_meter);
    const auto led_bad = evaluate_energy_ledger(meter_id, cfg_rev, id_gen, {}, drifted_meter);
    ASSERT_FALSE(dem.error.has_value());
    ASSERT_FALSE(led_ok.error.has_value());
    ASSERT_FALSE(led_bad.error.has_value());
    EXPECT_EQ(dem.windows[0].quality, WindowQuality::complete);
    EXPECT_EQ(led_ok.windows[0].quality, WindowQuality::complete);

    const auto ok_rec = reconcile_energy_with_power(led_ok.windows[0], dem.windows[0]);
    EXPECT_TRUE(ok_rec.comparable);
    EXPECT_TRUE(ok_rec.reconciled);
    ASSERT_TRUE(ok_rec.relative_error.has_value());
    EXPECT_LT(*ok_rec.relative_error, 0.01);

    const auto bad_rec = reconcile_energy_with_power(led_bad.windows[0], dem.windows[0]);
    EXPECT_TRUE(bad_rec.comparable);
    EXPECT_FALSE(bad_rec.reconciled);
    ASSERT_TRUE(bad_rec.relative_error.has_value());
    EXPECT_GT(*bad_rec.relative_error, 0.08);
}

TEST(DemandLedgerTest, RejectsInvalidPolicyAndBinding) {
    DemandWindowPolicy bad_dem;
    bad_dem.window_duration_ms = 700'000;  // does not divide 3,600,000 ms
    EXPECT_EQ(evaluate_demand_windows(meter_id, cfg_rev, id_gen, bad_dem, {}).error, LedgerError::invalid_policy);
    EXPECT_EQ(evaluate_demand_windows(0, cfg_rev, id_gen, {}, {}).error, LedgerError::invalid_binding);

    EnergyLedgerPolicy bad_led;
    bad_led.max_plausible_step_wh = 0.0;
    EXPECT_EQ(evaluate_energy_ledger(meter_id, cfg_rev, id_gen, bad_led, {}).error, LedgerError::invalid_policy);
    EXPECT_EQ(evaluate_energy_ledger(meter_id, 0, id_gen, {}, {}).error, LedgerError::invalid_binding);
}

}  // namespace
}  // namespace sbk::edge::analytics
