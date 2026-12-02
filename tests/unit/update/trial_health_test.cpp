#include <sbk_edge/update/trial_health.hpp>
#include <gtest/gtest.h>
#include <climits>
#include <stdexcept>

namespace sbk::edge::update {
namespace {
TrialBinding binding() { return {{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}; }
ClockPair clock_at(std::int64_t now) { return {now, now + 100}; }
TrialHealthProof proof(std::int64_t now, std::uint64_t sequence) {
    return {binding(), {7}, {8}, sequence, now, true, true, true, true, true};
}
TrialAssessment healthy(TrialHealthGate& gate, std::int64_t end = 6000) {
    TrialAssessment result;
    for (std::int64_t now = 1000; now <= end; now += 1000) { result = gate.observe(proof(now, static_cast<std::uint64_t>(now / 1000)), clock_at(now)); }
    return result;
}
TEST(OtaTrialHealth, EligibilityRequiresContinuousFreshBoundHealthAndExpires) {
    TrialHealthGate gate(binding(), {}, clock_at(1000));
    const auto accepted = healthy(gate);
    EXPECT_EQ(accepted.decision, TrialDecision::eligible);
    EXPECT_EQ(accepted.valid_until_ms, 7500);
    EXPECT_EQ(gate.evaluate(clock_at(7499)).decision, TrialDecision::eligible);
    EXPECT_EQ(gate.evaluate(clock_at(7500)).reason, TrialReason::report_expired);
    EXPECT_EQ(gate.evaluate(clock_at(7500)).valid_until_ms, 0);
    EXPECT_EQ(gate.observe(proof(8000, 8), clock_at(8000)).stable_ms, 0);
    EXPECT_EQ(gate.evaluate(clock_at(9000)).decision, TrialDecision::waiting);
}
TEST(OtaTrialHealth, EveryTrialBindingFieldMustMatch) {
    for (int field = 0; field < 8; ++field) {
        TrialHealthGate gate(binding(), {}, clock_at(1000));
        (void)healthy(gate);
        auto wrong = proof(7000, 7);
        if (field == 0) { ++wrong.binding.job[0]; }
        if (field == 1) { ++wrong.binding.boot[0]; }
        if (field == 2) { ++wrong.binding.release[0]; }
        if (field == 3) { ++wrong.binding.hardware[0]; }
        if (field == 4) { ++wrong.binding.config[0]; }
        if (field == 5) { ++wrong.binding.data[0]; }
        if (field == 6) { ++wrong.binding.attempt; }
        if (field == 7) { wrong.binding.slot = "rootfs.0"; }
        EXPECT_EQ(gate.observe(wrong, clock_at(7000)).reason, TrialReason::binding_mismatch) << field;
        EXPECT_EQ(gate.observe(proof(8000, 8), clock_at(8000)).stable_ms, 0);
    }
}
TEST(OtaTrialHealth, DuplicateOutOfOrderFutureAndStaleNeverRefreshProof) {
    for (int fault = 0; fault < 5; ++fault) {
        TrialHealthGate gate(binding(), {}, clock_at(1000)); (void)healthy(gate);
        auto x = proof(7000, 7);
        if (fault == 0) { x.sequence = 6; }
        if (fault == 1) { x.sequence = 5; }
        if (fault == 2) { x.sampled_ms = 7001; }
        if (fault == 3) { x.sampled_ms = 5000; }
        if (fault == 4) { x.sampled_ms = INT64_MIN; }
        EXPECT_EQ(gate.observe(x, clock_at(7000)).decision, TrialDecision::waiting) << fault;
        EXPECT_EQ(gate.evaluate(clock_at(8000)).stable_ms, 0);
    }
}
TEST(OtaTrialHealth, ReporterRestartAndGraphGenerationRequireNewWindow) {
    for (bool reporter : {false, true}) {
        TrialHealthGate gate(binding(), {}, clock_at(1000)); (void)healthy(gate);
        auto x = proof(7000, 7);
        if (reporter) { ++x.reporter[0]; x.sequence = 1; } else { ++x.graph[0]; }
        const auto result = gate.observe(x, clock_at(7000));
        EXPECT_EQ(result.decision, TrialDecision::waiting); EXPECT_EQ(result.stable_ms, 0);
        for (std::int64_t now = 8000; now <= 12000; now += 1000) {
            x.sampled_ms = now; ++x.sequence;
            const auto next = gate.observe(x, clock_at(now));
            EXPECT_EQ(next.decision, now == 12000 ? TrialDecision::eligible : TrialDecision::waiting);
        }
    }
}
TEST(OtaTrialHealth, EveryRequiredHealthCheckRevokesEligibility) {
    for (int fault = 0; fault < 5; ++fault) {
        TrialHealthGate gate(binding(), {}, clock_at(1000)); (void)healthy(gate);
        auto x = proof(7000, 7);
        if (fault == 0) { x.services_healthy = false; }
        if (fault == 1) { x.config_current = false; }
        if (fault == 2) { x.io_progress = false; }
        if (fault == 3) { x.storage_healthy = false; }
        if (fault == 4) { x.time_valid = false; }
        EXPECT_EQ(gate.observe(x, clock_at(7000)).reason, TrialReason::health_failed);
        EXPECT_EQ(gate.observe(proof(8000, 8), clock_at(8000)).stable_ms, 0);
    }
    TrialPolicy policy; policy.require_time = false;
    TrialHealthGate gate(binding(), policy, clock_at(1000));
    for (std::int64_t now = 1000; now <= 6000; now += 1000) {
        auto x = proof(now, static_cast<std::uint64_t>(now)); x.time_valid = false;
        EXPECT_EQ(gate.observe(x, clock_at(now)).decision, now == 6000 ? TrialDecision::eligible : TrialDecision::waiting);
    }
}
TEST(OtaTrialHealth, SuspendClockRegressionAndDeadlineAreTerminal) {
    for (int fault = 0; fault < 5; ++fault) {
        TrialHealthGate gate(binding(), {}, clock_at(1000)); (void)healthy(gate);
        auto now = clock_at(7000);
        if (fault == 0) { now.boottime_ms += 6; }
        if (fault == 1) { now.monotonic_ms = 5999; }
        if (fault == 2) { now.boottime_ms = 6099; }
        if (fault == 3) { now.monotonic_ms = INT64_MAX; }
        if (fault == 4) { now = clock_at(121000); }
        EXPECT_EQ(gate.evaluate(now).decision, TrialDecision::rejected);
        EXPECT_EQ(gate.observe(proof(8000, 8), clock_at(8000)).decision, TrialDecision::rejected);
    }
}
TEST(OtaTrialHealth, ClockOffsetIsComparedWithFixedBaseline) {
    TrialHealthGate gate(binding(), {}, clock_at(1000));
    (void)gate.observe(proof(1000, 1), clock_at(1000));
    EXPECT_NE(gate.evaluate({2000, 2105}).decision, TrialDecision::rejected);
    EXPECT_EQ(gate.evaluate({3000, 3106}).reason, TrialReason::clock_discontinuity);
}
TEST(OtaTrialHealth, DelayedArrivalCannotAccumulateProbationInPast) {
    TrialPolicy policy; policy.max_gap_ms = 2000;
    TrialHealthGate gate(binding(), policy, clock_at(1000));
    const auto result = gate.observe(proof(1000, 1), clock_at(2900));
    EXPECT_EQ(result.stable_ms, 0);
    EXPECT_EQ(gate.evaluate(clock_at(3000)).reason, TrialReason::report_expired);
}
TEST(OtaTrialHealth, InvalidPolicyIdentityAndClockFailAtConstruction) {
    auto x = binding(); x.data = {};
    EXPECT_THROW((TrialHealthGate{x, {}, clock_at(1000)}), std::invalid_argument);
    x = binding(); x.slot = "../rootfs.1";
    EXPECT_THROW((TrialHealthGate{x, {}, clock_at(1000)}), std::invalid_argument);
    TrialPolicy p; p.deadline_ms = 6000;
    EXPECT_THROW((TrialHealthGate{binding(), p, clock_at(1000)}), std::invalid_argument);
    EXPECT_THROW((TrialHealthGate{binding(), {}, {INT64_MAX, INT64_MAX}}), std::invalid_argument);
    EXPECT_THROW((TrialHealthGate{binding(), {}, {-1, 0}}), std::invalid_argument);
}
}
}
