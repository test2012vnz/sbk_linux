#include <sbk_edge/update/backend.hpp>
#include <sbk_edge/update/trial_journal.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string_view>

namespace sbk::edge::update {
namespace {
using Outcome = TrialJournalOutcome;
using State = TrialJournalState;
using platform::FileError;
constexpr auto current_name = "trial-state.json";
TrialBinding trial_binding() { return {{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}; }
Digest sha(std::string_view bytes) {
    Digest result{}; unsigned count{};
    if (::EVP_Digest(bytes.data(), bytes.size(), result.data(), &count, EVP_sha256(), nullptr) != 1 || count != result.size()) { throw std::runtime_error("inspection_test_sha"); }
    return result;
}
class Clock final : public UpdateClock {
public:
    std::optional<ClockPair> value{ClockPair{1000, 1100}};
    std::stop_source* cancel_on_sample{};
    std::optional<ClockPair> now() const noexcept override {
        if (cancel_on_sample) { cancel_on_sample->request_stop(); }
        return value;
    }
};
class JournalInspection : public ::testing::Test {
protected:
    void SetUp() override { reopen(); }
    void reopen() {
        journal = std::make_unique<TrialJournal>(std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults));
    }
    void start(bool active = true) {
        ASSERT_EQ(journal->open().outcome, Outcome::empty);
        ASSERT_EQ(journal->initialize().outcome, Outcome::saved);
        if (active) { ASSERT_EQ(journal->begin(*journal->current(), trial_binding(), {}, {1000, 1100}).outcome, Outcome::saved); }
    }
    UpdateWindow window() { return {clock, {1000, 1100}, 1500, 5, cancellation.get_token()}; }
    TrialJournalInspection inspect() { return journal->inspect(*journal->current(), window()); }
    file_test::TempRoot root;
    std::shared_ptr<file_test::FaultControl> faults = std::make_shared<file_test::FaultControl>();
    std::unique_ptr<TrialJournal> journal;
    Clock clock;
    std::stop_source cancellation;
};
TEST_F(JournalInspection, ActualRawBytesRevisionAndOriginalDeadlineWithoutStorageMutation) {
    start(); const auto expected = journal->current(); const auto mutations = faults->mutations;
    const auto bytes = file_test::get(root.path / current_name);
    const auto first = inspect(); ASSERT_EQ(first.outcome, Outcome::loaded); ASSERT_TRUE(first.observation);
    EXPECT_EQ(first.observation->format_version, 1U); EXPECT_EQ(first.observation->record_sha256, sha(bytes));
    EXPECT_EQ(first.observation->snapshot, expected); EXPECT_EQ(first.observation->sampled, (ClockPair{1000, 1100}));
    EXPECT_EQ(first.observation->valid_until_ms, 1500);
    clock.value = ClockPair{1100, 1200}; const auto second = inspect(); ASSERT_TRUE(second.observation);
    EXPECT_EQ(second.observation->sampled, *clock.value); EXPECT_EQ(second.observation->valid_until_ms, 1500);
    EXPECT_EQ(second.observation->record_sha256, first.observation->record_sha256);
    EXPECT_EQ(journal->current(), expected); EXPECT_EQ(faults->mutations, mutations);
    EXPECT_EQ(file_test::get(root.path / current_name), bytes);
}
TEST_F(JournalInspection, RawWhitespaceChangesDigestWithoutChangingTheTypedRevision) {
    start(); const auto first = inspect(); ASSERT_TRUE(first.observation);
    const auto raw = file_test::get(root.path / current_name) + "\n"; file_test::put(root.path / current_name, raw);
    const auto second = inspect(); ASSERT_TRUE(second.observation);
    EXPECT_EQ(second.observation->record_sha256, sha(raw)); EXPECT_NE(second.observation->record_sha256, first.observation->record_sha256);
    EXPECT_EQ(*second.observation->snapshot, *first.observation->snapshot);
}
TEST_F(JournalInspection, EmptyAndUnopenedOwnersNeverInitializeOrExportCachedState) {
    EXPECT_EQ(journal->inspect({}, window()).outcome, Outcome::not_open);
    ASSERT_EQ(journal->open().outcome, Outcome::empty);
    const auto result = journal->inspect({}, window()); EXPECT_EQ(result.outcome, Outcome::not_open); EXPECT_FALSE(result.observation);
    EXPECT_FALSE(std::filesystem::exists(root.path / current_name)); EXPECT_EQ(faults->mutations, 0U);
}
TEST_F(JournalInspection, ExplicitIdleAndReopenedTrialAreReadFromTheSameActualFile) {
    start(false); const auto idle = inspect(); ASSERT_TRUE(idle.observation);
    EXPECT_EQ(idle.observation->snapshot->revision, 0U); EXPECT_FALSE(idle.observation->snapshot->trial);
    ASSERT_EQ(journal->begin(*journal->current(), trial_binding(), {}, {1000, 1100}).outcome, Outcome::saved);
    const auto active = inspect(); ASSERT_TRUE(active.observation); EXPECT_NE(active.observation->record_sha256, idle.observation->record_sha256);
    journal.reset(); reopen(); ASSERT_EQ(journal->open().outcome, Outcome::loaded);
    const auto resumed = inspect(); ASSERT_TRUE(resumed.observation); EXPECT_EQ(resumed.observation->record_sha256, active.observation->record_sha256);
    EXPECT_EQ(*resumed.observation->snapshot, *active.observation->snapshot);
}
TEST_F(JournalInspection, FullSnapshotCasCannotBeReducedToRevision) {
    start(); auto wrong = *journal->current(); ++wrong.trial->binding.data[0];
    const auto before = faults->mutations; const auto result = journal->inspect(wrong, window());
    EXPECT_EQ(result.outcome, Outcome::conflict); EXPECT_FALSE(result.observation); EXPECT_EQ(journal->state(), State::ready);
    EXPECT_EQ(faults->mutations, before); EXPECT_TRUE(inspect().observation);
}
TEST_F(JournalInspection, InvalidExpiredOrCancelledWindowNeverReadsDiskOrFencesHealthyOwner) {
    start(); unsigned reads{}; faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { ++reads; } };
    auto request = window(); request.deadline_ms = std::numeric_limits<std::int64_t>::max();
    EXPECT_EQ(journal->inspect(*journal->current(), request).outcome, Outcome::window_closed);
    auto over_budget = window(); over_budget.deadline_ms = 1501;
    EXPECT_EQ(journal->inspect(*journal->current(), over_budget).outcome, Outcome::window_closed);
    auto bad_origin = window(); bad_origin.issued.monotonic_ms = std::numeric_limits<std::int64_t>::min();
    EXPECT_EQ(journal->inspect(*journal->current(), bad_origin).outcome, Outcome::window_closed);
    clock.value = ClockPair{1500, 1600}; EXPECT_EQ(inspect().outcome, Outcome::window_closed);
    clock.value.reset(); EXPECT_EQ(inspect().outcome, Outcome::window_closed);
    clock.value = ClockPair{1000, 1100}; cancellation.request_stop();
    const auto cancelled = inspect(); EXPECT_EQ(cancelled.outcome, Outcome::window_closed); EXPECT_FALSE(cancelled.observation);
    EXPECT_EQ(reads, 0U); EXPECT_EQ(journal->state(), State::ready);
}
TEST_F(JournalInspection, ClockCallbackCancellationIsRecheckedAndSampleUsesLivePolicy) {
    cancellation.request_stop(); EXPECT_FALSE(window().sample());
    Clock local; std::stop_source stop; local.cancel_on_sample = &stop;
    UpdateWindow request{local, {1000, 1100}, 1500, 5, stop.get_token()};
    EXPECT_FALSE(request.sample()); EXPECT_FALSE(request.live());
    cancellation = std::stop_source{};
    start(); clock.value = ClockPair{1001, 1101}; EXPECT_EQ(window().sample(), clock.value);
    clock.value = ClockPair{999, 1099}; EXPECT_FALSE(window().sample());
    clock.value = ClockPair{1001, 1107}; EXPECT_FALSE(window().sample());
}
TEST_F(JournalInspection, ExpiryDuringActualReadDoesNotExtendTheOriginalDeadline) {
    start(); const auto before = journal->current(); const auto mutations = faults->mutations;
    faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { clock.value = ClockPair{1500, 1600}; } };
    const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::window_closed); EXPECT_FALSE(result.observation);
    EXPECT_EQ(journal->current(), before); EXPECT_EQ(faults->mutations, mutations);
}
TEST_F(JournalInspection, CancellationSuspendAndBackwardsClockAfterReadNeverExportAnObservation) {
    start();
    for (const auto pair : {ClockPair{1010, 1116}, ClockPair{999, 1099}}) {
        clock.value = ClockPair{1000, 1100};
        faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { clock.value = pair; } };
        const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::window_closed); EXPECT_FALSE(result.observation);
    }
    clock.value = ClockPair{1000, 1100};
    faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { cancellation.request_stop(); } };
    const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::window_closed); EXPECT_FALSE(result.observation); EXPECT_TRUE(journal->current());
}
TEST_F(JournalInspection, ClockMustRemainContinuousBetweenTheTwoActualReadSamples) {
    start();
    for (const auto pair : {ClockPair{1005, 1105}, ClockPair{1011, 1107}}) {
        clock.value = pair.monotonic_ms == 1005 ? ClockPair{1010, 1110} : ClockPair{1010, 1114};
        faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { clock.value = pair; } };
        const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::window_closed); EXPECT_FALSE(result.observation);
        EXPECT_EQ(journal->state(), State::ready);
    }
}
TEST_F(JournalInspection, ReadIoFailureFencesInsteadOfReturningThePriorSample) {
    start(); const auto held = journal->current();
    faults->fault = [](auto method, auto, bool done) -> std::optional<FileError> { if (method == "read" && !done) { return FileError::io; } return {}; };
    const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::io_failed); EXPECT_FALSE(result.observation);
    EXPECT_EQ(journal->state(), State::reconcile_required); EXPECT_FALSE(journal->current());
    EXPECT_FALSE(journal->inspect(*held, window()).observation);
}
TEST_F(JournalInspection, CorruptionCannotReturnAnOldObservationOrRecreateTheMissingFile) {
    start(); const auto expected = journal->current(); file_test::put(root.path / current_name, "{}");
    const auto corrupt = inspect(); EXPECT_EQ(corrupt.outcome, Outcome::recovery_required); EXPECT_FALSE(corrupt.observation); EXPECT_FALSE(journal->current());
    std::filesystem::remove(root.path / current_name);
    const auto missing = journal->inspect(*expected, window()); EXPECT_FALSE(missing.observation); EXPECT_FALSE(std::filesystem::exists(root.path / current_name));
}
TEST_F(JournalInspection, ActualCurrentLostFromReadyOwnerIsRecoveryRequiredRatherThanEmpty) {
    start(); std::filesystem::remove(root.path / current_name);
    const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::recovery_required); EXPECT_FALSE(result.observation);
    EXPECT_FALSE(journal->current()); EXPECT_FALSE(std::filesystem::exists(root.path / current_name));
}
TEST_F(JournalInspection, FutureEnvelopeFormatCannotBeReportedAsVersionOne) {
    start(); auto value = nlohmann::json::parse(file_test::get(root.path / current_name)); value["format_version"] = 2;
    file_test::put(root.path / current_name, value.dump()); const auto result = inspect();
    EXPECT_EQ(result.outcome, Outcome::recovery_required); EXPECT_FALSE(result.observation); EXPECT_FALSE(journal->current());
}
TEST_F(JournalInspection, UnexpectedRootEntryIsNotSilentlyOmittedFromTheInspectedInventory) {
    start(); file_test::put(root.path / "other.json", "{}"); const auto result = inspect();
    EXPECT_EQ(result.outcome, Outcome::recovery_required); EXPECT_FALSE(result.observation);
    EXPECT_EQ(file_test::get(root.path / "other.json"), "{}");
}
TEST_F(JournalInspection, ValidOlderDiskValueCannotSatisfyCurrentOwnerCas) {
    start(); const auto old = file_test::get(root.path / current_name);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {9}).outcome, Outcome::saved);
    file_test::put(root.path / current_name, old);
    const auto result = inspect(); EXPECT_EQ(result.outcome, Outcome::recovery_required); EXPECT_FALSE(result.observation); EXPECT_FALSE(journal->current());
}
TEST_F(JournalInspection, PendingTemporaryRecordIsNotReconciledOrRemovedByInspection) {
    start(); file_test::put(root.path / "trial-state.next", file_test::get(root.path / current_name));
    const auto mutations = faults->mutations; const auto result = inspect();
    EXPECT_EQ(result.outcome, Outcome::io_failed); EXPECT_FALSE(result.observation); EXPECT_EQ(journal->state(), State::reconcile_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / "trial-state.next")); EXPECT_EQ(faults->mutations, mutations);
}
TEST(JournalInspectionRoot, ReplacedActualRootCannotReturnCachedObservationOrTouchNewRoot) {
    file_test::TempRoot parent; const auto root = parent.path / "journal";
    std::filesystem::create_directory(root); ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
    TrialJournal journal(file_test::files(root)); ASSERT_EQ(journal.open().outcome, Outcome::empty);
    ASSERT_EQ(journal.initialize().outcome, Outcome::saved); const auto expected = journal.current();
    std::filesystem::rename(root, parent.path / "old"); std::filesystem::create_directory(root); ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
    Clock clock; UpdateWindow request{clock, {1000, 1100}, 1500, 5, {}};
    const auto result = journal.inspect(*expected, request); EXPECT_FALSE(result.observation); EXPECT_FALSE(journal.current());
    EXPECT_TRUE(std::filesystem::is_empty(root));
}
}
}
