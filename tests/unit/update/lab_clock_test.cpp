#include "lab_clock.hpp"
#include <gtest/gtest.h>
#include <array>
#include <limits>
#include <vector>

namespace {
using sbk::edge::update::ClockPair;
using sbk::edge::update::development::sample_lab_clock;
struct Readings {
    std::vector<timespec> values;
    std::size_t calls{};
    int failure{-1};
    int operator()(clockid_t id, timespec* value) noexcept {
        constexpr std::array<clockid_t, 3> clocks{CLOCK_MONOTONIC, CLOCK_BOOTTIME, CLOCK_MONOTONIC};
        EXPECT_EQ(id, clocks[calls % clocks.size()]);
        const auto index = calls++;
        if (static_cast<int>(index) == failure || index >= values.size()) { return -1; }
        *value = values[index]; return 0;
    }
    void bracket(long first, long boot, long last) {
        values.insert(values.end(), {{0, first * 1'000'000}, {0, boot * 1'000'000}, {0, last * 1'000'000}});
    }
};
TEST(UpdateLabClock, ReturnsFreshBracketAfterSchedulerDelay) {
    Readings readings; readings.bracket(10, 111, 20); readings.bracket(25, 126, 28); readings.bracket(30, 131, 32);
    const auto result = sample_lab_clock(readings);
    ASSERT_TRUE(result); EXPECT_EQ(*result, (ClockPair{30, 131})); EXPECT_EQ(readings.calls, 9U);
}
TEST(UpdateLabClock, StopsAfterFourInconclusiveBrackets) {
    Readings readings;
    for (unsigned i = 0; i < 5; ++i) { readings.bracket(10, 110, i < 4 ? 13 : 10); }
    EXPECT_FALSE(sample_lab_clock(readings)); EXPECT_EQ(readings.calls, 12U);
}
TEST(UpdateLabClock, AcceptsTwoMillisecondsButNotThree) {
    Readings readings; readings.bracket(10, 210, 13); readings.bracket(20, 220, 22);
    const auto result = sample_lab_clock(readings);
    ASSERT_TRUE(result); EXPECT_EQ(*result, (ClockPair{20, 220})); EXPECT_EQ(readings.calls, 6U);
}
TEST(UpdateLabClock, DoesNotRetryOrHideClockSyscallErrors) {
    for (int position = 0; position < 3; ++position) {
        Readings readings; readings.bracket(10, 110, 10); readings.failure = position;
        EXPECT_FALSE(sample_lab_clock(readings)); EXPECT_EQ(readings.calls, static_cast<unsigned>(position + 1));
    }
}
TEST(UpdateLabClock, RejectsBackwardClockWithoutRetry) {
    Readings readings; readings.bracket(10, 110, 9); readings.bracket(20, 120, 20);
    EXPECT_FALSE(sample_lab_clock(readings)); EXPECT_EQ(readings.calls, 3U);
}
TEST(UpdateLabClock, RejectsMalformedOrOverflowingTimestampWithoutRetry) {
    for (const auto invalid : std::array<timespec, 4>{{{-1, 0}, {0, -1}, {0, 1'000'000'000},
             {std::numeric_limits<time_t>::max(), 0}}}) {
        for (std::size_t position = 0; position < 3; ++position) {
            Readings readings; readings.bracket(10, 110, 10); readings.values[position] = invalid;
            EXPECT_FALSE(sample_lab_clock(readings)); EXPECT_EQ(readings.calls, 3U);
        }
    }
}
TEST(UpdateLabClock, PreservesBoottimeOffsetForSuspendValidationByCaller) {
    Readings readings; readings.bracket(10, 110, 13); readings.bracket(20, 920, 21);
    const auto result = sample_lab_clock(readings);
    ASSERT_TRUE(result); EXPECT_EQ(*result, (ClockPair{20, 920}));
}
}  // namespace
