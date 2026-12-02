#include "boot-effect-lab-wire.h"
#include "boot-commit-lab-wire.h"
#include <gtest/gtest.h>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <fcntl.h>
#include <unistd.h>

namespace {
sbk_lab_guard_reply permit() {
    sbk_lab_guard_reply value{}; value.issued_monotonic_ms = 1000; value.issued_boottime_ms = 5000; value.deadline_ms = 1500; value.suspend_ms = 5; return value;
}
TEST(NorGuardClock, OriginalDeadlineIsExclusiveAndCannotBeExtendedByReceipt) {
    auto value = permit(); EXPECT_TRUE(sbk_lab_guard_clock_valid(&value, 1000, 5000)); EXPECT_TRUE(sbk_lab_guard_clock_valid(&value, 1499, 5499));
    EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1500, 5500)); EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 2000, 6000));
}
TEST(NorGuardClock, RejectsRegressionOfEitherClock) {
    const auto value = permit(); EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 999, 5000)); EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1000, 4999));
    EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, -1, -1));
}
TEST(NorGuardClock, SuspendUsesFixedOriginalOffsetInBothDirections) {
    const auto value = permit(); EXPECT_TRUE(sbk_lab_guard_clock_valid(&value, 1100, 5105)); EXPECT_TRUE(sbk_lab_guard_clock_valid(&value, 1100, 5095));
    EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1100, 5106)); EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1100, 5094));
}
TEST(NorGuardClock, RejectsMalformedAndExcessivelyLongWindow) {
    auto value = permit(); value.deadline_ms = 6000; EXPECT_TRUE(sbk_lab_guard_clock_valid(&value, 1000, 5000));
    value.deadline_ms = 6001; EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1000, 5000)); value.deadline_ms = 1000; EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1000, 5000));
    value = permit(); value.suspend_ms = 0; EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1000, 5000));
    value.suspend_ms = 6; EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, 1000, 5000));
}
TEST(NorGuardClock, RejectsOverflowSizedClockAndMissingPermit) {
    const auto value = permit(); EXPECT_FALSE(sbk_lab_guard_clock_valid(&value, std::numeric_limits<std::int64_t>::max(), 5000));
    auto huge = value; huge.issued_boottime_ms = std::numeric_limits<std::int64_t>::max(); EXPECT_FALSE(sbk_lab_guard_clock_valid(&huge, 1000, 5000));
    EXPECT_FALSE(sbk_lab_guard_clock_valid(nullptr, 1000, 5000));
}
TEST(NorGuardClock, StartWithoutPrivateParentPreparationIsDenied) {
    EXPECT_EQ(sbk_lab_guard_start(), -1); EXPECT_EQ(errno, EPERM);
}
TEST(NorCommitGate, RequiresClosedVersionStageAndExactOperationRequest) {
    sbk_lab_commit_event event{};
    event.binding.magic = SBK_LAB_COMMIT_MAGIC; event.binding.version = SBK_LAB_COMMIT_VERSION;
    event.binding.stage = SBK_LAB_BEFORE_COMMIT; event.binding.operation[0] = 1; event.binding.request_sha256[0] = 2;
    auto ack = event.binding; EXPECT_TRUE(sbk_lab_commit_ack_valid(&event, &ack));
    ack.operation[0] ^= 1; EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack)); ack = event.binding;
    ack.request_sha256[0] ^= 1; EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack)); ack = event.binding;
    ack.stage = SBK_LAB_AFTER_COMMIT; EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack));
    event.binding.stage = SBK_LAB_AFTER_COMMIT; EXPECT_TRUE(sbk_lab_commit_ack_valid(&event, &ack));
    for (const auto stage : {0U, 3U, std::numeric_limits<std::uint32_t>::max()}) {
        event.binding.stage = stage; ack = event.binding; EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack));
    }
    event.binding.stage = SBK_LAB_BEFORE_COMMIT; event.binding.version = 2; ack = event.binding;
    EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack)); event.binding.version = SBK_LAB_COMMIT_VERSION;
    event.binding.reserved = 1; ack = event.binding; EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack));
    event.binding.reserved = 0; event.validated_monotonic_ms = -1; ack = event.binding;
    EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, &ack));
    EXPECT_FALSE(sbk_lab_commit_ack_valid(nullptr, &ack)); EXPECT_FALSE(sbk_lab_commit_ack_valid(&event, nullptr));
}
TEST(NorCommitGate, EntryRejectsAnOrdinaryDescriptorInReservedTestSlot) {
    ASSERT_EXIT({
        (void)::close(7); const int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (fd < 0 || ::dup2(fd, 7) < 0) { ::_exit(2); }
        ::_exit(sbk_lab_guard_init() == -1 && errno == EPERM ? 0 : 1);
    }, ::testing::ExitedWithCode(0), "denied before first erase");
}
}  // namespace
