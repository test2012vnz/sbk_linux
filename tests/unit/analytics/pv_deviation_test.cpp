#include <sbk_edge/analytics/pv_deviation.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

namespace sbk::edge::analytics {
namespace {
using namespace std::chrono_literals;
using Clock = domain::DeviceSnapshot::TimePoint;

constexpr domain::RuntimeEpoch epoch_a{1, 100};
constexpr domain::RuntimeEpoch epoch_b{2, 200};
constexpr std::uint64_t rev_1 = 7;

domain::DeviceSnapshotBinding make_binding(std::uint32_t id, domain::RuntimeEpoch ep = epoch_a,
    std::uint64_t rev = rev_1, std::uint64_t gen = 1) {
    return {ep, id, rev, gen};
}

std::shared_ptr<const domain::DeviceSnapshot> make_power_snapshot(domain::DeviceSnapshotBinding binding,
    std::uint64_t seq, Clock sampled_at, Clock now, std::optional<double> watts,
    domain::PointQuality quality = domain::PointQuality::good,
    domain::PointKey key = {domain::PointId::active_power_total, 0}) {
    std::vector<domain::PointSample> samples;
    domain::PointReading reading;
    reading.quality = quality;
    reading.value = watts;
    reading.sampled_at = sampled_at;
    samples.push_back({key, reading});
    auto built = domain::build_device_snapshot({1, binding, seq}, sampled_at, now, std::move(samples), 8);
    EXPECT_TRUE(built.snapshot != nullptr);
    return std::move(built.snapshot);
}

PvSuppressionEvidence make_suppression(domain::DeviceSnapshotBinding binding, Clock now,
    PvSuppressionState state = PvSuppressionState::normal, Clock::duration ttl = 2s) {
    return {state, binding, now, now + ttl};
}

TEST(PvDeviationTest, PlanOracleNormalizedPeersAndIsolatedGroup) {
    const Clock now = Clock{} + 10s;
    const auto s_a = make_power_snapshot(make_binding(1), 1, now - 100ms, now, 8'000.0);
    const auto s_b = make_power_snapshot(make_binding(2), 1, now - 120ms, now, 16'000.0);
    const auto s_c = make_power_snapshot(make_binding(3), 1, now - 80ms, now, 32'000.0);
    const auto s_d = make_power_snapshot(make_binding(4), 1, now - 90ms, now, 10'000.0);
    const auto s_e = make_power_snapshot(make_binding(5), 1, now - 90ms, now, 16'000.0);

    const std::vector<PvInverterInput> inputs{
        {{1, "array_a", 10.0}, make_binding(1), {domain::PointId::active_power_total, 0}, false, s_a.get(),
            make_suppression(make_binding(1), now)},
        {{2, "array_a", 20.0}, make_binding(2), {domain::PointId::active_power_total, 0}, false, s_b.get(),
            make_suppression(make_binding(2), now)},
        {{3, "array_a", 40.0}, make_binding(3), {domain::PointId::active_power_total, 0}, false, s_c.get(),
            make_suppression(make_binding(3), now)},
        {{4, "array_a", 20.0}, make_binding(4), {domain::PointId::active_power_total, 0}, false, s_d.get(),
            make_suppression(make_binding(4), now)},
        {{5, "array_b", 20.0}, make_binding(5), {domain::PointId::active_power_total, 0}, false, s_e.get(),
            make_suppression(make_binding(5), now)},
    };

    const auto report = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, inputs);
    ASSERT_FALSE(report.error.has_value());
    ASSERT_EQ(report.assessments.size(), 5U);

    for (std::size_t idx = 0; idx < 3; ++idx) {
        EXPECT_EQ(report.assessments[idx].status, PvDeviationStatus::within_threshold);
        EXPECT_EQ(report.assessments[idx].reason, PvDeviationReason::none);
        ASSERT_TRUE(report.assessments[idx].normalized_ratio_kw_per_kwp.has_value());
        EXPECT_NEAR(*report.assessments[idx].normalized_ratio_kw_per_kwp, 0.80, 1e-9);
        ASSERT_TRUE(report.assessments[idx].peer_reference_ratio_kw_per_kwp.has_value());
        EXPECT_NEAR(*report.assessments[idx].peer_reference_ratio_kw_per_kwp, 0.80, 1e-9);
        EXPECT_EQ(report.assessments[idx].valid_peer_count, 3U);
    }

    const auto& d = report.assessments[3];
    EXPECT_EQ(d.status, PvDeviationStatus::deviation);
    EXPECT_EQ(d.reason, PvDeviationReason::below_peer_median);
    ASSERT_TRUE(d.active_power_kw.has_value());
    EXPECT_NEAR(*d.active_power_kw, 10.0, 1e-9);
    ASSERT_TRUE(d.normalized_ratio_kw_per_kwp.has_value());
    EXPECT_NEAR(*d.normalized_ratio_kw_per_kwp, 0.50, 1e-9);
    ASSERT_TRUE(d.peer_reference_ratio_kw_per_kwp.has_value());
    EXPECT_NEAR(*d.peer_reference_ratio_kw_per_kwp, 0.80, 1e-9);
    ASSERT_TRUE(d.relative_deviation.has_value());
    EXPECT_NEAR(*d.relative_deviation, -0.375, 1e-9);
    EXPECT_EQ(d.valid_peer_count, 3U);

    const auto& e = report.assessments[4];
    EXPECT_EQ(e.status, PvDeviationStatus::unavailable);
    EXPECT_EQ(e.reason, PvDeviationReason::insufficient_peers);
    EXPECT_EQ(e.valid_peer_count, 0U);
}

TEST(PvDeviationTest, ExactThresholdBoundaryAndZeroGoodBehavior) {
    const Clock now = Clock{} + 20s;
    const auto s1 = make_power_snapshot(make_binding(1), 1, now, now, 16'000.0);
    const auto s2 = make_power_snapshot(make_binding(2), 1, now, now, 16'000.0);
    const auto s3 = make_power_snapshot(make_binding(3), 1, now, now, 16'000.0);
    const auto s_exact_low = make_power_snapshot(make_binding(4), 1, now, now, 12'800.0);   // 0.64 -> -20.0%
    const auto s_past_low = make_power_snapshot(make_binding(5), 1, now, now, 12'780.0);    // 0.639 -> -20.125%
    const auto s_exact_high = make_power_snapshot(make_binding(6), 1, now, now, 19'200.0);  // 0.96 -> +20.0%
    const auto s_past_high = make_power_snapshot(make_binding(7), 1, now, now, 19'220.0);   // 0.961 -> +20.125%
    const auto s_zero = make_power_snapshot(make_binding(8), 1, now, now, 0.0);             // 0.0 GOOD -> -100%

    const auto eval_subject = [&](std::uint32_t id, const std::shared_ptr<const domain::DeviceSnapshot>& subj) {
        const std::vector<PvInverterInput> inputs{
            {{1, "g", 20.0}, make_binding(1), {domain::PointId::active_power_total, 0}, false, s1.get(),
                make_suppression(make_binding(1), now)},
            {{2, "g", 20.0}, make_binding(2), {domain::PointId::active_power_total, 0}, false, s2.get(),
                make_suppression(make_binding(2), now)},
            {{3, "g", 20.0}, make_binding(3), {domain::PointId::active_power_total, 0}, false, s3.get(),
                make_suppression(make_binding(3), now)},
            {{id, "g", 20.0}, make_binding(id), {domain::PointId::active_power_total, 0}, false, subj.get(),
                make_suppression(make_binding(id), now)},
        };
        return evaluate_pv_deviation({epoch_a, rev_1}, now, {}, inputs).assessments[3];
    };

    EXPECT_EQ(eval_subject(4, s_exact_low).status, PvDeviationStatus::within_threshold);
    EXPECT_EQ(eval_subject(5, s_past_low).status, PvDeviationStatus::deviation);
    EXPECT_EQ(eval_subject(5, s_past_low).reason, PvDeviationReason::below_peer_median);
    EXPECT_EQ(eval_subject(6, s_exact_high).status, PvDeviationStatus::within_threshold);
    EXPECT_EQ(eval_subject(7, s_past_high).status, PvDeviationStatus::deviation);
    EXPECT_EQ(eval_subject(7, s_past_high).reason, PvDeviationReason::above_peer_median);

    const auto zero_res = eval_subject(8, s_zero);
    EXPECT_EQ(zero_res.status, PvDeviationStatus::deviation);
    EXPECT_EQ(zero_res.reason, PvDeviationReason::below_peer_median);
    ASSERT_TRUE(zero_res.active_power_kw.has_value());
    EXPECT_DOUBLE_EQ(*zero_res.active_power_kw, 0.0);
    ASSERT_TRUE(zero_res.relative_deviation.has_value());
    EXPECT_NEAR(*zero_res.relative_deviation, -1.0, 1e-9);
}

TEST(PvDeviationTest, LowIrradianceBlocksConclusionEvenForZeroPower) {
    const Clock now = Clock{} + 30s;
    const auto s1 = make_power_snapshot(make_binding(1), 1, now, now, 3'000.0);  // 0.15 kW/kWp
    const auto s2 = make_power_snapshot(make_binding(2), 1, now, now, 3'000.0);
    const auto s3 = make_power_snapshot(make_binding(3), 1, now, now, 3'000.0);
    const auto s4 = make_power_snapshot(make_binding(4), 1, now, now, 0.0);

    const std::vector<PvInverterInput> inputs{
        {{1, "g", 20.0}, make_binding(1), {domain::PointId::active_power_total, 0}, false, s1.get(),
            make_suppression(make_binding(1), now)},
        {{2, "g", 20.0}, make_binding(2), {domain::PointId::active_power_total, 0}, false, s2.get(),
            make_suppression(make_binding(2), now)},
        {{3, "g", 20.0}, make_binding(3), {domain::PointId::active_power_total, 0}, false, s3.get(),
            make_suppression(make_binding(3), now)},
        {{4, "g", 20.0}, make_binding(4), {domain::PointId::active_power_total, 0}, false, s4.get(),
            make_suppression(make_binding(4), now)},
    };
    const auto report = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, inputs);
    ASSERT_FALSE(report.error.has_value());
    for (const auto& row : report.assessments) {
        EXPECT_EQ(row.status, PvDeviationStatus::unavailable);
        EXPECT_EQ(row.reason, PvDeviationReason::low_irradiance_reference);
    }
}

TEST(PvDeviationTest, SuppressionCurtailmentMaintenanceAndMissingEvidence) {
    const Clock now = Clock{} + 40s;
    std::vector<std::shared_ptr<const domain::DeviceSnapshot>> snaps;
    for (std::uint32_t id = 1; id <= 6; ++id) {
        snaps.push_back(make_power_snapshot(make_binding(id), 1, now, now, id == 4 ? 10'000.0 : 16'000.0));
    }

    auto make_inputs = [&](PvSuppressionState d_state, std::optional<PvSuppressionEvidence> e_supp) {
        return std::vector<PvInverterInput>{
            {{1, "g", 20.0}, make_binding(1), {domain::PointId::active_power_total, 0}, false, snaps[0].get(),
                make_suppression(make_binding(1), now)},
            {{2, "g", 20.0}, make_binding(2), {domain::PointId::active_power_total, 0}, false, snaps[1].get(),
                make_suppression(make_binding(2), now)},
            {{3, "g", 20.0}, make_binding(3), {domain::PointId::active_power_total, 0}, false, snaps[2].get(),
                make_suppression(make_binding(3), now)},
            {{4, "g", 20.0}, make_binding(4), {domain::PointId::active_power_total, 0}, false, snaps[3].get(),
                make_suppression(make_binding(4), now, d_state)},
            {{5, "g", 20.0}, make_binding(5), {domain::PointId::active_power_total, 0}, false, snaps[4].get(),
                e_supp},
            {{6, "g", 20.0}, make_binding(6), {domain::PointId::active_power_total, 0}, false, snaps[5].get(),
                make_suppression(make_binding(6), now)},
        };
    };

    // Device 4 curtailed, device 5 missing suppression -> excluded and unavailable; 1,2,3,6 have 3 peers each.
    const auto report = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, make_inputs(PvSuppressionState::curtailed, std::nullopt));
    ASSERT_FALSE(report.error.has_value());
    EXPECT_EQ(report.assessments[0].status, PvDeviationStatus::within_threshold);
    EXPECT_EQ(report.assessments[0].valid_peer_count, 3U);
    EXPECT_EQ(report.assessments[3].status, PvDeviationStatus::excluded);
    EXPECT_EQ(report.assessments[3].reason, PvDeviationReason::curtailed);
    EXPECT_EQ(report.assessments[4].status, PvDeviationStatus::unavailable);
    EXPECT_EQ(report.assessments[4].reason, PvDeviationReason::suppression_unavailable);

    // Maintenance and expired/wrong-epoch suppression fail closed.
    PvSuppressionEvidence expired = make_suppression(make_binding(5), now - 5s, PvSuppressionState::normal, 1s);
    const auto r2 = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, make_inputs(PvSuppressionState::maintenance, expired));
    EXPECT_EQ(r2.assessments[3].status, PvDeviationStatus::excluded);
    EXPECT_EQ(r2.assessments[3].reason, PvDeviationReason::maintenance);
    EXPECT_EQ(r2.assessments[4].status, PvDeviationStatus::unavailable);
    EXPECT_EQ(r2.assessments[4].reason, PvDeviationReason::suppression_unavailable);

    PvSuppressionEvidence wrong_epoch = make_suppression(make_binding(5, epoch_b), now, PvSuppressionState::normal);
    const auto r3 = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, make_inputs(PvSuppressionState::normal, wrong_epoch));
    EXPECT_EQ(r3.assessments[4].status, PvDeviationStatus::unavailable);
    EXPECT_EQ(r3.assessments[4].reason, PvDeviationReason::suppression_unavailable);

    // Active lease issued earlier (observed_at <= sample_at <= expires_at) remains valid while unexpired.
    PvSuppressionEvidence active_lease = make_suppression(make_binding(5), now - 3s, PvSuppressionState::normal, 10s);
    const auto r4 = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, make_inputs(PvSuppressionState::normal, active_lease));
    EXPECT_EQ(r4.assessments[4].status, PvDeviationStatus::within_threshold);
}

TEST(PvDeviationTest, StaleInvalidSkewBindingMetadataAndPolarityIsolation) {
    const Clock now = Clock{} + 50s;
    const auto s1 = make_power_snapshot(make_binding(1), 1, now - 50ms, now, 16'000.0);
    const auto s2 = make_power_snapshot(make_binding(2), 1, now - 60ms, now, 16'000.0);
    const auto s3 = make_power_snapshot(make_binding(3), 1, now - 40ms, now, -16'000.0);  // inverted polarity
    const auto s4 = make_power_snapshot(make_binding(4), 1, now - 50ms, now, 16'000.0);
    const auto s_stale = make_power_snapshot(make_binding(5), 1, now - 1500ms, now, 16'000.0);
    const auto s_invalid = make_power_snapshot(make_binding(6), 1, now - 50ms, now, std::nullopt, domain::PointQuality::invalid_value);
    const auto s_skew = make_power_snapshot(make_binding(7), 1, now - 800ms, now, 16'000.0);  // fresh (<1000ms) but skewed (>500ms from 50ms)
    const auto s_wrong_epoch = make_power_snapshot(make_binding(8, epoch_b), 1, now - 50ms, now, 16'000.0);
    const auto s_neg = make_power_snapshot(make_binding(9), 1, now - 50ms, now, -500.0);

    const std::vector<PvInverterInput> inputs{
        {{1, "g", 20.0}, make_binding(1), {domain::PointId::active_power_total, 0}, false, s1.get(),
            make_suppression(make_binding(1), now)},
        {{2, "g", 20.0}, make_binding(2), {domain::PointId::active_power_total, 0}, false, s2.get(),
            make_suppression(make_binding(2), now)},
        {{3, "g", 20.0}, make_binding(3), {domain::PointId::active_power_total, 0}, true, s3.get(),
            make_suppression(make_binding(3), now)},
        {{4, "g", 20.0}, make_binding(4), {domain::PointId::active_power_total, 0}, false, s4.get(),
            make_suppression(make_binding(4), now)},
        {{5, "g", 20.0}, make_binding(5), {domain::PointId::active_power_total, 0}, false, s_stale.get(),
            make_suppression(make_binding(5), now)},
        {{6, "g", 20.0}, make_binding(6), {domain::PointId::active_power_total, 0}, false, s_invalid.get(),
            make_suppression(make_binding(6), now)},
        {{7, "g", 20.0}, make_binding(7), {domain::PointId::active_power_total, 0}, false, s_skew.get(),
            make_suppression(make_binding(7), now)},
        {{8, "g", 20.0}, make_binding(8), {domain::PointId::active_power_total, 0}, false, s_wrong_epoch.get(),
            make_suppression(make_binding(8), now)},
        {{9, "g", 20.0}, make_binding(9), {domain::PointId::active_power_total, 0}, false, s_neg.get(),
            make_suppression(make_binding(9), now)},
        {{10, "g", std::numeric_limits<double>::quiet_NaN()}, make_binding(10), {domain::PointId::active_power_total, 0},
            false, s1.get(), make_suppression(make_binding(10), now)},
        {{11, "g", 20.0}, make_binding(11), {domain::PointId::active_power_total, 0}, false, nullptr,
            make_suppression(make_binding(11), now)},
    };

    const auto report = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, inputs);
    ASSERT_FALSE(report.error.has_value());
    for (std::size_t idx = 0; idx < 4; ++idx) {
        EXPECT_EQ(report.assessments[idx].status, PvDeviationStatus::within_threshold) << idx;
        EXPECT_EQ(report.assessments[idx].valid_peer_count, 3U) << idx;
    }
    EXPECT_EQ(report.assessments[4].reason, PvDeviationReason::stale_sample);
    EXPECT_EQ(report.assessments[5].reason, PvDeviationReason::invalid_power_sample);
    EXPECT_EQ(report.assessments[6].reason, PvDeviationReason::sample_skew);
    EXPECT_EQ(report.assessments[7].reason, PvDeviationReason::binding_mismatch);
    EXPECT_EQ(report.assessments[8].reason, PvDeviationReason::invalid_power_sample);
    EXPECT_EQ(report.assessments[9].reason, PvDeviationReason::invalid_metadata);
    EXPECT_EQ(report.assessments[10].reason, PvDeviationReason::missing_snapshot);
}

TEST(PvDeviationTest, TopLevelErrorsAndScale60Stateless) {
    const Clock now = Clock{} + 60s;
    EXPECT_EQ(evaluate_pv_deviation({{}, 1}, now, {}, {}).error, PvAnalyticsError::invalid_scope);
    EXPECT_EQ(evaluate_pv_deviation({epoch_a, 0}, now, {}, {}).error, PvAnalyticsError::invalid_scope);

    PvDeviationPolicy bad_policy;
    bad_policy.relative_deviation_threshold = 1.0;
    EXPECT_EQ(evaluate_pv_deviation({epoch_a, 1}, now, bad_policy, {}).error, PvAnalyticsError::invalid_policy);

    std::vector<std::shared_ptr<const domain::DeviceSnapshot>> snaps;
    std::vector<PvInverterInput> inputs;
    snaps.reserve(61);
    inputs.reserve(61);
    for (std::uint32_t id = 1; id <= 60; ++id) {
        const double watts = id == 60 ? 10'000.0 : 16'000.0;
        snaps.push_back(make_power_snapshot(make_binding(id), 1, now, now, watts));
        inputs.push_back({{id, "fleet", 20.0}, make_binding(id), {domain::PointId::active_power_total, 0}, false,
            snaps.back().get(), make_suppression(make_binding(id), now)});
    }

    // Repeated evaluations on 1, 5, and 60 entries are deterministic and stateless.
    for (const std::size_t count : {std::size_t{1}, std::size_t{5}, std::size_t{60}}) {
        for (int iter = 0; iter < 100; ++iter) {
            const auto report = evaluate_pv_deviation({epoch_a, rev_1}, now, {}, std::span(inputs).first(count));
            ASSERT_FALSE(report.error.has_value());
            ASSERT_EQ(report.assessments.size(), count);
            if (count == 1) {
                EXPECT_EQ(report.assessments[0].reason, PvDeviationReason::insufficient_peers);
            } else if (count == 60) {
                EXPECT_EQ(report.assessments[0].status, PvDeviationStatus::within_threshold);
                EXPECT_EQ(report.assessments[59].status, PvDeviationStatus::deviation);
                EXPECT_EQ(report.assessments[59].valid_peer_count, 59U);
            }
        }
    }

    // Duplicate ID rejected.
    auto dup = inputs;
    dup.resize(2);
    dup[1].metadata.device_id = 1;
    EXPECT_EQ(evaluate_pv_deviation({epoch_a, rev_1}, now, {}, dup).error, PvAnalyticsError::duplicate_device);

    // 61 entries rejected.
    snaps.push_back(make_power_snapshot(make_binding(61), 1, now, now, 16'000.0));
    inputs.push_back({{61, "fleet", 20.0}, make_binding(61), {domain::PointId::active_power_total, 0}, false,
        snaps.back().get(), make_suppression(make_binding(61), now)});
    EXPECT_EQ(evaluate_pv_deviation({epoch_a, rev_1}, now, {}, inputs).error, PvAnalyticsError::too_many_devices);
}

TEST(PvDeviationTest, SyntheticMpptChannelsDetectMissingAndFaultyString) {
    const Clock now = Clock{} + 70s;
    const auto binding = make_binding(42);
    std::vector<domain::PointSample> samples{
        {{domain::PointId::dc_mppt_power, 1}, {domain::PointQuality::good, 8'000.0, now}},
        {{domain::PointId::dc_mppt_power, 2}, {domain::PointQuality::good, 8'000.0, now}},
        {{domain::PointId::dc_mppt_power, 3}, {domain::PointQuality::good, 8'000.0, now}},
        {{domain::PointId::dc_mppt_power, 4}, {domain::PointQuality::good, 3'000.0, now}},
    };
    auto built = domain::build_device_snapshot({1, binding, 1}, now, now, std::move(samples), 8);
    ASSERT_TRUE(built.snapshot != nullptr);

    const std::array<std::uint16_t, 5> channels{1, 2, 3, 4, 5};  // channel 5 absent
    const auto report = evaluate_mppt_deviation(binding, now, {}, built.snapshot.get(), channels,
        make_suppression(binding, now));
    ASSERT_FALSE(report.error.has_value());
    ASSERT_EQ(report.channels.size(), 5U);
    EXPECT_EQ(report.channels[0].status, PvDeviationStatus::within_threshold);
    EXPECT_EQ(report.channels[3].status, PvDeviationStatus::deviation);
    EXPECT_EQ(report.channels[3].reason, PvDeviationReason::below_peer_median);
    EXPECT_EQ(report.channels[4].status, PvDeviationStatus::unavailable);
    EXPECT_EQ(report.channels[4].reason, PvDeviationReason::missing_power_point);

    // Missing suppression fails closed.
    const auto no_supp = evaluate_mppt_deviation(binding, now, {}, built.snapshot.get(), channels, std::nullopt);
    ASSERT_FALSE(no_supp.error.has_value());
    EXPECT_EQ(no_supp.channels[0].reason, PvDeviationReason::suppression_unavailable);
}

}  // namespace
}  // namespace sbk::edge::analytics
