#include <sbk_edge/domain/storage_feedback.hpp>
#include <sbk_edge/domain/storage_command_trace.hpp>

#include <gtest/gtest.h>

#include <limits>

namespace sbk::edge::domain {
namespace {
using namespace std::chrono_literals;
constexpr DeviceSnapshotBinding binding{{{1}}, 203, 2, 1};
constexpr DeviceSnapshot::TimePoint captured{10s};
constexpr StoragePowerLimits configured{2000.0, 5000.0};

std::shared_ptr<const DeviceSnapshot> snapshot(double power, double operating, PointReading fault,
    DeviceSnapshot::TimePoint oldest = captured, std::uint64_t sequence = 1,
    DeviceSnapshot::TimePoint at = captured, DeviceSnapshotBinding identity = binding) {
    const auto reading = [at](double value) { return PointReading{PointQuality::good, value, at}; };
    return build_device_snapshot({1, identity, sequence}, at, at,
        {{{PointId::battery_active_power}, reading(power)}, {{PointId::battery_operating_state}, reading(operating)},
         {{PointId::battery_fault}, fault}, {{PointId::battery_state_of_charge}, {PointQuality::good, 75.0, oldest}},
         {{PointId::battery_state_of_health}, reading(88.0)}, {{PointId::battery_charge_power_limit}, reading(3000.0)},
         {{PointId::battery_discharge_power_limit}, reading(4000.0)}}, 7).snapshot;
}

TEST(StorageFeedback, SeparatesSignZeroAndEffectiveLimits) {
    for (const auto& [power, direction] : {std::pair{-100.0, StorageDirection::charging},
        std::pair{0.0, StorageDirection::idle}, std::pair{500.0, StorageDirection::discharging}}) {
        auto measured = snapshot(power, 2.0, {PointQuality::good, 0.0, captured}, captured - 200ms);
        ASSERT_TRUE(measured);
        const auto result = assess_eh12_storage_feedback(*measured, binding, configured, captured, 1s);
        ASSERT_EQ(result.readiness, StorageReadiness::ready);
        ASSERT_TRUE(result.measurement);
        EXPECT_EQ(result.measurement->direction, direction);
        EXPECT_EQ(result.measurement->active_power_w, power);
        EXPECT_EQ(result.measurement->effective_limits.charge_w, 2000.0);
        EXPECT_EQ(result.measurement->effective_limits.discharge_w, 4000.0);
        EXPECT_EQ(result.measurement->oldest_sample_at, captured - 200ms);
    }
}

TEST(StorageFeedback, RejectsUnavailableStaleOrForeignBinding) {
    auto missing = snapshot(0.0, 2.0, {PointQuality::communication_error, {}, {}});
    ASSERT_TRUE(missing);
    EXPECT_EQ(assess_eh12_storage_feedback(*missing, binding, configured, captured, 1s).readiness, StorageReadiness::unavailable);
    auto measured = snapshot(0.0, 2.0, {PointQuality::good, 0.0, captured}, captured - 600ms);
    ASSERT_TRUE(measured);
    EXPECT_EQ(assess_eh12_storage_feedback(*measured, binding, configured, captured + 401ms, 1s).readiness, StorageReadiness::unavailable);
    auto foreign = binding;
    ++foreign.identity_generation;
    EXPECT_EQ(assess_eh12_storage_feedback(*measured, foreign, configured, captured, 1s).readiness, StorageReadiness::unavailable);
    const StoragePowerLimits invalid{std::numeric_limits<double>::infinity(), 0};
    EXPECT_EQ(assess_eh12_storage_feedback(*measured, binding, invalid, captured, 1s).readiness, StorageReadiness::unavailable);
}

TEST(StorageFeedback, SeparatesInactiveFaultedAndUnknownState) {
    auto inactive = snapshot(0, 1, {PointQuality::good, 0.0, captured});
    auto faulted = snapshot(0, 3, {PointQuality::good, 1.0, captured});
    auto invalid = snapshot(0, 6, {PointQuality::good, 0.0, captured});
    ASSERT_TRUE(inactive && faulted && invalid);
    EXPECT_EQ(assess_eh12_storage_feedback(*inactive, binding, configured, captured, 1s).readiness, StorageReadiness::inactive);
    const auto alarm = assess_eh12_storage_feedback(*faulted, binding, configured, captured, 1s);
    EXPECT_EQ(alarm.readiness, StorageReadiness::faulted);
    EXPECT_FALSE(alarm.measurement);
    EXPECT_EQ(assess_eh12_storage_feedback(*invalid, binding, configured, captured, 1s).readiness, StorageReadiness::unavailable);
}

constexpr StorageCommandOwner owner{binding, 8};
constexpr StorageCommandRequest request{owner, 500, -1000, 50.0, captured + 3s};

std::shared_ptr<const DeviceSnapshot> command_snapshot(double power, DeviceSnapshot::TimePoint at, std::uint64_t sequence,
    DeviceSnapshotBinding identity = binding) {
    return snapshot(power, 3.0, {PointQuality::good, 0.0, at}, at, sequence, at, identity);
}

TEST(StorageCommandTrace, SeparatesDispatchReadbackAndObservedEffect) {
    using Progress = StorageCommandProgress;
    const auto baseline = command_snapshot(0.0, captured, 20);
    ASSERT_TRUE(baseline);
    auto trace = StorageCommandTrace::accept(request, *baseline, configured, captured, 1s);
    ASSERT_TRUE(trace);
    EXPECT_EQ(trace->progress(), Progress::accepted);
    EXPECT_FALSE(trace->verify_readback(owner, {500, -1000, captured}, captured));
    ASSERT_TRUE(trace->mark_dispatched(owner, captured + 100ms));
    EXPECT_EQ(trace->progress(), Progress::dispatched);
    EXPECT_FALSE(trace->verify_readback(owner, {501, -1000, captured + 200ms}, captured + 200ms));
    EXPECT_FALSE(trace->verify_readback(owner, {500, -900, captured + 200ms}, captured + 200ms));
    EXPECT_FALSE(trace->verify_readback(owner, {500, -1000, captured}, captured + 200ms));
    EXPECT_FALSE(trace->verify_readback(owner, {500, -1000, captured + 250ms}, captured + 200ms));
    ASSERT_TRUE(trace->verify_readback(owner, {500, -1000, captured + 200ms}, captured + 300ms));
    EXPECT_EQ(trace->progress(), Progress::readback_verified);

    const auto old = command_snapshot(-1000.0, captured + 200ms, 21);
    const auto repeated = command_snapshot(-1000.0, captured + 500ms, 20);
    const auto wrong = command_snapshot(980.0, captured + 500ms, 21);
    const auto different_error = command_snapshot(-940.0, captured + 500ms, 21);
    const auto effect = command_snapshot(-980.0, captured + 500ms, 21);
    ASSERT_TRUE(old && repeated && wrong && different_error && effect);
    EXPECT_FALSE(trace->observe_effect(owner, *old, captured + 500ms));
    EXPECT_FALSE(trace->observe_effect(owner, *repeated, captured + 500ms));
    EXPECT_FALSE(trace->observe_effect(owner, *wrong, captured + 500ms));
    EXPECT_FALSE(trace->observe_effect(owner, *different_error, captured + 500ms));
    EXPECT_TRUE(trace->observe_effect(owner, *effect, captured + 500ms));
    EXPECT_EQ(trace->progress(), Progress::effect_observed);
    EXPECT_FALSE(trace->mark_dispatched(owner, captured + 600ms));
}

TEST(StorageCommandTrace, RejectsStaleUnavailableAndOutOfBoundsAdmission) {
    const auto baseline = command_snapshot(0.0, captured, 1);
    const auto faulted = snapshot(0.0, 3.0, {PointQuality::good, 1.0, captured});
    ASSERT_TRUE(baseline && faulted);
    EXPECT_FALSE(StorageCommandTrace::accept(request, *baseline, configured, captured + 2s, 1s));
    EXPECT_FALSE(StorageCommandTrace::accept(request, *faulted, configured, captured, 1s));
    auto outside = request;
    outside.target_w = -2001;
    EXPECT_FALSE(StorageCommandTrace::accept(outside, *baseline, configured, captured, 1s));
    outside = request;
    outside.deadline = DeviceSnapshot::TimePoint::max();
    EXPECT_FALSE(StorageCommandTrace::accept(outside, *baseline, configured, captured, 1s));
}

TEST(StorageCommandTrace, RejectsOldOwnerBindingAndElapsedDeadline) {
    using Progress = StorageCommandProgress;
    const auto baseline = command_snapshot(0.0, captured, 1);
    auto foreign = binding;
    ++foreign.identity_generation;
    const auto after = command_snapshot(-1000.0, captured + 1200ms, 2, foreign);
    ASSERT_TRUE(baseline && after);
    auto trace = StorageCommandTrace::accept(request, *baseline, configured, captured, 1s);
    ASSERT_TRUE(trace);
    ASSERT_TRUE(trace->mark_dispatched(owner, captured));
    EXPECT_FALSE(trace->verify_readback(owner, {500, -1000, captured}, captured + 1s + 1ms));
    ASSERT_TRUE(trace->verify_readback(owner, {500, -1000, captured + 1100ms}, captured + 1100ms));
    EXPECT_FALSE(trace->observe_effect(owner, *after, captured + 1200ms));
    auto replaced = owner;
    ++replaced.generation;
    trace->refresh(replaced, captured + 1200ms);
    EXPECT_EQ(trace->progress(), Progress::cancelled);
    EXPECT_FALSE(trace->mark_dispatched(owner, captured + 1500ms));
    trace = StorageCommandTrace::accept(request, *baseline, configured, captured, 1s);
    ASSERT_TRUE(trace);
    EXPECT_FALSE(trace->mark_dispatched(owner, request.deadline));
    EXPECT_EQ(trace->progress(), Progress::expired);
}
}  // namespace
}  // namespace sbk::edge::domain
