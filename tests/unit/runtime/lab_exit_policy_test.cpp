#include "lab_exit_policy.hpp"

#include <gtest/gtest.h>

namespace {
using namespace sbk::edge::runtime;
using sbk::edge::domain::RuntimeLifecycle;

TEST(LabExitPolicy, CleanStopWithOutputFailureReturnsOutputError) {
    RuntimeDiagnostics diagnostics;
    diagnostics.lifecycle = RuntimeLifecycle::stopped;
    EXPECT_EQ(detail::lab_output_failure_exit(0, true, true, diagnostics), 8);
}
TEST(LabExitPolicy, FailedRuntimeWithSuccessfulCleanupKeepsRuntimeError) {
    RuntimeDiagnostics diagnostics;
    diagnostics.lifecycle = RuntimeLifecycle::failed;
    diagnostics.failure = RuntimeFailure{RuntimeError::heartbeat_expired, {}, {}};
    EXPECT_EQ(detail::lab_output_failure_exit(0, true, true, diagnostics), 7);
}
TEST(LabExitPolicy, FailedRuntimeWithoutDetailedFailureStillKeepsRuntimeError) {
    RuntimeDiagnostics diagnostics;
    diagnostics.lifecycle = RuntimeLifecycle::failed;
    EXPECT_EQ(detail::lab_output_failure_exit(0, true, true, diagnostics), 7);
}
TEST(LabExitPolicy, StartupRejectionIsNotClassifiedAsPostStartupFailure) {
    RuntimeDiagnostics diagnostics;
    diagnostics.lifecycle = RuntimeLifecycle::failed;
    diagnostics.failure = RuntimeFailure{RuntimeError::profile_failed, {}, {}};
    EXPECT_EQ(detail::lab_output_failure_exit(4, false, true, diagnostics), 8);
}
TEST(LabExitPolicy, CleanupWaitFailureKeepsRuntimeError) {
    EXPECT_EQ(detail::lab_output_failure_exit(0, true, false, RuntimeDiagnostics{}), 7);
}
TEST(LabExitPolicy, IncompleteCleanupKeepsRuntimeErrorBeforeOrAfterStartup) {
    RuntimeDiagnostics diagnostics;
    diagnostics.cleanup_complete = false;
    EXPECT_EQ(detail::lab_output_failure_exit(6, false, true, diagnostics), 7);
    EXPECT_EQ(detail::lab_output_failure_exit(0, true, true, diagnostics), 7);
}
TEST(LabExitPolicy, DetailedCleanupFailureKeepsRuntimeError) {
    RuntimeDiagnostics diagnostics;
    diagnostics.cleanup_failure = RuntimeFailure{RuntimeError::shutdown_timeout, {}, {}};
    EXPECT_EQ(detail::lab_output_failure_exit(0, true, true, diagnostics), 7);
}
TEST(LabExitPolicy, PreviouslyDetectedUnexpectedStopKeepsRuntimeError) {
    RuntimeDiagnostics diagnostics;
    diagnostics.lifecycle = RuntimeLifecycle::stopped;
    EXPECT_EQ(detail::lab_output_failure_exit(7, true, true, diagnostics), 7);
}

}  // namespace
