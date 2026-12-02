#include <sbk_edge/update/trial_journal.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>

namespace sbk::edge::update {
namespace {
using Outcome = TrialJournalOutcome;
using State = TrialJournalState;
using platform::FileError;
using Json = nlohmann::json;
constexpr auto active = "trial-state.json", temporary = "trial-state.next";
TrialBinding binding() { return {{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}; }
void put_json(const std::filesystem::path& path, Json value) {
    const auto bytes = value.at("payload").dump();
    std::array<unsigned char, 32> hash{}; unsigned count{};
    ASSERT_EQ(::EVP_Digest(bytes.data(), bytes.size(), hash.data(), &count, EVP_sha256(), nullptr), 1);
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (auto byte : hash) { text += digits[byte >> 4U]; text += digits[byte & 15U]; }
    value["sha256"] = text;
    file_test::put(path, value.dump());
}
class TrialJournalTest : public ::testing::Test {
protected:
    void SetUp() override { journal = make(); }
    std::unique_ptr<TrialJournal> make(TrialJournalLimits limits = {}) {
        return std::make_unique<TrialJournal>(std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults), limits);
    }
    void start() {
        ASSERT_EQ(journal->open().outcome, Outcome::empty);
        ASSERT_EQ(journal->initialize().outcome, Outcome::saved);
        const auto idle = journal->current(); ASSERT_TRUE(idle);
        ASSERT_EQ(journal->begin(*idle, binding(), {}, {1000, 1100}).outcome, Outcome::saved);
    }
    file_test::TempRoot root;
    std::shared_ptr<file_test::FaultControl> faults = std::make_shared<file_test::FaultControl>();
    std::unique_ptr<TrialJournal> journal;
};
TEST_F(TrialJournalTest, BootstrapCasRetryAndReopenPreserveOriginAndHaveNoProof) {
    EXPECT_EQ(journal->initialize().outcome, Outcome::not_open);
    ASSERT_EQ(journal->open().outcome, Outcome::empty);
    ASSERT_EQ(journal->initialize().outcome, Outcome::saved);
    const auto idle = *journal->current();
    const auto mutations = faults->mutations;
    EXPECT_EQ(journal->initialize().outcome, Outcome::no_change);
    EXPECT_EQ(faults->mutations, mutations);
    ASSERT_EQ(journal->begin(idle, binding(), {}, {1000, 1100}).outcome, Outcome::saved);
    EXPECT_EQ(journal->begin(idle, binding(), {}, {1000, 1100}).outcome, Outcome::no_change);
    const auto trial = *journal->current();
    EXPECT_EQ(trial.revision, 1U);
    ASSERT_EQ(journal->transition(trial, TrialPhase::confirm_intent, {9}).outcome, Outcome::saved);
    EXPECT_EQ(journal->transition(trial, TrialPhase::confirm_intent, {9}).outcome, Outcome::no_change);
    EXPECT_EQ(journal->current()->revision, 2U);
    journal.reset(); journal = make();
    ASSERT_EQ(journal->open().outcome, Outcome::loaded);
    const auto loaded = *journal->current();
    ASSERT_TRUE(loaded.trial);
    EXPECT_EQ(loaded.trial->begin, (ClockPair{1000, 1100}));
    TrialHealthGate gate(loaded.trial->binding, loaded.trial->policy, loaded.trial->begin);
    EXPECT_EQ(gate.evaluate({2000, 2100}).reason, TrialReason::no_proof);
    EXPECT_EQ(gate.evaluate({121000, 121100}).reason, TrialReason::deadline);
    ASSERT_EQ(journal->transition(loaded, TrialPhase::confirmed, {9}).outcome, Outcome::saved);
    EXPECT_EQ(journal->transition(trial, TrialPhase::confirm_intent, {9}).outcome, Outcome::conflict);
}
TEST_F(TrialJournalTest, ActiveTrialCannotBeOverwrittenOrExtendDeadline) {
    start(); const auto expected = *journal->current();
    auto other_boot = binding(); ++other_boot.boot[0];
    EXPECT_EQ(journal->begin(expected, other_boot, {}, {1000, 1100}).outcome, Outcome::busy);
    EXPECT_EQ(journal->begin(expected, binding(), {}, {2000, 2100}).outcome, Outcome::busy);
    auto wrong = expected; ++wrong.trial->binding.boot[0];
    EXPECT_EQ(journal->transition(wrong, TrialPhase::confirm_intent, {9}).outcome, Outcome::conflict);
    EXPECT_EQ(*journal->current(), expected);
    EXPECT_EQ(journal->transition(expected, TrialPhase::confirmed, {9}).outcome, Outcome::invalid_input);
    EXPECT_EQ(journal->transition(expected, TrialPhase::confirm_intent, {}).outcome, Outcome::invalid_input);
}
TEST_F(TrialJournalTest, NextBootAttemptRequiresNewBootExactIncrementAndSameImageData) {
    start();
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {9}).outcome, Outcome::saved);
    const auto previous = *journal->current();
    auto next = binding(); ++next.boot[0]; ++next.attempt;
    for (int fault = 0; fault < 4; ++fault) {
        auto wrong = next;
        if (fault == 0) { wrong.boot = binding().boot; }
        if (fault == 1) { ++wrong.attempt; }
        if (fault == 2) { ++wrong.data[0]; }
        if (fault == 3) { ++wrong.release[0]; }
        EXPECT_EQ(journal->next_attempt(previous, wrong, {100, 200}).outcome, Outcome::invalid_input);
    }
    ASSERT_EQ(journal->next_attempt(previous, next, {100, 200}).outcome, Outcome::saved);
    EXPECT_EQ(journal->next_attempt(previous, next, {100, 200}).outcome, Outcome::no_change);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::trial);
    EXPECT_EQ(journal->current()->trial->operation, Identity{});
    EXPECT_EQ(journal->current()->trial->begin, (ClockPair{100, 200}));
}
TEST_F(TrialJournalTest, RollbackHasDistinctOperationAndTerminalReceiptBeforeNextJob) {
    start();
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {9}).outcome, Outcome::saved);
    EXPECT_EQ(journal->transition(*journal->current(), TrialPhase::confirmed, {10}).outcome, Outcome::invalid_input);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::confirmed, {9}).outcome, Outcome::saved);
    EXPECT_EQ(journal->transition(*journal->current(), TrialPhase::rollback_intent, {9}).outcome, Outcome::invalid_input);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::rollback_intent, {10}).outcome, Outcome::saved);
    EXPECT_EQ(journal->transition(*journal->current(), TrialPhase::rolled_back, {9}).outcome, Outcome::invalid_input);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::rolled_back, {10}).outcome, Outcome::saved);
    EXPECT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {11}).outcome, Outcome::invalid_input);
    EXPECT_EQ(journal->begin(*journal->current(), binding(), {}, {2000, 2100}).outcome, Outcome::conflict);
    auto next_binding = binding(); ++next_binding.job[0]; ++next_binding.boot[0];
    const auto previous = *journal->current();
    ASSERT_EQ(journal->begin(previous, next_binding, {}, {2000, 2100}).outcome, Outcome::saved);
    EXPECT_EQ(journal->begin(previous, next_binding, {}, {2000, 2100}).outcome, Outcome::no_change);
    EXPECT_EQ(journal->current()->revision, previous.revision + 1);
}
TEST_F(TrialJournalTest, RollbackCanStartBeforeConfirmOrAfterUncertainConfirmIntent) {
    start();
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::rollback_intent, {10}).outcome, Outcome::saved);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::rolled_back, {10}).outcome, Outcome::saved);
    auto next = binding(); ++next.job[0];
    ASSERT_EQ(journal->begin(*journal->current(), next, {}, {2000, 2100}).outcome, Outcome::saved);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {11}).outcome, Outcome::saved);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::rollback_intent, {12}).outcome, Outcome::saved);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::rolled_back, {12}).outcome, Outcome::saved);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::rolled_back);
}
TEST_F(TrialJournalTest, EveryWriteBoundaryFailureFencesAndReconcilesAuthoritativeCurrent) {
    for (auto method : {"write", "replace", "sync"}) {
        for (bool after : {false, true}) {
            journal.reset();
            file_test::TempRoot directory;
            auto control = std::make_shared<file_test::FaultControl>();
            TrialJournal owner(std::make_unique<file_test::FaultFiles>(file_test::files(directory.path), control));
            ASSERT_EQ(owner.open().outcome, Outcome::empty); ASSERT_EQ(owner.initialize().outcome, Outcome::saved);
            ASSERT_EQ(owner.begin(*owner.current(), binding(), {}, {1000, 1100}).outcome, Outcome::saved);
            const auto before = *owner.current();
            control->fault = [=](auto step, auto, bool done) -> std::optional<FileError> {
                return step == method && done == after ? std::optional{FileError::io} : std::nullopt;
            };
            const auto failed = owner.transition(before, TrialPhase::confirm_intent, {9});
            EXPECT_EQ(failed.outcome, std::string_view(method) == "write" ? Outcome::io_failed : Outcome::commit_indeterminate);
            EXPECT_FALSE(owner.current()); EXPECT_FALSE(failed.snapshot);
            EXPECT_EQ(owner.transition(before, TrialPhase::confirm_intent, {9}).outcome, Outcome::not_open);
            control->fault = {};
            ASSERT_EQ(owner.reconcile().outcome, Outcome::loaded);
            const auto phase = owner.current()->trial->phase;
            EXPECT_EQ(phase, (std::string_view(method) == "write" || (std::string_view(method) == "replace" && !after))
                ? TrialPhase::trial : TrialPhase::confirm_intent);
            EXPECT_FALSE(std::filesystem::exists(directory.path / temporary));
        }
    }
}
TEST_F(TrialJournalTest, ExceptionAfterRenameCannotBeReportedAsNotCommitted) {
    start(); const auto before = *journal->current();
    faults->observe = [](auto method, auto, bool done) { if (method == "replace" && done) { throw std::runtime_error("after_rename"); } };
    EXPECT_EQ(journal->transition(before, TrialPhase::confirm_intent, {9}).outcome, Outcome::commit_indeterminate);
    EXPECT_FALSE(journal->current());
    faults->observe = {};
    ASSERT_EQ(journal->reconcile().outcome, Outcome::loaded);
    EXPECT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
}
TEST_F(TrialJournalTest, MissingCommittedStateNeverBecomesEmptyOrDefaultInWriter) {
    start(); const auto expected = *journal->current();
    std::filesystem::remove(root.path / active);
    EXPECT_EQ(journal->transition(expected, TrialPhase::confirm_intent, {9}).outcome, Outcome::recovery_required);
    EXPECT_FALSE(journal->current());
    EXPECT_EQ(journal->initialize().outcome, Outcome::not_open);
    EXPECT_EQ(journal->reconcile().outcome, Outcome::recovery_required);
    EXPECT_EQ(journal->begin(expected, binding(), {}, {2000, 2100}).outcome, Outcome::not_open);
}
TEST_F(TrialJournalTest, CachedOwnerRejectsValidReplayConflictingRevisionAndForeignPublication) {
    start(); const auto old = file_test::get(root.path / active);
    ASSERT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {9}).outcome, Outcome::saved);
    const auto known = Json::parse(file_test::get(root.path / active));
    for (int fault = 0; fault < 3; ++fault) {
        if (fault == 0) { file_test::put(root.path / active, old); }
        else {
            auto changed = known;
            if (fault == 1) { changed["payload"]["trial"]["binding"]["slot"] = "rootfs.0"; }
            if (fault == 2) { changed["payload"]["revision"] = "3"; }
            put_json(root.path / active, changed);
        }
        EXPECT_EQ(journal->reconcile().outcome, Outcome::recovery_required) << fault;
        EXPECT_FALSE(journal->current());
        put_json(root.path / active, known);
        ASSERT_EQ(journal->reconcile().outcome, Outcome::loaded);
    }
}
TEST_F(TrialJournalTest, OnlyIdleBootstrapOrphanMayBeDiscardedWithoutPromotion) {
    ASSERT_EQ(journal->open().outcome, Outcome::empty); ASSERT_EQ(journal->initialize().outcome, Outcome::saved);
    journal.reset(); std::filesystem::rename(root.path / active, root.path / temporary);
    journal = make(); EXPECT_EQ(journal->open().outcome, Outcome::empty);
    EXPECT_FALSE(std::filesystem::exists(root.path / active));
    EXPECT_FALSE(std::filesystem::exists(root.path / temporary));
    ASSERT_EQ(journal->initialize().outcome, Outcome::saved);
    ASSERT_EQ(journal->begin(*journal->current(), binding(), {}, {1000, 1100}).outcome, Outcome::saved);
    journal.reset(); std::filesystem::rename(root.path / active, root.path / temporary);
    journal = make(); EXPECT_EQ(journal->open().outcome, Outcome::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / temporary));
    EXPECT_FALSE(std::filesystem::exists(root.path / active));
}
TEST_F(TrialJournalTest, ValidCurrentWinsOverPartialTemporaryWithoutWritingHealth) {
    start(); const auto expected = *journal->current();
    file_test::put(root.path / temporary, "{partial");
    ASSERT_EQ(journal->open().outcome, Outcome::loaded);
    EXPECT_EQ(*journal->current(), expected);
    const auto mutations = faults->mutations;
    EXPECT_EQ(journal->begin(expected, binding(), {}, expected.trial->begin).outcome, Outcome::no_change);
    EXPECT_EQ(faults->mutations, mutations);
}
TEST_F(TrialJournalTest, CorruptTruncatedOversizeDuplicateAndFutureFormatsFailClosed) {
    start(); const auto original = file_test::get(root.path / active);
    for (int fault = 0; fault < 8; ++fault) {
        auto bytes = original;
        if (fault == 0) { bytes.resize(bytes.size() / 2); }
        if (fault == 1) { bytes = std::string(trial_journal_record_max_bytes + 1, 'x'); }
        if (fault == 2) { bytes.insert(1, "\"format_version\":1,"); }
        if (fault == 3) { auto j = Json::parse(bytes); j["format_version"] = 2; bytes = j.dump(); }
        if (fault == 4) { auto j = Json::parse(bytes); j["sha256"] = std::string(64, '0'); bytes = j.dump(); }
        if (fault == 5) { auto j = Json::parse(bytes); j["format_version"] = true; bytes = j.dump(); }
        if (fault == 6) { bytes = std::string(100, '[') + std::string(100, ']'); }
        if (fault == 7) { auto j = Json::parse(bytes); j["payload"]["trial"]["binding"]["boot"] = std::string(32, '0'); put_json(root.path / active, j); bytes = file_test::get(root.path / active); }
        file_test::put(root.path / active, bytes);
        EXPECT_EQ(journal->open().outcome, Outcome::recovery_required) << fault;
        EXPECT_FALSE(journal->current());
        EXPECT_EQ(file_test::get(root.path / active), bytes);
    }
}
TEST_F(TrialJournalTest, ExactTypesClosedFieldsAndUint64RevisionAreValidated) {
    start(); const auto original = Json::parse(file_test::get(root.path / active));
    for (int fault = 0; fault < 5; ++fault) {
        auto j = original;
        if (fault == 0) { j["payload"]["revision"] = "01"; }
        if (fault == 1) { j["payload"]["revision"] = 1; }
        if (fault == 2) { j["payload"]["trial"]["policy"]["deadline_ms"] = 120000.5; }
        if (fault == 3) { j["payload"]["trial"]["policy"]["extra"] = true; }
        if (fault == 4) { j["payload"]["trial"]["begin"]["monotonic_ms"] = UINT64_MAX; }
        put_json(root.path / active, j);
        EXPECT_EQ(journal->open().outcome, Outcome::recovery_required) << fault;
    }
    auto maximum = original; maximum["payload"]["revision"] = std::to_string(UINT64_MAX);
    put_json(root.path / active, maximum);
    journal.reset(); journal = make(); // A persisted fixture loaded by a new owner.
    ASSERT_EQ(journal->open().outcome, Outcome::loaded);
    EXPECT_EQ(journal->transition(*journal->current(), TrialPhase::confirm_intent, {9}).outcome, Outcome::revision_exhausted);
    EXPECT_EQ(journal->current()->revision, UINT64_MAX);
}
TEST_F(TrialJournalTest, SymlinkHardlinkAndUnknownFilesCannotBeCleanedSilently) {
    start(); const auto original = file_test::get(root.path / active);
    file_test::TempRoot outside; file_test::put(outside.path / "external", "keep");
    ASSERT_EQ(::symlink((outside.path / "external").c_str(), (root.path / temporary).c_str()), 0);
    EXPECT_EQ(journal->open().outcome, Outcome::recovery_required);
    EXPECT_TRUE(std::filesystem::is_symlink(root.path / temporary));
    EXPECT_EQ(file_test::get(outside.path / "external"), "keep");
    std::filesystem::remove(root.path / temporary);
    ASSERT_EQ(::link((root.path / active).c_str(), (root.path / "alias").c_str()), 0);
    EXPECT_EQ(journal->open().outcome, Outcome::recovery_required);
    std::filesystem::remove(root.path / "alias");
    file_test::put(root.path / "unknown", "keep");
    EXPECT_EQ(journal->open().outcome, Outcome::recovery_required);
    EXPECT_EQ(file_test::get(root.path / "unknown"), "keep");
    EXPECT_EQ(file_test::get(root.path / active), original);
}
TEST_F(TrialJournalTest, ReserveCapacityAndNoSpaceDoNotPublishIntent) {
    start(); const auto before = *journal->current();
    faults->fault = [](auto method, auto, bool done) -> std::optional<FileError> {
        return method == "write" && !done ? std::optional{FileError::no_space} : std::nullopt;
    };
    EXPECT_EQ(journal->transition(before, TrialPhase::confirm_intent, {9}).outcome, Outcome::capacity);
    EXPECT_FALSE(journal->current());
    faults->fault = {}; ASSERT_EQ(journal->reconcile().outcome, Outcome::loaded);
    EXPECT_EQ(*journal->current(), before);
    journal.reset(); journal = make({UINT64_MAX - trial_journal_record_max_bytes});
    ASSERT_EQ(journal->open().outcome, Outcome::loaded);
    const auto mutations = faults->mutations;
    EXPECT_EQ(journal->transition(before, TrialPhase::confirm_intent, {9}).outcome, Outcome::capacity);
    EXPECT_EQ(faults->mutations, mutations); EXPECT_EQ(*journal->current(), before);
}
TEST_F(TrialJournalTest, RootReplacementAndSecondProcessOwnerAreRejected) {
    start();
    const auto pid = ::fork(); ASSERT_GE(pid, 0);
    if (!pid) {
        const auto opened = platform::linux::open_durable_files(root.path);
        ::_exit(opened.error == FileError::locked ? 0 : 1);
    }
    int status{}; while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    ASSERT_TRUE(WIFEXITED(status)); EXPECT_EQ(WEXITSTATUS(status), 0);
    file_test::TempRoot parent;
    const auto path = parent.path / "journal"; std::filesystem::create_directory(path); ASSERT_EQ(::chmod(path.c_str(), 0700), 0);
    TrialJournal owner(file_test::files(path));
    ASSERT_EQ(owner.open().outcome, Outcome::empty); ASSERT_EQ(owner.initialize().outcome, Outcome::saved);
    const auto idle = *owner.current();
    std::filesystem::rename(path, parent.path / "old"); std::filesystem::create_directory(path); ASSERT_EQ(::chmod(path.c_str(), 0700), 0);
    EXPECT_EQ(owner.begin(idle, binding(), {}, {1000, 1100}).outcome, Outcome::io_failed);
    EXPECT_FALSE(owner.current());
    EXPECT_FALSE(std::filesystem::exists(path / active));
}
TEST(TrialJournalCrash, SigkillBeforeAndAfterRenameRecoversOnlyAuthoritativeState) {
  for (bool bootstrap : {false, true}) {
    for (auto stop_at : {"write", "replace"}) {
        file_test::TempRoot root;
        if (!bootstrap) {
            TrialJournal owner(file_test::files(root.path));
            ASSERT_EQ(owner.open().outcome, Outcome::empty); ASSERT_EQ(owner.initialize().outcome, Outcome::saved);
            ASSERT_EQ(owner.begin(*owner.current(), binding(), {}, {1000, 1100}).outcome, Outcome::saved);
        }
        const auto pid = ::fork(); ASSERT_GE(pid, 0);
        if (!pid) {
            try {
                auto control = std::make_shared<file_test::FaultControl>();
                control->observe = [=](auto method, auto, bool done) { if (method == stop_at && done) { (void)::kill(::getpid(), SIGKILL); ::_exit(71); } };
                TrialJournal owner(std::make_unique<file_test::FaultFiles>(file_test::files(root.path), control));
                if (owner.open().outcome != (bootstrap ? Outcome::empty : Outcome::loaded)) { ::_exit(72); }
                if (bootstrap) { (void)owner.initialize(); }
                else { (void)owner.transition(*owner.current(), TrialPhase::confirm_intent, {9}); }
            } catch (...) { ::_exit(73); }
            ::_exit(74);
        }
        int status{}; while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        ASSERT_TRUE(WIFSIGNALED(status)); EXPECT_EQ(WTERMSIG(status), SIGKILL);
        TrialJournal reopened(file_test::files(root.path));
        ASSERT_EQ(reopened.open().outcome, bootstrap && std::string_view(stop_at) == "write" ? Outcome::empty : Outcome::loaded);
        if (!bootstrap) {
            EXPECT_EQ(reopened.current()->trial->phase, std::string_view(stop_at) == "write" ? TrialPhase::trial : TrialPhase::confirm_intent);
            EXPECT_EQ(reopened.current()->trial->begin, (ClockPair{1000, 1100}));
        } else if (reopened.current()) { EXPECT_FALSE(reopened.current()->trial); EXPECT_EQ(reopened.current()->revision, 0U); }
        EXPECT_FALSE(std::filesystem::exists(root.path / temporary));
    }
  }
}
}
}
