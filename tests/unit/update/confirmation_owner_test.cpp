#include <sbk_edge/update/confirmation_owner.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <functional>
#include <stdexcept>

namespace sbk::edge::update {
namespace {
using Phase = ConfirmationPhase;
using Reason = ConfirmationReason;
using Outcome = TrialJournalOutcome;
TrialBinding binding() { return {{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}; }
class Clock final : public UpdateClock {
public:
    std::optional<ClockPair> value{ClockPair{1000, 1100}};
    std::optional<ClockPair> now() const noexcept override { return value; }
    void set(std::int64_t ms) { value = ClockPair{ms, ms + 100}; }
    void advance(std::int64_t ms) { value->monotonic_ms += ms; value->boottime_ms += ms; }
};
class Ids final : public UpdateOperationIds {
public:
    std::optional<Identity> value{Identity{9}};
    unsigned calls{};
    std::optional<Identity> next(const UpdateWindow& window) override { ++calls; return window.live() ? value : std::nullopt; }
};
class Backend final : public UpdateBackend {
public:
    explicit Backend(Clock& time) : clock(time) {
        info.binding = binding(); info.begin = {1000, 1100}; info.current_boot = info.binding.boot;
        info.max_attempts = 2; info.phase = BackendPhase::trial; info.admitted = info.rollback_permitted = true;
    }
    BackendObservation inspect(const UpdateWindow& window) override {
        ++inspections;
        if (on_inspect) { on_inspect(); }
        auto result = info;
        result.sampled_ms = clock.value ? clock.value->monotonic_ms : -1;
        if (stale) { result.sampled_ms = window.issued.monotonic_ms - 1; }
        return result;
    }
    BackendAction confirm(const TrialBinding& expected, const Identity& operation, const UpdateWindow& window) override {
        ++confirm_calls; last_deadline = window.deadline_ms; last_issued = window.issued.monotonic_ms;
        if (on_confirm) { return on_confirm(expected, operation, window); }
        if (!window.live() || info.binding != expected || info.current_boot != expected.boot || info.phase != BackendPhase::trial) { return BackendAction::rejected; }
        info.phase = BackendPhase::confirmed; info.operation = operation; ++effects;
        return BackendAction::accepted;
    }
    BackendAction request_rollback(const TrialBinding& expected, const Identity& operation, const UpdateWindow& window) override {
        ++rollback_calls;
        if (on_rollback) { return on_rollback(expected, operation, window); }
        if (!window.live() || info.binding != expected || info.current_boot != expected.boot || !info.rollback_permitted) { return BackendAction::rejected; }
        info.phase = BackendPhase::rollback_pending; info.operation = operation;
        return BackendAction::accepted;
    }
    Clock& clock;
    BackendObservation info;
    unsigned inspections{}, confirm_calls{}, rollback_calls{}, effects{};
    std::int64_t last_deadline{}, last_issued{};
    bool stale{};
    std::function<void()> on_inspect;
    std::function<BackendAction(const TrialBinding&, const Identity&, const UpdateWindow&)> on_confirm, on_rollback;
};
class ConfirmationTest : public ::testing::Test {
protected:
    void SetUp() override { restart(); }
    void restart(ConfirmationOptions options = {}) {
        owner.reset(); journal.reset();
        journal = std::make_unique<TrialJournal>(std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults));
        owner = std::make_unique<ConfirmationOwner>(*journal, backend, clock, ids, options, stop.get_token());
    }
    void enroll() { ASSERT_EQ(owner->enroll(true).phase, Phase::waiting_health); }
    ConfirmationReport sample(std::int64_t ms, bool good = true) {
        clock.set(ms); ++sequence;
        const auto& context = backend.info.binding;
        return owner->observe({context, {7}, {8}, sequence, ms, good, good, good, good, good});
    }
    ConfirmationReport healthy(std::int64_t start = 1000) {
        ConfirmationReport report;
        for (auto ms = start; ms <= start + 5000; ms += 1000) { report = sample(ms); }
        return report;
    }
    file_test::TempRoot root;
    Clock clock;
    Ids ids;
    Backend backend{clock};
    std::stop_source stop;
    std::shared_ptr<file_test::FaultControl> faults = std::make_shared<file_test::FaultControl>();
    std::unique_ptr<TrialJournal> journal;
    std::unique_ptr<ConfirmationOwner> owner;
    std::uint64_t sequence{};
};
TEST(UpdateWindow, DeadlineClockAndCancellationAreCheckedAtEffectTime) {
    Clock clock; std::stop_source stop;
    UpdateWindow window{clock, {1000, 1100}, 1500, 5, stop.get_token()};
    EXPECT_TRUE(window.live()); clock.set(1499); EXPECT_TRUE(window.live());
    clock.set(1500); EXPECT_FALSE(window.live()); clock.set(999); EXPECT_FALSE(window.live());
    clock.set(1000); clock.value->boottime_ms += 6; EXPECT_FALSE(window.live());
    clock.set(1000); stop.request_stop(); EXPECT_FALSE(window.live());
    clock.value.reset(); EXPECT_FALSE(window.live());
}
TEST_F(ConfirmationTest, MissingJournalNeverBootstrapsThroughResumeOrDefaultEnroll) {
    EXPECT_EQ(owner->resume().reason, Reason::not_initialized);
    EXPECT_EQ(owner->enroll().reason, Reason::not_initialized);
    EXPECT_FALSE(std::filesystem::exists(root.path / "trial-state.json"));
    EXPECT_EQ(backend.confirm_calls, 0U);
}
TEST_F(ConfirmationTest, UnadmittedWrongBootAndStaleBackendCannotEnroll) {
    backend.info.admitted = false; EXPECT_EQ(owner->enroll(true).reason, Reason::context_mismatch);
    backend.info.admitted = true; ++backend.info.current_boot[0]; EXPECT_EQ(owner->enroll(true).reason, Reason::context_mismatch);
    backend.info.current_boot = backend.info.binding.boot; backend.stale = true;
    EXPECT_EQ(owner->enroll(true).reason, Reason::backend_unavailable);
    EXPECT_FALSE(std::filesystem::exists(root.path / "trial-state.json"));
}
TEST_F(ConfirmationTest, DurableIntentMustPrecedeConfirmAndReceiptMustPrecedeConfirmed) {
    enroll(); bool intent_seen = false;
    backend.on_confirm = [&](const auto& expected, const auto& operation, const auto& window) {
        const auto current = journal->current();
        intent_seen = current && current->trial->phase == TrialPhase::confirm_intent && current->trial->binding == expected && current->trial->operation == operation;
        EXPECT_TRUE(intent_seen); EXPECT_TRUE(window.live());
        backend.info.phase = BackendPhase::confirmed; backend.info.operation = operation; ++backend.effects;
        return BackendAction::indeterminate;
    };
    const auto result = healthy();
    EXPECT_EQ(result.phase, Phase::confirmed); EXPECT_TRUE(intent_seen);
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.effects, 1U);
    EXPECT_LE(backend.last_deadline, 7500);
    ASSERT_TRUE(result.snapshot); EXPECT_EQ(result.snapshot->trial->phase, TrialPhase::confirmed);
}
TEST_F(ConfirmationTest, AcceptedWithoutReceiptNeverMeansConfirmed) {
    enroll();
    backend.on_confirm = [](const auto&, const auto&, const auto&) { return BackendAction::accepted; };
    EXPECT_EQ(healthy().phase, Phase::waiting_backend);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
    EXPECT_EQ(backend.effects, 0U);
}
TEST_F(ConfirmationTest, PendingConfirmIsQueriedWithoutRepeatingOrOverwritingWithRollback) {
    enroll();
    backend.on_confirm = [&](const auto&, const auto& operation, const auto&) {
        // Effect happened within its lease; readback/receipt is not yet verified.
        backend.info.phase = BackendPhase::confirm_pending; backend.info.operation = operation; ++backend.effects;
        return BackendAction::accepted;
    };
    EXPECT_EQ(healthy().phase, Phase::waiting_backend);
    EXPECT_EQ(sample(6100, false).phase, Phase::waiting_backend);
    EXPECT_EQ(owner->request_rollback().reason, Reason::backend_pending);
    clock.advance(1000); EXPECT_EQ(owner->tick().phase, Phase::waiting_backend);
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.rollback_calls, 0U);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
    backend.info.phase = BackendPhase::confirmed; clock.advance(1000);
    EXPECT_EQ(owner->tick().phase, Phase::confirmed);
}
TEST_F(ConfirmationTest, HealthExpiryDuringIntentIoPreventsEffectAndRequiresNewWindow) {
    enroll(); bool delayed = false;
    faults->observe = [&](auto method, auto, bool done) {
        if (method == "replace" && done && !delayed) { delayed = true; clock.advance(1600); }
    };
    EXPECT_EQ(healthy().phase, Phase::waiting_health);
    EXPECT_EQ(backend.confirm_calls, 0U);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
    faults->observe = {};
    EXPECT_EQ(healthy(8000).phase, Phase::confirmed);
    EXPECT_EQ(ids.calls, 1U);
}
TEST_F(ConfirmationTest, FullWindowWaitsAfterSlowInspectAndUsesFreshProofWithoutNewProbation) {
    ConfirmationOptions options; options.operation_budget_ms = 1000; options.require_full_confirm_window = true;
    restart(options); enroll(); bool delayed{};
    backend.on_inspect = [&] {
        if (!delayed && journal->current()->trial->phase == TrialPhase::confirm_intent) { delayed = true; clock.advance(600); }
    };
    const auto waiting = healthy();
    EXPECT_EQ(waiting.phase, Phase::waiting_health); EXPECT_EQ(waiting.health.decision, TrialDecision::eligible);
    EXPECT_EQ(backend.confirm_calls, 0U); EXPECT_EQ(backend.effects, 0U);
    const auto operation = journal->current()->trial->operation;
    EXPECT_EQ(sample(7200).phase, Phase::confirmed);
    EXPECT_EQ(journal->current()->trial->operation, operation); EXPECT_EQ(ids.calls, 1U);
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.last_deadline - backend.last_issued, 1000);
}
TEST_F(ConfirmationTest, FullWindowRechecksAfterIntentIoWhileProofRemainsEligible) {
    ConfirmationOptions options; options.operation_budget_ms = 1000; options.require_full_confirm_window = true;
    restart(options); enroll(); bool delayed{};
    faults->observe = [&](auto method, auto, bool done) {
        if (method == "replace" && done && !delayed) { delayed = true; clock.advance(600); }
    };
    EXPECT_EQ(healthy().phase, Phase::waiting_health); EXPECT_EQ(backend.confirm_calls, 0U);
    ASSERT_TRUE(delayed); const auto operation = journal->current()->trial->operation;
    EXPECT_EQ(sample(7200).phase, Phase::confirmed);
    EXPECT_EQ(journal->current()->trial->operation, operation); EXPECT_EQ(ids.calls, 1U);
    EXPECT_EQ(backend.last_deadline - backend.last_issued, 1000);
}
TEST_F(ConfirmationTest, DefaultPolicyStillAllowsAClippedLiveWindowAfterInspect) {
    ConfirmationOptions options; options.operation_budget_ms = 1000;
    restart(options); enroll(); bool delayed{};
    backend.on_inspect = [&] {
        if (!delayed && journal->current()->trial->phase == TrialPhase::confirm_intent) { delayed = true; clock.advance(600); }
    };
    EXPECT_EQ(healthy().phase, Phase::confirmed); EXPECT_EQ(backend.confirm_calls, 1U);
    EXPECT_EQ(backend.last_deadline - backend.last_issued, 900);
}
TEST_F(ConfirmationTest, FullWindowNeverRegrantsAnAlreadyPendingOperation) {
    ConfirmationOptions options; options.operation_budget_ms = 1000; options.require_full_confirm_window = true;
    restart(options); enroll();
    backend.on_confirm = [&](const auto&, const auto& operation, const auto&) {
        backend.info.phase = BackendPhase::confirm_pending; backend.info.operation = operation;
        return BackendAction::indeterminate;
    };
    EXPECT_EQ(healthy().phase, Phase::waiting_backend);
    const auto deadline = backend.last_deadline;
    const auto operation = backend.info.operation;
    for (const auto ms : {6500, 7000, 7500, 8000}) { EXPECT_EQ(sample(ms).phase, Phase::waiting_backend); }
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.last_deadline, deadline);
    EXPECT_EQ(backend.info.operation, operation); EXPECT_EQ(ids.calls, 1U);
}
TEST_F(ConfirmationTest, ContextChangeAfterIntentPreventsEffect) {
    enroll(); bool changed = false;
    faults->observe = [&](auto method, auto, bool done) {
        if (method == "replace" && done && !changed) { changed = true; ++backend.info.binding.data[0]; }
    };
    EXPECT_EQ(healthy().reason, Reason::context_mismatch);
    EXPECT_EQ(backend.confirm_calls, 0U);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
}
TEST_F(ConfirmationTest, IndeterminateIntentNeverAllowsBackendAction) {
    enroll();
    faults->fault = [](auto method, auto, bool done) -> std::optional<platform::FileError> {
        return method == "sync" && !done ? std::optional{platform::FileError::io} : std::nullopt;
    };
    EXPECT_EQ(healthy().reason, Reason::storage_failed);
    EXPECT_FALSE(journal->current()); EXPECT_EQ(backend.confirm_calls, 0U);
    faults->fault = {}; restart();
    EXPECT_EQ(owner->resume().phase, Phase::waiting_health);
    EXPECT_EQ(backend.confirm_calls, 0U);
    EXPECT_EQ(healthy(7000).phase, Phase::confirmed);
}
TEST_F(ConfirmationTest, NoSpaceBeforeIntentPreventsEffectAndResumeNeedsFreshHealth) {
    enroll();
    faults->fault = [](auto method, auto, bool done) -> std::optional<platform::FileError> {
        return method == "write" && !done ? std::optional{platform::FileError::no_space} : std::nullopt;
    };
    EXPECT_EQ(healthy().reason, Reason::storage_failed);
    EXPECT_EQ(backend.confirm_calls, 0U);
    faults->fault = {}; restart();
    EXPECT_EQ(owner->resume().phase, Phase::waiting_health);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::trial);
    EXPECT_EQ(sample(7000).phase, Phase::waiting_health);
}
TEST_F(ConfirmationTest, LostAckAfterEffectReconcilesWithoutSecondConfirmOrHealthReplay) {
    enroll();
    backend.on_confirm = [&](const auto&, const auto& operation, const auto&) -> BackendAction {
        backend.info.phase = BackendPhase::confirmed; backend.info.operation = operation; ++backend.effects;
        throw std::runtime_error("lost_ack");
    };
    EXPECT_EQ(healthy().phase, Phase::needs_reconcile);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
    restart(); clock.advance(100);
    EXPECT_EQ(owner->resume().phase, Phase::confirmed);
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.effects, 1U);
}
TEST_F(ConfirmationTest, LostJournalAckAfterBackendEffectReopensVerifiedReceipt) {
    enroll();
    faults->fault = [&](auto method, auto, bool done) -> std::optional<platform::FileError> {
        return backend.effects && method == "sync" && !done ? std::optional{platform::FileError::io} : std::nullopt;
    };
    EXPECT_EQ(healthy().reason, Reason::storage_failed);
    EXPECT_FALSE(journal->current()); EXPECT_EQ(backend.effects, 1U);
    faults->fault = {}; restart(); clock.advance(100);
    EXPECT_EQ(owner->resume().phase, Phase::confirmed);
    EXPECT_EQ(backend.confirm_calls, 1U);
}
TEST_F(ConfirmationTest, ProcessResumeResetsProbationAndNeverExtendsOriginalDeadline) {
    enroll(); (void)sample(1000); (void)sample(2000); (void)sample(3000); (void)sample(4000); (void)sample(5000);
    restart(); EXPECT_EQ(owner->resume().phase, Phase::waiting_health);
    EXPECT_EQ(sample(6000).phase, Phase::waiting_health); EXPECT_EQ(backend.confirm_calls, 0U);
    for (auto ms = 7000; ms <= 11000; ms += 1000) { (void)sample(ms); }
    EXPECT_EQ(owner->report().phase, Phase::confirmed);
    EXPECT_EQ(journal->current()->trial->begin, (ClockPair{1000, 1100}));
}
TEST_F(ConfirmationTest, DeadlineRequestsRollbackButOnlyFallbackBootReceiptCompletesIt) {
    enroll(); clock.set(121000);
    EXPECT_EQ(owner->tick().phase, Phase::rollback_requested);
    EXPECT_EQ(backend.rollback_calls, 1U); EXPECT_EQ(backend.confirm_calls, 0U);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::rollback_intent);
    backend.info.phase = BackendPhase::rolled_back; clock.advance(1000);
    EXPECT_NE(owner->tick().phase, Phase::rolled_back); // Same boot cannot prove fallback.
    ++backend.info.current_boot[0]; restart();
    EXPECT_EQ(owner->resume().phase, Phase::rolled_back);
    EXPECT_EQ(backend.rollback_calls, 1U);
}
TEST_F(ConfirmationTest, ReceiptOperationAndBindingMustMatchExactly) {
    enroll();
    backend.on_confirm = [&](const auto&, const auto&, const auto&) {
        backend.info.phase = BackendPhase::confirmed; backend.info.operation = Identity{33}; return BackendAction::accepted;
    };
    EXPECT_EQ(healthy().reason, Reason::context_mismatch);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
}
TEST_F(ConfirmationTest, ExplicitRollbackAfterConfirmUsesNewOperationAndIsRateLimited) {
    enroll(); EXPECT_EQ(healthy().phase, Phase::confirmed);
    ids.value = Identity{10}; clock.advance(1000);
    EXPECT_EQ(owner->request_rollback().phase, Phase::rollback_requested);
    EXPECT_EQ(journal->current()->trial->operation, (Identity{10}));
    EXPECT_EQ(owner->request_rollback().phase, Phase::rollback_requested);
    EXPECT_EQ(backend.rollback_calls, 1U);
    backend.info.phase = BackendPhase::rolled_back; ++backend.info.current_boot[0]; clock.advance(1000);
    EXPECT_EQ(owner->request_rollback().phase, Phase::rolled_back);
}
TEST_F(ConfirmationTest, RollbackRequestedDuringBackoffRemainsDurableForTick) {
    enroll(); EXPECT_EQ(healthy().phase, Phase::confirmed);
    ids.value = Identity{10}; clock.set(6100);
    EXPECT_EQ(owner->request_rollback().reason, Reason::rate_limited);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::rollback_intent);
    EXPECT_EQ(backend.rollback_calls, 0U);
    clock.set(6600); EXPECT_EQ(owner->tick().phase, Phase::rollback_requested);
    EXPECT_EQ(backend.rollback_calls, 1U);
}
TEST_F(ConfirmationTest, BackoffAndDispatchLimitsDoNotResetThroughResume) {
    ConfirmationOptions options; options.max_confirm_calls = 2; restart(options); enroll();
    backend.on_confirm = [](const auto&, const auto&, const auto&) { return BackendAction::rejected; };
    EXPECT_EQ(healthy().phase, Phase::waiting_backend);
    clock.advance(100); (void)owner->tick(); EXPECT_EQ(backend.confirm_calls, 1U);
    clock.advance(500); (void)owner->tick(); EXPECT_EQ(backend.confirm_calls, 2U);
    EXPECT_EQ(owner->resume().phase, Phase::waiting_health);
    (void)healthy(8000);
    EXPECT_EQ(backend.confirm_calls, 2U); EXPECT_EQ(owner->report().reason, Reason::retry_exhausted);
}
TEST_F(ConfirmationTest, RejectedRollbackIsRateLimitedAndNeverRecordedAsCompleted) {
    ConfirmationOptions options; options.max_rollback_calls = 2; restart(options); enroll();
    backend.on_rollback = [](const auto&, const auto&, const auto&) { return BackendAction::rejected; };
    EXPECT_EQ(owner->request_rollback().phase, Phase::waiting_backend);
    EXPECT_EQ(backend.rollback_calls, 1U);
    EXPECT_EQ(owner->request_rollback().reason, Reason::rate_limited);
    EXPECT_EQ(backend.rollback_calls, 1U);
    clock.set(1500); (void)owner->request_rollback(); EXPECT_EQ(backend.rollback_calls, 2U);
    clock.set(2000); EXPECT_EQ(owner->request_rollback().reason, Reason::retry_exhausted);
    EXPECT_EQ(backend.rollback_calls, 2U);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::rollback_intent);
}
TEST_F(ConfirmationTest, BackendChecksExpiryAgainImmediatelyBeforeEffect) {
    enroll();
    backend.on_confirm = [&](const auto&, const auto& operation, const auto& window) {
        clock.advance(500);
        if (window.live()) { backend.info.phase = BackendPhase::confirmed; backend.info.operation = operation; ++backend.effects; }
        return BackendAction::rejected;
    };
    EXPECT_NE(healthy().phase, Phase::confirmed);
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.effects, 0U);
}
TEST_F(ConfirmationTest, ClockUnavailableRegressionAndCancellationCannotAuthorizeConfirm) {
    enroll(); (void)sample(1000); clock.value.reset();
    EXPECT_EQ(owner->tick().reason, Reason::clock_unavailable);
    clock.set(2000); (void)sample(2000); clock.set(1900);
    EXPECT_EQ(owner->tick().reason, Reason::clock_unavailable);
    clock.set(3000); EXPECT_EQ(owner->tick().reason, Reason::clock_unavailable);
    EXPECT_EQ(backend.confirm_calls, 0U);
    stop.request_stop(); EXPECT_EQ(owner->tick().phase, Phase::cancelled);
}
TEST_F(ConfirmationTest, CancellationDuringIntentIoLeavesRecoverableIntentWithoutEffect) {
    enroll();
    faults->observe = [&](auto method, auto, bool done) { if (method == "replace" && done) { stop.request_stop(); } };
    EXPECT_EQ(healthy().phase, Phase::cancelled);
    EXPECT_EQ(backend.confirm_calls, 0U);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
}
TEST_F(ConfirmationTest, NewBootAttemptNeedsExplicitAdmissionAndMaximumIsEnforced) {
    enroll(); (void)sample(1000); (void)sample(2000);
    ++backend.info.binding.boot[0]; backend.info.binding.attempt = 2;
    backend.info.current_boot = backend.info.binding.boot; backend.info.begin = {100, 200}; clock.set(500);
    restart(); EXPECT_EQ(owner->resume().reason, Reason::context_mismatch);
    EXPECT_EQ(owner->admit_next_attempt().phase, Phase::waiting_health);
    EXPECT_EQ(journal->current()->trial->binding.attempt, 2U);
    EXPECT_EQ(journal->current()->trial->begin, (ClockPair{100, 200}));
    ++backend.info.binding.boot[0]; backend.info.binding.attempt = 3; backend.info.current_boot = backend.info.binding.boot;
    EXPECT_EQ(owner->admit_next_attempt().reason, Reason::context_mismatch);
    EXPECT_EQ(journal->current()->trial->binding.attempt, 2U);
}
TEST_F(ConfirmationTest, MissingOperationIdOrFallbackPolicyDoesNotInventSuccess) {
    enroll(); ids.value.reset();
    EXPECT_EQ(healthy().reason, Reason::operation_id_unavailable);
    EXPECT_EQ(backend.confirm_calls, 0U); EXPECT_EQ(journal->current()->trial->phase, TrialPhase::trial);
    backend.info.rollback_permitted = false; clock.set(121000);
    EXPECT_EQ(owner->tick().reason, Reason::rollback_unavailable);
    EXPECT_EQ(backend.rollback_calls, 0U);
}
TEST_F(ConfirmationTest, UnchangedOutcomeTerminatesExactIntentWithoutRegrantOrFakeSuccess) {
    enroll(); backend.on_confirm = [&](const auto&, const auto& operation, const auto&) {
        backend.info.phase = BackendPhase::not_applied; backend.info.operation = operation; backend.info.rollback_permitted = false;
        return BackendAction::indeterminate;
    };
    const auto result = healthy(); ASSERT_EQ(result.phase, Phase::not_applied); EXPECT_EQ(result.reason, Reason::not_applied);
    ASSERT_TRUE(result.snapshot->trial); EXPECT_EQ(result.snapshot->trial->phase, TrialPhase::confirm_intent);
    const auto saved = *result.snapshot;
    EXPECT_EQ(sample(6100).phase, Phase::not_applied); EXPECT_EQ(owner->report().reason, Reason::not_applied);
    for (int i = 0; i < 4; ++i) { clock.advance(500); EXPECT_EQ(owner->tick().phase, Phase::not_applied); }
    EXPECT_EQ(owner->request_rollback().phase, Phase::not_applied);
    EXPECT_EQ(healthy(9000).phase, Phase::not_applied);
    EXPECT_EQ(*journal->current(), saved); EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.rollback_calls, 0U); EXPECT_EQ(backend.effects, 0U);
    restart(); const auto resumed = owner->resume(); EXPECT_EQ(resumed.phase, Phase::not_applied); EXPECT_EQ(resumed.confirm_calls, 0U);
    EXPECT_EQ(*journal->current(), saved); EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(ids.calls, 1U);
    backend.info.phase = BackendPhase::trial; backend.info.operation = {}; clock.advance(500);
    EXPECT_EQ(owner->tick().reason, Reason::context_mismatch); EXPECT_EQ(backend.confirm_calls, 1U);
    EXPECT_EQ(owner->resume().reason, Reason::context_mismatch); EXPECT_EQ(backend.confirm_calls, 1U);
    backend.info.phase = BackendPhase::not_applied; backend.info.operation = saved.trial->operation;
    EXPECT_EQ(owner->resume().phase, Phase::not_applied); EXPECT_EQ(backend.confirm_calls, 1U);
}
TEST_F(ConfirmationTest, UnchangedOutcomeRequiresSameOperationBindingAndBoot) {
    enroll(); backend.on_confirm = [&](const auto&, const auto& operation, const auto&) {
        backend.info.phase = BackendPhase::not_applied; backend.info.operation = operation; backend.info.rollback_permitted = false;
        ++backend.info.operation[0]; return BackendAction::rejected;
    };
    EXPECT_EQ(healthy().reason, Reason::context_mismatch); ASSERT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
    backend.info.operation = journal->current()->trial->operation;
    ++backend.info.current_boot[0]; EXPECT_EQ(owner->resume().reason, Reason::context_mismatch);
    backend.info.current_boot = backend.info.binding.boot; ++backend.info.binding.config[0]; EXPECT_EQ(owner->resume().reason, Reason::context_mismatch);
    --backend.info.binding.config[0]; backend.info.rollback_permitted = true; EXPECT_EQ(owner->resume().reason, Reason::context_mismatch);
    EXPECT_EQ(backend.confirm_calls, 1U); EXPECT_EQ(backend.rollback_calls, 0U); EXPECT_EQ(backend.effects, 0U);
}
TEST_F(ConfirmationTest, UnchangedOutcomeCannotReplaceUnissuedTrialOrConfirmedReceipt) {
    enroll(); backend.info.phase = BackendPhase::not_applied; backend.info.operation = {9}; backend.info.rollback_permitted = false;
    EXPECT_EQ(owner->tick().reason, Reason::context_mismatch); EXPECT_EQ(backend.confirm_calls, 0U);
    backend.info.phase = BackendPhase::trial; backend.info.operation = {}; restart(); ASSERT_EQ(owner->resume().phase, Phase::waiting_health);
    ASSERT_EQ(healthy().phase, Phase::confirmed); backend.info.phase = BackendPhase::not_applied;
    EXPECT_EQ(owner->resume().reason, Reason::context_mismatch); EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirmed);
}
}
}
