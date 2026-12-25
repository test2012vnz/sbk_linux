#include <sbk_edge/control/reactive_pq.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <vector>

namespace sbk::edge::control {
namespace {
using namespace std::chrono_literals;
using Clock = domain::DeviceSnapshot::TimePoint;

constexpr domain::RuntimeEpoch epoch_1{1, 42};
constexpr domain::RuntimeEpoch epoch_2{2, 99};

SiteControlAuthority make_authority(domain::RuntimeEpoch ep = epoch_1, std::uint64_t rev = 1) {
    return {ep, rev, 1, 1};
}

domain::DeviceSnapshotBinding make_binding(std::uint32_t id, domain::RuntimeEpoch ep = epoch_1) {
    return {ep, id, 1, 1};
}

std::shared_ptr<const domain::DeviceSnapshot> make_pq_snap(domain::DeviceSnapshotBinding binding,
    std::uint64_t seq, Clock sampled_at, Clock now, double p_w, double q_var,
    domain::PointQuality quality = domain::PointQuality::good) {
    std::vector<domain::PointSample> samples{
        {{domain::PointId::active_power_total, 0}, {quality, quality == domain::PointQuality::good ? std::optional{p_w} : std::nullopt, sampled_at}},
        {{domain::PointId::reactive_power_total, 0}, {quality, quality == domain::PointQuality::good ? std::optional{q_var} : std::nullopt, sampled_at}},
    };
    auto built = domain::build_device_snapshot({1, binding, seq}, sampled_at, now, std::move(samples), 8);
    EXPECT_TRUE(built.snapshot != nullptr);
    return std::move(built.snapshot);
}

TEST(ReactivePqTest, CapabilityCircleEnforcesPPriorityAndQPriority) {
    // 50 kVA inverter: at P = 40 kW -> remaining Q circle = sqrt(50^2 - 40^2) = 30 kvar.
    ReactiveDeviceCapability cap;
    cap.device_id = 10;
    cap.s_max_va = 50'000.0;
    cap.p_max_w = 50'000.0;
    cap.q_max_var = 40'000.0;
    cap.q_min_var = -40'000.0;
    cap.min_pf_ratio = 0.0;

    const auto p_prio = compute_device_pq_envelope(cap, 40'000.0, PqPriority::p_priority);
    ASSERT_TRUE(p_prio.valid);
    EXPECT_NEAR(p_prio.q_max_available_var, 30'000.0, 1e-6);
    EXPECT_NEAR(p_prio.q_min_available_var, -30'000.0, 1e-6);
    EXPECT_NEAR(p_prio.p_ceiling_w, 50'000.0, 1e-6);

    // With min_pf_ratio = 0.90 at P = 40 kW -> Q cone = 40,000 * tan(acos(0.90)) ~= 19,372.88 var (< 30 kvar).
    cap.min_pf_ratio = 0.90;
    const auto p_cone = compute_device_pq_envelope(cap, 40'000.0, PqPriority::p_priority);
    EXPECT_NEAR(p_cone.q_max_available_var, 40'000.0 * std::sqrt(1.0 - 0.81) / 0.90, 1e-3);

    // Q-priority: assign Q = 30 kvar -> P ceiling must drop to sqrt(50^2 - 30^2) = 40 kW!
    cap.min_pf_ratio = 0.0;
    const auto q_prio = compute_device_pq_envelope(cap, 45'000.0, PqPriority::q_priority, 30'000.0);
    ASSERT_TRUE(q_prio.valid);
    EXPECT_NEAR(q_prio.q_max_available_var, 40'000.0, 1e-6);
    EXPECT_NEAR(q_prio.p_ceiling_w, 40'000.0, 1e-6);
}

TEST(ReactivePqTest, PccQTargetRampSaturationAndReadbackVsEffectGate) {
    ReactivePqShadow shadow;
    const Clock t0 = Clock{} + 10s;
    const auto auth = make_authority();
    const ExportShadowContext ctx{true, true};

    ReactiveDeviceCapability cap1{101, 50'000.0, 50'000.0, 30'000.0, -30'000.0, 0.0, 100.0, true};
    ReactiveDeviceCapability cap2{102, 50'000.0, 50'000.0, 30'000.0, -30'000.0, 0.0, 100.0, true};

    ReactivePqPolicy policy;
    policy.mode = ReactiveControlMode::pcc_q_target_var;
    policy.priority = PqPriority::p_priority;
    policy.target_q_var = 0.0;
    policy.deadband_var = 500.0;
    policy.max_q_ramp_var_per_second = 10'000.0;
    policy.max_q_step_var = 20'000.0;

    auto eval_at = [&](Clock now, std::uint64_t seq, double pcc_p, double pcc_q, double inv_p, double inv_q) {
        const auto s_pcc = make_pq_snap(make_binding(1), seq, now, now, pcc_p, pcc_q);
        const auto s_1 = make_pq_snap(make_binding(101), seq, now, now, inv_p, inv_q);
        const auto s_2 = make_pq_snap(make_binding(102), seq, now, now, inv_p, inv_q);
        const ReactivePccSource pcc{make_binding(1), {domain::PointId::active_power_total, 0},
            {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, s_pcc.get()};
        const std::array<ReactiveDeviceSource, 2> devs{{
            {make_binding(101), cap1, {domain::PointId::active_power_total, 0},
                {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, s_1.get()},
            {make_binding(102), cap2, {domain::PointId::active_power_total, 0},
                {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, s_2.get()},
        }};
        return shadow.evaluate(pcc, devs, {now, 1000ms, 500ms}, policy, ctx, auth);
    };

    // Step 1: First valid sample rearms shadow.
    const auto r0 = eval_at(t0, 1, 80'000.0, 30'000.0, 40'000.0, 0.0);
    EXPECT_EQ(r0.reason, ReactiveControlReason::rearming);

    // Step 2: 1s later, PCC imports +30 kvar, fleet has 2 * 30 kvar = 60 kvar headroom,
    // ramp limit = 10 kvar/s * 1s = 10 kvar -> allocates +5 kvar each!
    const auto r1 = eval_at(t0 + 1s, 2, 80'000.0, 30'000.0, 40'000.0, 0.0);
    EXPECT_EQ(r1.reason, ReactiveControlReason::applied_within_capability);
    EXPECT_FALSE(r1.saturated);
    ASSERT_TRUE(r1.command_ticket.has_value());
    ASSERT_TRUE(r1.proposed_site_q_var.has_value());
    EXPECT_NEAR(*r1.proposed_site_q_var, 10'000.0, 1e-6);
    EXPECT_NEAR(r1.devices[0].proposed_q_var, 5'000.0, 1e-6);
    EXPECT_NEAR(r1.devices[1].proposed_q_var, 5'000.0, 1e-6);

    // Step 3: Readback alone does NOT unlock next step!
    EXPECT_TRUE(shadow.resolve_command(*r1.command_ticket, ReactiveCommandStage::readback_only, t0 + 1200ms, t0 + 1300ms));
    EXPECT_EQ(shadow.pending_stage(), ReactiveCommandStage::readback_only);
    const auto r_blocked = eval_at(t0 + 2s, 3, 80'000.0, 20'000.0, 40'000.0, 5'000.0);
    EXPECT_EQ(r_blocked.reason, ReactiveControlReason::pending_effect);

    // Step 4: Effect observed unlocks, and requires PCC sample strictly after evidence_at!
    EXPECT_TRUE(shadow.resolve_command(*r1.command_ticket, ReactiveCommandStage::effect_observed, t0 + 2500ms, t0 + 2600ms));
    EXPECT_FALSE(shadow.pending_stage().has_value());
    const auto r_old = eval_at(t0 + 2500ms, 4, 80'000.0, 20'000.0, 40'000.0, 5'000.0);
    EXPECT_EQ(r_old.reason, ReactiveControlReason::repeated_sample);

    // Step 5: Huge PCC Q (+100 kvar) with 2s elapsed -> step clamped to 20 kvar, total target 30 kvar,
    // desired 110 kvar > 60 kvar fleet cap -> saturated flagged!
    const auto r_sat = eval_at(t0 + 4500ms, 5, 80'000.0, 100'000.0, 40'000.0, 5'000.0);
    EXPECT_EQ(r_sat.reason, ReactiveControlReason::applied_saturated);
    EXPECT_TRUE(r_sat.saturated);
    ASSERT_TRUE(r_sat.proposed_site_q_var.has_value());
    EXPECT_NEAR(*r_sat.proposed_site_q_var, 30'000.0, 1e-6);
}

TEST(ReactivePqTest, PccPfTargetLowPowerGuardAndQPriorityCeiling) {
    ReactivePqShadow shadow;
    const Clock t0 = Clock{} + 20s;
    const auto auth = make_authority();
    const ExportShadowContext ctx{true, true};

    ReactiveDeviceCapability cap{101, 50'000.0, 50'000.0, 40'000.0, -40'000.0, 0.0, 100.0, true};
    ReactivePqPolicy policy;
    policy.mode = ReactiveControlMode::pcc_pf_target;
    policy.priority = PqPriority::q_priority;
    policy.target_pf_ratio = 1.0;  // Unity PF -> target Q_pcc = 0 var
    policy.min_pcc_active_power_for_pf_w = 5'000.0;
    policy.max_q_ramp_var_per_second = 50'000.0;
    policy.max_q_step_var = 40'000.0;

    auto eval_at = [&](Clock now, std::uint64_t seq, double pcc_p, double pcc_q, double inv_p, double inv_q) {
        const auto s_pcc = make_pq_snap(make_binding(1), seq, now, now, pcc_p, pcc_q);
        const auto s_1 = make_pq_snap(make_binding(101), seq, now, now, inv_p, inv_q);
        const ReactivePccSource pcc{make_binding(1), {domain::PointId::active_power_total, 0},
            {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, s_pcc.get()};
        const std::array<ReactiveDeviceSource, 1> devs{{
            {make_binding(101), cap, {domain::PointId::active_power_total, 0},
                {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, s_1.get()},
        }};
        return shadow.evaluate(pcc, devs, {now, 1000ms, 500ms}, policy, ctx, auth);
    };

    EXPECT_EQ(eval_at(t0, 1, 2'000.0, 10'000.0, 45'000.0, 0.0).reason, ReactiveControlReason::rearming);

    // Low active power at PCC (< 5 kW) blocks PF division swing.
    EXPECT_EQ(eval_at(t0 + 1s, 2, 2'000.0, 10'000.0, 45'000.0, 0.0).reason, ReactiveControlReason::low_active_power_for_pf);

    // Sufficient active power (50 kW) with +30 kvar PCC import -> Q-priority commands +30 kvar and caps P at 40 kW!
    const auto res = eval_at(t0 + 2s, 3, 50'000.0, 30'000.0, 45'000.0, 0.0);
    EXPECT_EQ(res.reason, ReactiveControlReason::applied_within_capability);
    ASSERT_TRUE(res.proposed_site_q_var.has_value());
    EXPECT_NEAR(*res.proposed_site_q_var, 30'000.0, 1e-6);
    EXPECT_NEAR(res.devices[0].resulting_p_ceiling_w, 40'000.0, 1e-6);
}

TEST(ReactivePqTest, InputLossStaleOwnerLossAndPolarityFallback) {
    ReactivePqShadow shadow;
    const Clock t0 = Clock{} + 30s;
    const auto auth = make_authority();

    ReactiveDeviceCapability cap{101, 50'000.0, 50'000.0, 30'000.0, -30'000.0, 0.0, 100.0, true};
    ReactivePqPolicy policy;
    policy.fallback = ReactiveFallbackPolicy::fallback_zero_var;

    // Stale PCC sample -> fail-safe fallback to 0 var.
    const auto stale_pcc = make_pq_snap(make_binding(1), 1, t0 - 2s, t0, 50'000.0, 10'000.0);
    const auto good_dev = make_pq_snap(make_binding(101), 1, t0, t0, 20'000.0, 0.0);
    const ReactivePccSource pcc_src{make_binding(1), {domain::PointId::active_power_total, 0},
        {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, stale_pcc.get()};
    const std::array<ReactiveDeviceSource, 1> devs{{
        {make_binding(101), cap, {domain::PointId::active_power_total, 0},
            {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, good_dev.get()},
    }};

    const auto r_stale = shadow.evaluate(pcc_src, devs, {t0, 1000ms, 500ms}, policy, {true, true}, auth);
    EXPECT_EQ(r_stale.reason, ReactiveControlReason::pcc_stale);
    EXPECT_TRUE(r_stale.fallback_active);
    ASSERT_TRUE(r_stale.proposed_site_q_var.has_value());
    EXPECT_DOUBLE_EQ(*r_stale.proposed_site_q_var, 0.0);

    // Owner loss -> owner_unavailable + fallback.
    const auto fresh_pcc = make_pq_snap(make_binding(1), 2, t0 + 1s, t0 + 1s, 50'000.0, -10'000.0);
    const ReactivePccSource inv_pcc{make_binding(1), {domain::PointId::active_power_total, 0},
        {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::inverted, fresh_pcc.get()};
    const auto r_owner = shadow.evaluate(inv_pcc, devs, {t0 + 1s, 1000ms, 500ms}, policy, {true, false}, auth);
    EXPECT_EQ(r_owner.reason, ReactiveControlReason::owner_unavailable);
    EXPECT_TRUE(r_owner.fallback_active);

    // Reusing a pre-recovery sample (t0 + 1s) is rejected as repeated_sample; a fresh sample at t0 + 2s rearms.
    const auto r_old = shadow.evaluate(inv_pcc, devs, {t0 + 1500ms, 1000ms, 500ms}, policy, {true, true}, auth);
    EXPECT_EQ(r_old.reason, ReactiveControlReason::repeated_sample);

    // Inverted PCC Q polarity turns raw -10,000 var into +10,000 var observed import.
    const auto post_rec_pcc = make_pq_snap(make_binding(1), 3, t0 + 2s, t0 + 2s, 50'000.0, -10'000.0);
    const auto post_rec_dev = make_pq_snap(make_binding(101), 2, t0 + 2s, t0 + 2s, 20'000.0, 0.0);
    const ReactivePccSource post_pcc_src{make_binding(1), {domain::PointId::active_power_total, 0},
        {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::inverted, post_rec_pcc.get()};
    const std::array<ReactiveDeviceSource, 1> post_devs{{
        {make_binding(101), cap, {domain::PointId::active_power_total, 0},
            {domain::PointId::reactive_power_total, 0}, PowerPolarity::as_reported, PowerPolarity::as_reported, post_rec_dev.get()},
    }};
    const auto r_pol = shadow.evaluate(post_pcc_src, post_devs, {t0 + 2s, 1000ms, 500ms}, policy, {true, true}, auth);
    EXPECT_EQ(r_pol.reason, ReactiveControlReason::rearming);
    ASSERT_TRUE(r_pol.observed_pcc_q_var.has_value());
    EXPECT_DOUBLE_EQ(*r_pol.observed_pcc_q_var, 10'000.0);

    // Wrong authority epoch -> authority_mismatch + fallback.
    const auto r_auth = shadow.evaluate(post_pcc_src, post_devs, {t0 + 3s, 1000ms, 500ms}, policy, {true, true}, make_authority(epoch_2));
    EXPECT_EQ(r_auth.reason, ReactiveControlReason::authority_mismatch);
    EXPECT_TRUE(r_auth.fallback_active);
}

}  // namespace
}  // namespace sbk::edge::control
