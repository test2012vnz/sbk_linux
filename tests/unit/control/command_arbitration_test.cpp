#include <sbk_edge/control/command_arbitration.hpp>

#include <gtest/gtest.h>

#include <chrono>

namespace sbk::edge::control {
namespace {
using namespace std::chrono_literals;
using Source = CommandSource;
using Admission = CommandAdmission;
using Completion = DispatchCompletion;

constexpr CommandTarget target{{{{1}}, 203, 2, 3}, 4};
constexpr CommandArbiter::TimePoint now{10s};
constexpr CommandPriorities priorities{5, 5, 4, 3, 3, 2, 1};
constexpr PowerPermission safe{-2000, 5000};

CommandLease lease(Source source, std::uint64_t generation = 1, const CommandTarget& device = target) {
    return {device, source, generation};
}

PowerIntent intent(CommandLease owner, std::uint64_t id = 1, std::int32_t watts = 100,
    CommandArbiter::TimePoint deadline = now + 2s) {
    return {owner, id, watts, deadline};
}

TEST(CommandArbitration, HigherPriorityPreemptsAndEqualPriorityKeepsCurrentOwner) {
    CommandArbiter arbiter(target, 3s, priorities);
    for (const auto source : {Source::schedule, Source::local, Source::modbus, Source::iec104,
                              Source::external_master, Source::web, Source::cloud}) {
        ASSERT_TRUE(arbiter.activate(lease(source)));
    }
    EXPECT_EQ(arbiter.submit(intent(lease(Source::schedule)), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::local)), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::modbus)), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::iec104)), now, safe), Admission::priority_conflict);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::external_master)), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::web)), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::cloud)), now, safe), Admission::priority_conflict);
    const auto latest = intent(lease(Source::web), 2, -200);
    EXPECT_EQ(arbiter.submit(latest, now, safe), Admission::accepted);
    EXPECT_FALSE(arbiter.is_current(latest, now, safe));
    EXPECT_EQ(arbiter.claim(now, safe), latest);
    EXPECT_TRUE(arbiter.is_current(latest, now, safe));
    EXPECT_EQ(arbiter.complete(latest, now, safe), Completion::current);
    EXPECT_TRUE(arbiter.is_current(latest, now, safe));
    EXPECT_FALSE(arbiter.claim(now, safe));
    EXPECT_TRUE(arbiter.revoke(lease(Source::web)));
    EXPECT_FALSE(arbiter.is_current(latest, now, safe));
    EXPECT_FALSE(arbiter.claim(now, safe));
    EXPECT_EQ(arbiter.submit(intent(lease(Source::cloud)), now, safe), Admission::duplicate);
    EXPECT_EQ(arbiter.submit(intent(lease(Source::cloud), 2), now, safe), Admission::accepted);
}

TEST(CommandArbitration, ChecksDeadlineAndReplaysWithoutRevivingOlderTargets) {
    CommandArbiter arbiter(target, 3s, priorities);
    const auto owner = lease(Source::local);
    ASSERT_TRUE(arbiter.activate(owner));
    EXPECT_EQ(arbiter.submit(intent(owner, 1, 100, now), now, safe), Admission::expired);
    EXPECT_EQ(arbiter.submit(intent(owner, 1), now, safe), Admission::duplicate);
    EXPECT_EQ(arbiter.submit(intent(owner, 2, 100, now + 3s + 1ns), now, safe), Admission::invalid);
    EXPECT_EQ(arbiter.submit(intent(owner, 3), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.submit(intent(owner, 2), now, safe), Admission::stale);
    EXPECT_EQ(arbiter.submit(intent(owner, 3, -200), now, safe), Admission::duplicate);
    EXPECT_FALSE(arbiter.claim(now + 2s, safe));
    EXPECT_EQ(arbiter.submit(intent(owner, 3, -200, now + 4s), now + 2s, safe), Admission::duplicate);
    EXPECT_EQ(arbiter.submit(intent(owner, 4, -200, now + 5s), now + 2s, safe), Admission::accepted);
}

TEST(CommandArbitration, RechecksSafetyOnDispatchAndDoesNotResumeAfterGateFailure) {
    CommandArbiter arbiter(target, 3s, priorities);
    const auto owner = lease(Source::external_master);
    ASSERT_TRUE(arbiter.activate(owner));
    EXPECT_EQ(arbiter.submit(intent(owner, 1, 5001), now, safe), Admission::protection_denied);
    const auto zero = intent(owner, 2, 0);
    EXPECT_EQ(arbiter.submit(zero, now, safe), Admission::accepted);
    EXPECT_FALSE(arbiter.claim(now, std::nullopt));
    EXPECT_FALSE(arbiter.claim(now, safe));
    EXPECT_EQ(arbiter.submit(zero, now, safe), Admission::duplicate);
    EXPECT_EQ(arbiter.submit(intent(owner, 3, -200), now, safe), Admission::accepted);
    EXPECT_FALSE(arbiter.claim(now, PowerPermission{0, 5000}));
    EXPECT_EQ(arbiter.submit(intent(owner, 4, -200), now, safe), Admission::accepted);
    const auto dispatch = arbiter.claim(now, safe);
    ASSERT_TRUE(dispatch);
    EXPECT_EQ(arbiter.complete(*dispatch, now, std::nullopt), Completion::retired);
    EXPECT_FALSE(arbiter.claim(now, safe));
}

TEST(CommandArbitration, LateDisconnectCannotRevokeNewLeaseAndNoCommandResumes) {
    CommandArbiter arbiter(target, 3s, priorities);
    const auto first = lease(Source::modbus);
    const auto next = lease(Source::modbus, 2);
    ASSERT_TRUE(arbiter.activate(first));
    EXPECT_EQ(arbiter.submit(intent(first), now, safe), Admission::accepted);
    EXPECT_TRUE(arbiter.revoke(first));
    EXPECT_FALSE(arbiter.activate(first));
    EXPECT_EQ(arbiter.submit(intent(first, 2), now, safe), Admission::lease_inactive);
    EXPECT_TRUE(arbiter.activate(next));
    EXPECT_FALSE(arbiter.revoke(first));
    EXPECT_FALSE(arbiter.claim(now, safe));
    EXPECT_EQ(arbiter.submit(intent(next), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.claim(now, safe), intent(next));
}

TEST(CommandArbitration, BindingChangeRetiresOldDispatchUntilExactQuiescence) {
    CommandArbiter arbiter(target, 3s, priorities);
    const auto old_owner = lease(Source::local);
    ASSERT_TRUE(arbiter.activate(old_owner));
    const auto old_intent = intent(old_owner);
    EXPECT_EQ(arbiter.submit(old_intent, now, safe), Admission::accepted);
    ASSERT_EQ(arbiter.claim(now, safe), old_intent);

    auto replacement = target;
    ++replacement.binding.identity_generation;
    EXPECT_FALSE(arbiter.replace_target(replacement));
    ++replacement.authority_generation;
    ASSERT_TRUE(arbiter.replace_target(replacement));
    const auto new_owner = lease(Source::local, 1, replacement);
    ASSERT_TRUE(arbiter.activate(new_owner));
    EXPECT_FALSE(arbiter.activate(old_owner));
    EXPECT_EQ(arbiter.submit(intent(old_owner, 2), now, safe), Admission::lease_inactive);
    EXPECT_EQ(arbiter.submit(intent(new_owner), now, safe), Admission::dispatch_busy);
    EXPECT_FALSE(arbiter.is_current(old_intent, now, safe));
    EXPECT_EQ(arbiter.complete(intent(new_owner), now, safe), Completion::unknown);
    EXPECT_EQ(arbiter.complete(old_intent, now, safe), Completion::retired);
    EXPECT_FALSE(arbiter.claim(now, safe));
    EXPECT_EQ(arbiter.submit(intent(new_owner), now, safe), Admission::duplicate);
    EXPECT_EQ(arbiter.submit(intent(new_owner, 2), now, safe), Admission::accepted);
    EXPECT_EQ(arbiter.claim(now, safe), intent(new_owner, 2));
}

TEST(CommandArbitration, DeadlineAndOwnerLossCannotFreeBusyTransportPrematurely) {
    CommandArbiter arbiter(target, 3s, priorities);
    const auto first = lease(Source::schedule);
    const auto higher = lease(Source::web);
    ASSERT_TRUE(arbiter.activate(first));
    ASSERT_TRUE(arbiter.activate(higher));
    const auto dispatched = intent(first);
    ASSERT_EQ(arbiter.submit(dispatched, now, safe), Admission::accepted);
    ASSERT_EQ(arbiter.claim(now, safe), dispatched);
    ASSERT_TRUE(arbiter.revoke(first));
    arbiter.refresh(now + 2s, safe);
    EXPECT_EQ(arbiter.submit(intent(higher, 1, 100, now + 3s), now + 2s, safe), Admission::dispatch_busy);
    EXPECT_EQ(arbiter.complete(dispatched, now + 2s, safe), Completion::retired);
    EXPECT_EQ(arbiter.complete(dispatched, now + 2s, safe), Completion::unknown);
    EXPECT_EQ(arbiter.submit(intent(higher, 2, 100, now + 3s), now + 2s, safe), Admission::accepted);
}

TEST(CommandArbitration, RejectsDisabledSourceInvalidTargetAndEarlierClock) {
    CommandArbiter arbiter(target, 3s, {0, 0, 0, 0, 0, 2, 0});
    EXPECT_FALSE(arbiter.activate(lease(Source::web)));
    EXPECT_FALSE(arbiter.activate(lease(Source::count)));
    EXPECT_FALSE(arbiter.activate(lease(Source::local, 0)));
    const auto local = lease(Source::local);
    ASSERT_TRUE(arbiter.activate(local));
    auto other_device = target;
    ++other_device.binding.device_id;
    ++other_device.authority_generation;
    EXPECT_FALSE(arbiter.replace_target(other_device));
    EXPECT_EQ(arbiter.submit(intent(local, 0), now, safe), Admission::invalid);
    EXPECT_EQ(arbiter.submit(intent(local, 1, 100, CommandArbiter::TimePoint::max()), now, safe), Admission::invalid);
    EXPECT_EQ(arbiter.submit(intent(local, 2), now, safe), Admission::accepted);
    EXPECT_FALSE(arbiter.claim(now - 1ns, safe));
    ASSERT_EQ(arbiter.claim(now, safe), intent(local, 2));
    EXPECT_EQ(arbiter.complete(intent(local, 2), now - 1ns, safe), Completion::retired);
    EXPECT_FALSE(arbiter.claim(now, safe));
}
}  // namespace
}  // namespace sbk::edge::control
