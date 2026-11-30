#include <sbk_edge/control/bess_dispatch.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <vector>

namespace sbk::edge::control {
namespace {
using namespace std::chrono_literals;
using namespace domain;
using TimePoint = DeviceSnapshot::TimePoint;
constexpr TimePoint boot{10s};
constexpr RuntimeEpoch epoch{{1}};
constexpr BessPowerPolicy policy{3000, 5000, 100, 20, 85, true};
constexpr BessSiteBudget budget{2200, 650, 350, 1300};
constexpr StoragePowerLimits limits{3000, 5000};
constexpr PowerPermission permission{-3000, 5000};
constexpr auto lease_priorities = CommandPriorities{5, 5, 4, 3, 3, 2, 1};

DeviceSnapshotBinding binding(std::uint32_t id) { return {epoch, id, 1, 1}; }

std::shared_ptr<const DeviceSnapshot> make_sample(DeviceSnapshotBinding device, std::uint64_t sequence,
    TimePoint at, double watts, double soc = 67.5, double charge_limit = 3000, double discharge_limit = 5000,
    std::optional<double> fault = 0) {
    std::vector<PointSample> samples;
    const auto append = [&](PointId id, std::optional<double> value) {
        samples.push_back({{id}, {value ? PointQuality::good : PointQuality::communication_error, value, at}});
    };
    append(PointId::battery_active_power, watts);
    append(PointId::battery_operating_state, 2);
    append(PointId::battery_charge_power_limit, charge_limit);
    append(PointId::battery_discharge_power_limit, discharge_limit);
    append(PointId::battery_state_of_charge, soc);
    append(PointId::battery_state_of_health, 98);
    append(PointId::battery_fault, fault);
    auto built = build_device_snapshot({1, device, sequence}, at, at, std::move(samples), 7);
    EXPECT_FALSE(built.error);
    return built.snapshot;
}

BessDevice device(const std::shared_ptr<const DeviceSnapshot>& sample, BessPowerPolicy cap = policy, bool owner = true) {
    return {sample->stamp().binding, cap, sample.get(), owner};
}

TEST(BessDispatch, UsesTouBudgetAndRejectsClockOrPolicyReplay) {
    TouMatch match{TouState::in_window, 2, 3, -2000, 1, TouChargePriority::charge_first, false};
    ASSERT_TRUE(current_tou_request(match, 2, 3));
    EXPECT_FALSE(current_tou_request(match, 2, 4));
    EXPECT_FALSE(current_tou_request(match, 3, 3));
    match.state = TouState::clock_untrusted;
    EXPECT_FALSE(current_tou_request(match, 2, 3));
    match.state = TouState::in_window;
    const auto observed = make_sample(binding(1), 1, boot, 0);
    const std::array devices{device(observed)};
    auto compute = [&] { return allocate_bess_power(devices, *current_tou_request(match, 2, 3), budget, boot, 1s); };
    EXPECT_EQ(compute().total_w, -600);
    EXPECT_EQ(compute().unallocated_w, -1400);
    match.grid_charge_allowed = true;
    EXPECT_EQ(compute().total_w, -2000);
    match.priority = TouChargePriority::load_first;
    EXPECT_EQ(compute().total_w, -300);
    const auto absent = allocate_bess_power(devices, *current_tou_request(match, 2, 3), {}, boot, 1s);
    EXPECT_EQ(absent.state, BessPlanState::no_site_budget);
    EXPECT_TRUE(absent.devices().empty());
}

TEST(BessDispatch, SplitsWithinPccBmsAndStepsWithoutUsingIneligibleDevices) {
    const auto first = make_sample(binding(1), 1, boot, 0, 50.0, 3000, 650);
    const auto second = make_sample(binding(2), 1, boot, 0, 50.0, 3000, 2100);
    const auto low_soc = make_sample(binding(3), 1, boot, 120, 20.0);
    const auto fault = make_sample(binding(4), 1, boot, 0, 50.0, 3000, 5000, 1);
    const auto unowned = make_sample(binding(5), 1, boot, 0);
    auto step200 = policy;
    step200.power_step_w = 200;
    const std::array devices{device(second, step200), device(low_soc), device(fault), device(unowned, policy, false), device(first)};
    const auto plan = allocate_bess_power(devices, {1800}, budget, boot, 1s);
    EXPECT_EQ(plan.state, BessPlanState::planned);
    ASSERT_EQ(plan.devices().size(), 5U);
    EXPECT_EQ(plan.devices()[0].device_id, 1U);
    EXPECT_EQ(plan.devices()[0].target_w, 300);
    EXPECT_EQ(plan.devices()[1].target_w, 1000);
    EXPECT_EQ(plan.devices()[2].state, BessDeviceState::soc_limited);
    EXPECT_EQ(plan.devices()[2].target_w, 0);
    EXPECT_EQ(plan.devices()[3].state, BessDeviceState::faulted);
    EXPECT_FALSE(plan.devices()[3].target_w);
    EXPECT_EQ(plan.devices()[4].state, BessDeviceState::owner_unavailable);
    EXPECT_FALSE(plan.devices()[4].target_w);
    EXPECT_EQ(plan.total_w, 1300);
    EXPECT_EQ(plan.unallocated_w, 500);
}

TEST(BessDispatch, HandlesExactSocBoundariesAndSubstepOrMissingBms) {
    const auto full = make_sample(binding(1), 1, boot, 0, 85);
    const auto substep = make_sample(binding(2), 1, boot, 0, 60, 99);
    const auto missing = make_sample(binding(3), 1, boot, 0, 60, 3000, 5000, std::nullopt);
    const std::array devices{device(full), device(substep), device(missing)};
    const auto result = allocate_bess_power(devices, {-700}, budget, boot, 1s);
    ASSERT_EQ(result.devices().size(), 3U);
    EXPECT_EQ(result.devices()[0].state, BessDeviceState::soc_limited);
    EXPECT_EQ(result.devices()[1].state, BessDeviceState::bms_limited);
    EXPECT_EQ(result.devices()[2].state, BessDeviceState::unavailable);
    EXPECT_EQ(result.unallocated_w, -700);
    EXPECT_FALSE(result.devices()[2].target_w);
    const auto stale = allocate_bess_power(devices, {-700}, budget, boot + 1s + 1us, 1s);
    EXPECT_FALSE(stale.devices()[0].target_w);
}

TEST(BessDispatch, RejectsDuplicateBindingsAndAccumulatesExtremeTargetsSafely) {
    const auto first = make_sample(binding(1), 1, boot, 0, 40, 2147483647);
    const auto second = make_sample(binding(2), 1, boot, 0, 40, 2147483647);
    const auto large = BessPowerPolicy{2147483647, 2147483647, 1, 0, 100, false};
    std::array devices{device(first, large), device(first, large)};
    EXPECT_EQ(allocate_bess_power(devices, {-400}, budget, boot, 1s).state, BessPlanState::invalid_input);
    devices[1] = device(second, large);
    const auto min = std::numeric_limits<std::int32_t>::min();
    constexpr auto max = std::numeric_limits<std::uint32_t>::max();
    const auto extreme = allocate_bess_power(devices, {min}, BessSiteBudget{max, max, max, max}, boot, 1s);
    EXPECT_EQ(extreme.total_w, min);
    EXPECT_EQ(extreme.unallocated_w, 0);
    EXPECT_EQ(extreme.devices()[0].target_w, -1073741824);
    EXPECT_EQ(extreme.devices()[1].target_w, -1073741824);
}

class BessDirection : public ::testing::Test {
protected:
    const CommandTarget target{binding(13), 1};
    const CommandLease lease{target, CommandSource::schedule, 1};
    const BessDirectionScope scope{lease, 5, 6};
    const StorageCommandOwner owner{target.binding, target.authority_generation};
    CommandArbiter arbiter{target, 3s, lease_priorities};
    BessDirectionGuard guard;

    void SetUp() override { ASSERT_TRUE(arbiter.activate(lease)); }

    std::optional<StorageCommandTrace> claim_zero(const DeviceSnapshot& initial, double tolerance = 0) {
        const PowerIntent intent{lease, 1, 0, boot + 2500ms};
        EXPECT_EQ(arbiter.submit(intent, boot, permission), CommandAdmission::accepted);
        EXPECT_EQ(arbiter.claim(boot, permission), intent);
        auto trace = StorageCommandTrace::accept({owner, intent.command_id, intent.target_w, tolerance, intent.deadline},
            initial, limits, boot, 1s);
        if (trace) {
            EXPECT_TRUE(trace->mark_dispatched(owner, boot));
            EXPECT_EQ(guard.track_zero_claim(scope, intent, *trace, arbiter, boot, permission), tolerance == 0);
        }
        return trace;
    }
};

TEST_F(BessDirection, RequiresExactReadbackAndObservedZeroThenFreshSnapshot) {
    const auto initial = make_sample(binding(13), 1, boot, 1000);
    EXPECT_EQ(guard.evaluate(scope, device(initial), -300, boot, 1s).state, BessDirectionState::zero_required);
    auto trace = claim_zero(*initial);
    ASSERT_TRUE(trace);
    EXPECT_FALSE(trace->verify_readback(owner, {1, 100, boot + 1ms}, boot + 1ms));
    ASSERT_TRUE(trace->verify_readback(owner, {1, 0, boot + 2ms}, boot + 2ms));
    EXPECT_FALSE(guard.confirm_zero(scope, *trace, arbiter, boot + 2ms, 1s, permission));
    const auto still_charging = make_sample(binding(13), 2, boot + 200ms, 100);
    EXPECT_FALSE(trace->observe_effect(owner, *still_charging, boot + 200ms));
    EXPECT_EQ(guard.evaluate(scope, device(still_charging), -300, boot + 200ms, 1s).state, BessDirectionState::waiting_for_zero);
    const auto zero = make_sample(binding(13), 3, boot + 300ms, 0);
    ASSERT_TRUE(trace->observe_effect(owner, *zero, boot + 300ms));
    ASSERT_TRUE(trace->effect());
    EXPECT_EQ(trace->effect()->snapshot.sequence, 3U);
    EXPECT_TRUE(guard.confirm_zero(scope, *trace, arbiter, boot + 300ms, 1s, permission));
    EXPECT_EQ(guard.evaluate(scope, device(zero), -300, boot + 310ms, 1s).state, BessDirectionState::repeated_sample);
    const auto fresh = make_sample(binding(13), 4, boot + 400ms, 0);
    EXPECT_EQ(guard.evaluate(scope, device(fresh), -300, boot + 400ms, 1s).target_w, -300);
    const auto measured = make_sample(binding(13), 5, boot + 500ms, -300);
    EXPECT_EQ(guard.evaluate(scope, device(measured), 400, boot + 500ms, 1s).state, BessDirectionState::zero_required);
}

TEST_F(BessDirection, RejectsRetiredZeroProofAndPreservesDirectionAcrossClockLoss) {
    const auto initial = make_sample(binding(13), 1, boot, -1000);
    EXPECT_EQ(guard.evaluate(scope, device(initial), 300, boot, 1s).state, BessDirectionState::zero_required);
    auto trace = claim_zero(*initial);
    ASSERT_TRUE(trace);
    ASSERT_TRUE(trace->verify_readback(owner, {1, 0, boot + 1ms}, boot + 1ms));
    const auto zero = make_sample(binding(13), 2, boot + 200ms, 0);
    ASSERT_TRUE(trace->observe_effect(owner, *zero, boot + 200ms));
    ASSERT_TRUE(arbiter.revoke(lease));
    EXPECT_FALSE(guard.confirm_zero(scope, *trace, arbiter, boot + 200ms, 1s, permission));
    EXPECT_EQ(guard.evaluate(scope, device(zero, policy, false), 300, boot + 210ms, 1s).state, BessDirectionState::unavailable);
    auto restored = scope;
    ++restored.clock_generation;
    ++restored.lease.generation;
    EXPECT_EQ(guard.evaluate(restored, device(zero), 300, boot + 220ms, 1s).state, BessDirectionState::repeated_sample);
    const auto fresh = make_sample(binding(13), 3, boot + 300ms, 0);
    EXPECT_EQ(guard.evaluate(restored, device(fresh), 300, boot + 300ms, 1s).state, BessDirectionState::zero_required);
}

TEST_F(BessDirection, RejectsFuzzyZeroAndDoesNotTreatIdleTelemetryAsReadback) {
    const auto initial = make_sample(binding(13), 1, boot, 1000);
    EXPECT_EQ(guard.evaluate(scope, device(initial), -300, boot, 1s).state, BessDirectionState::zero_required);
    auto trace = claim_zero(*initial, 1.0);
    ASSERT_TRUE(trace);
    const auto zero = make_sample(binding(13), 2, boot + 200ms, 0);
    EXPECT_EQ(guard.evaluate(scope, device(zero), -300, boot + 200ms, 1s).state, BessDirectionState::zero_required);
}
}  // namespace
}  // namespace sbk::edge::control
