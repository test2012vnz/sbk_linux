#include <sbk_edge/control/tou_schedule.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <span>

namespace sbk::edge::control {
namespace {
using namespace std::chrono;
using namespace std::chrono_literals;
constexpr sys_days monday{2000y / January / 3};
constexpr TouPolicy vietnam{9, 420, TouOutsideMode::follow_strategy, true};
constexpr TouWindow charge{23, 1U, 8 * 60, 9 * 60, -10000, TouChargePriority::charge_first, true, true};
constexpr TouWindow sunday_night{24, 1U << 6, 23 * 60, 60, 10000, TouChargePriority::load_first, true, false};

TEST(TouSchedule, MatchesAsterMondayUtcPlusSevenAndExclusiveBoundary) {
    const auto built = TouSchedule::build(vietnam, std::span(&charge, 1));
    ASSERT_TRUE(built.schedule);
    const auto evaluate = [&](sys_seconds utc) { return built.schedule->evaluate({utc, 6, true}); };
    EXPECT_EQ(evaluate(monday + 1h - 1s).state, TouState::follow_strategy);
    const auto start = evaluate(monday + 1h);
    EXPECT_EQ(start.state, TouState::in_window);
    EXPECT_EQ(start.window_id, 23U);
    EXPECT_EQ(start.target_w, -10000);
    EXPECT_EQ(start.policy_revision, 9U);
    EXPECT_EQ(start.clock_generation, 6U);
    EXPECT_EQ(start.priority, TouChargePriority::charge_first);
    EXPECT_TRUE(start.grid_charge_allowed);
    EXPECT_EQ(evaluate(monday + 2h - 1s).target_w, -10000);
    EXPECT_EQ(evaluate(monday + 2h).state, TouState::follow_strategy);
}

TEST(TouSchedule, MatchesSundayWindowAcrossMidnightAndWeekBoundary) {
    const auto built = TouSchedule::build(vietnam, std::span(&sunday_night, 1));
    ASSERT_TRUE(built.schedule);
    const auto local_monday_midnight = monday - 7h;
    EXPECT_EQ(built.schedule->evaluate({local_monday_midnight - 1s, 1, true}).state, TouState::in_window);
    EXPECT_EQ(built.schedule->evaluate({local_monday_midnight + 30min, 1, true}).target_w, 10000);
    EXPECT_EQ(built.schedule->evaluate({local_monday_midnight + 1h, 1, true}).state, TouState::follow_strategy);
    EXPECT_EQ(built.schedule->evaluate({local_monday_midnight + days(1) + 30min, 1, true}).state, TouState::follow_strategy);
}

TEST(TouSchedule, UsesNegativeMinuteOffsetAndSeparatesIdleFromNoProposal) {
    const TouPolicy policy{1, -330, TouOutsideMode::idle, true};
    const auto built = TouSchedule::build(policy, std::span(&sunday_night, 1));
    ASSERT_TRUE(built.schedule);
    EXPECT_EQ(built.schedule->evaluate({monday + 4h + 45min, 1, true}).state, TouState::in_window);
    const auto idle = built.schedule->evaluate({monday + 6h + 30min, 1, true});
    EXPECT_EQ(idle.state, TouState::idle);
    EXPECT_EQ(idle.target_w, 0);
    EXPECT_FALSE(idle.window_id);
    const auto unsynced = built.schedule->evaluate({monday + 6h + 30min, 2, false});
    EXPECT_EQ(unsynced.state, TouState::clock_untrusted);
    EXPECT_FALSE(unsynced.target_w);
    EXPECT_EQ(unsynced.clock_generation, 2U);
    EXPECT_EQ(built.schedule->evaluate({monday + 6h + 30min, 3, true}).state, TouState::idle);
}

TEST(TouSchedule, RejectsOverlapAcrossWeekAndAcceptsAdjacentWindows) {
    auto early_monday = charge;
    early_monday.start_minute = 30;
    early_monday.end_minute = 90;
    std::array windows{sunday_night, early_monday};
    EXPECT_EQ(TouSchedule::build(vietnam, windows).error, TouScheduleError::overlapping_windows);
    windows[1].start_minute = 60;
    const auto adjacent = TouSchedule::build(vietnam, windows);
    ASSERT_TRUE(adjacent.schedule);
    EXPECT_EQ(adjacent.schedule->evaluate({monday - 6h, 1, true}).window_id, 23U);
    windows[1].start_minute = 30;
    windows[1].enabled = false;
    EXPECT_TRUE(TouSchedule::build(vietnam, windows).schedule);
    windows[1].id = sunday_night.id;
    EXPECT_EQ(TouSchedule::build(vietnam, windows).error, TouScheduleError::duplicate_window_id);
}

TEST(TouSchedule, ValidatesPolicyAndWindowBounds) {
    std::array<TouWindow, max_tou_windows + 1> overflow{};
    EXPECT_EQ(TouSchedule::build(vietnam, overflow).error, TouScheduleError::too_many_windows);
    EXPECT_EQ(TouSchedule::build(vietnam, {}).error, TouScheduleError::no_enabled_windows);
    auto policy = vietnam;
    policy.timezone_offset_minutes = 841;
    EXPECT_EQ(TouSchedule::build(policy, std::span(&charge, 1)).error, TouScheduleError::invalid_policy);
    auto invalid = charge;
    invalid.weekdays = 0x80U;
    EXPECT_EQ(TouSchedule::build(vietnam, std::span(&invalid, 1)).error, TouScheduleError::invalid_window);
    invalid = charge;
    invalid.end_minute = 1440;
    EXPECT_EQ(TouSchedule::build(vietnam, std::span(&invalid, 1)).error, TouScheduleError::invalid_window);
    invalid = charge;
    invalid.target_w = 1000000100;
    EXPECT_EQ(TouSchedule::build(vietnam, std::span(&invalid, 1)).error, TouScheduleError::invalid_window);
    invalid.target_w = 50;
    EXPECT_EQ(TouSchedule::build(vietnam, std::span(&invalid, 1)).error, TouScheduleError::invalid_window);
    invalid.target_w = 0;
    invalid.enabled = false;
    EXPECT_EQ(TouSchedule::build(vietnam, std::span(&invalid, 1)).error, TouScheduleError::no_enabled_windows);
}

TEST(TouSchedule, BlocksOutOfRangeClockAndKeepsAnExplicitZeroWindow) {
    auto stop = charge;
    stop.target_w = 0;
    const auto built = TouSchedule::build(vietnam, std::span(&stop, 1));
    ASSERT_TRUE(built.schedule);
    EXPECT_EQ(built.schedule->evaluate({monday, 0, true}).state, TouState::clock_untrusted);
    EXPECT_EQ(built.schedule->evaluate({sys_days{1999y / December / 31}, 1, true}).state, TouState::clock_untrusted);
    EXPECT_EQ(built.schedule->evaluate({sys_days{2100y / January / 1}, 1, true}).state, TouState::clock_untrusted);
    const auto active = built.schedule->evaluate({monday + 1h, 2, true});
    EXPECT_EQ(active.state, TouState::in_window);
    EXPECT_EQ(active.target_w, 0);
    EXPECT_EQ(active.window_id, 23U);
    EXPECT_EQ(active.priority, TouChargePriority::load_first);
    EXPECT_FALSE(active.grid_charge_allowed);
    auto disabled = vietnam;
    disabled.enabled = false;
    disabled.outside_mode = TouOutsideMode::idle;
    const auto inactive = TouSchedule::build(disabled, {});
    ASSERT_TRUE(inactive.schedule);
    EXPECT_EQ(inactive.schedule->evaluate({monday, 1, true}).state, TouState::disabled);
    EXPECT_FALSE(inactive.schedule->evaluate({monday, 1, true}).target_w);
}
}  // namespace
}  // namespace sbk::edge::control
