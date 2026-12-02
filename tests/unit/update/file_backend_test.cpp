#include <sbk_edge/update/development/file_backend.hpp>
#include <sbk_edge/update/confirmation_owner.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace sbk::edge::update::development {
namespace {
using platform::FileError;
class Clock final : public UpdateClock {
public:
    ClockPair value{1000, 1100};
    std::optional<ClockPair> now() const noexcept override { return value; }
    void advance(std::int64_t n) { value.monotonic_ms += n; value.boottime_ms += n; }
};
LabAdmission admission() { return {{{1}, {2}, {3}, {4}, {5}, {6}, 1, "rootfs.1"}, {}, {1000, 1100}, ServiceContext{{7}, {8}, {9}}}; }
Digest storage_sha(std::string_view bytes) {
    Digest out{}; unsigned count{};
    if (::EVP_Digest(bytes.data(), bytes.size(), out.data(), &count, EVP_sha256(), nullptr) != 1 || count != out.size()) { throw std::runtime_error("backend_test_hash"); } return out;
}
class FileBackendTest : public ::testing::Test {
protected:
    void SetUp() override { restart(); }
    void restart() {
        backend.reset(); backend = std::make_unique<FileTrialBackend>(
            std::make_unique<file_test::FaultFiles>(file_test::files(root.path), faults), a, [&] { return current; });
    }
    UpdateWindow window() { return {clock, clock.value, clock.value.monotonic_ms + 500, 5, {}}; }
    void start() { ASSERT_TRUE(backend->open(window(), true)); }
    auto record() { return nlohmann::json::parse(file_test::get(root.path / "backend.json")).at("payload"); }
    file_test::TempRoot root;
    Clock clock;
    LabAdmission a = admission();
    std::optional<LabPlatformContext> current = LabPlatformContext{a.binding.boot, {a.binding.hardware, a.binding.config, a.binding.data}};
    std::shared_ptr<file_test::FaultControl> faults = std::make_shared<file_test::FaultControl>();
    std::unique_ptr<FileTrialBackend> backend;
};
TEST_F(FileBackendTest, AdmissionCodecIsClosedBoundedAndPreservesContext) {
    const auto bytes = encode_lab_admission(a); EXPECT_EQ(decode_lab_admission(bytes), a);
    EXPECT_THROW((void)decode_lab_admission("{\"version\":1,\"version\":1}"), std::invalid_argument);
    EXPECT_THROW((void)decode_lab_admission(std::string(4097, ' ')), std::invalid_argument);
    auto wrong = nlohmann::json::parse(bytes); wrong["policy"]["require_time"] = 1;
    EXPECT_THROW((void)decode_lab_admission(wrong.dump()), std::invalid_argument);
    wrong = nlohmann::json::parse(bytes); wrong["binding"]["attempt"] = 0;
    EXPECT_THROW((void)decode_lab_admission(wrong.dump()), std::invalid_argument);
}
TEST_F(FileBackendTest, EmptyRootCannotResumeOrBootstrapWithoutAdmittedCurrentContext) {
    EXPECT_FALSE(backend->open(window())); EXPECT_FALSE(backend->inspect(window()).admitted);
    ++current->active.data[0]; EXPECT_FALSE(backend->open(window(), true));
    --current->active.data[0]; ++current->boot[0]; EXPECT_FALSE(backend->open(window(), true));
    --current->boot[0]; start(); EXPECT_TRUE(backend->inspect(window()).admitted);
    EXPECT_EQ(record()["revision"], 1);
}
TEST_F(FileBackendTest, StorageInspectionReadsRawLedgerAndCanonicalAdmissionWithoutMutation) {
    EXPECT_FALSE(backend->inspect_storage(window())); EXPECT_FALSE(std::filesystem::exists(root.path / "backend.json"));
    start(); const auto raw = file_test::get(root.path / "backend.json"); const auto mutations = faults->mutations;
    unsigned syncs{}; faults->observe = [&](auto method, auto, bool done) { if (method == "sync" && done) { ++syncs; } };
    const auto value = backend->inspect_storage(window()); ASSERT_TRUE(value);
    EXPECT_EQ(value->record_sha256, storage_sha(raw)); EXPECT_EQ(value->admission_sha256, storage_sha(encode_lab_admission(a)));
    EXPECT_EQ(value->format_version, 1U); EXPECT_EQ(value->revision, 1U); EXPECT_EQ(value->phase, BackendPhase::trial);
    EXPECT_EQ(value->sampled, clock.value); EXPECT_EQ(value->valid_until_ms, 1500);
    file_test::put(root.path / "backend.json", raw + "\n"); const auto spaced = backend->inspect_storage(window()); ASSERT_TRUE(spaced);
    EXPECT_NE(spaced->record_sha256, value->record_sha256); EXPECT_EQ(spaced->record_sha256, storage_sha(raw + "\n"));
    EXPECT_EQ(faults->mutations, mutations); EXPECT_EQ(syncs, 0U);
}
TEST_F(FileBackendTest, StorageInspectionDoesNotCleanupPendingTemporaryRecord) {
    start(); file_test::put(root.path / "backend.next", file_test::get(root.path / "backend.json")); const auto mutations = faults->mutations;
    EXPECT_FALSE(backend->inspect_storage(window())); EXPECT_TRUE(std::filesystem::exists(root.path / "backend.next")); EXPECT_EQ(faults->mutations, mutations);
}
TEST_F(FileBackendTest, StorageInspectionCannotReadAValidOlderLedgerAfterAReceipt) {
    start(); const auto old = file_test::get(root.path / "backend.json");
    ASSERT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::accepted);
    file_test::put(root.path / "backend.json", old); EXPECT_FALSE(backend->inspect_storage(window())); EXPECT_FALSE(backend->inspect_storage(window()));
}
TEST_F(FileBackendTest, StorageInspectionExpiresDuringReadAndDoesNotRenewItsWindow) {
    start(); const auto lease = window();
    faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { clock.advance(500); } };
    EXPECT_FALSE(backend->inspect_storage(lease)); faults->observe = {};
    EXPECT_TRUE(backend->inspect_storage(window()));
}
TEST_F(FileBackendTest, StorageInspectionRejectsContextAndClockChangesAfterRead) {
    start(); const auto lease = window();
    faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { ++current->active.data[0]; } };
    EXPECT_FALSE(backend->inspect_storage(lease)); --current->active.data[0];
    faults->observe = [&](auto method, auto, bool done) { if (method == "read" && done) { clock.value.boottime_ms += 6; } };
    EXPECT_FALSE(backend->inspect_storage(lease)); faults->observe = {};
    EXPECT_TRUE(backend->inspect_storage(window()));
}
TEST_F(FileBackendTest, StorageInspectionMissingCorruptAndUnknownFilesNeverRecreatesThem) {
    for (int fault = 0; fault < 3; ++fault) {
        file_test::TempRoot directory; FileTrialBackend model(file_test::files(directory.path), a, [&] { return current; }); ASSERT_TRUE(model.open(window(), true));
        if (fault == 0) { std::filesystem::remove(directory.path / "backend.json"); }
        if (fault == 1) { file_test::put(directory.path / "backend.json", "{}"); }
        if (fault == 2) { file_test::put(directory.path / "extra.json", "{}"); }
        EXPECT_FALSE(model.inspect_storage(window()));
        if (fault == 0) { EXPECT_FALSE(std::filesystem::exists(directory.path / "backend.json")); }
        if (fault == 1) { EXPECT_EQ(file_test::get(directory.path / "backend.json"), "{}"); }
        if (fault == 2) { EXPECT_TRUE(std::filesystem::exists(directory.path / "extra.json")); }
    }
}
TEST_F(FileBackendTest, ConfirmReceiptIsDurableIndependentAndIdempotent) {
    start(); EXPECT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::accepted);
    EXPECT_EQ(record()["phase"], static_cast<int>(BackendPhase::confirmed)); EXPECT_EQ(record()["revision"], 2);
    const auto mutations = faults->mutations;
    EXPECT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::accepted);
    EXPECT_EQ(backend->confirm(a.binding, {11}, window()), BackendAction::rejected);
    EXPECT_EQ(faults->mutations, mutations);
    restart(); const auto observed = backend->inspect(window());
    EXPECT_TRUE(observed.admitted); EXPECT_EQ(observed.operation, (Identity{10})); EXPECT_EQ(observed.phase, BackendPhase::confirmed);
}
TEST_F(FileBackendTest, LeaseExpiryDuringFileSyncPreventsMarkerEffect) {
    start(); const auto lease = window();
    faults->observe = [&](auto method, auto, bool done) { if (method == "write" && done) { clock.advance(500); } };
    EXPECT_EQ(backend->confirm(a.binding, {10}, lease), BackendAction::indeterminate);
    EXPECT_EQ(record()["phase"], static_cast<int>(BackendPhase::trial));
    faults->observe = {}; EXPECT_TRUE(backend->open(window()));
    EXPECT_EQ(backend->inspect(window()).phase, BackendPhase::trial);
    EXPECT_FALSE(std::filesystem::exists(root.path / "backend.next"));
}
TEST_F(FileBackendTest, ChangedContextAfterWritePreventsMarkerEffect) {
    start();
    faults->observe = [&](auto method, auto, bool done) { if (method == "write" && done) { ++current->active.config[0]; } };
    EXPECT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::indeterminate);
    EXPECT_EQ(record()["phase"], static_cast<int>(BackendPhase::trial));
}
TEST_F(FileBackendTest, LostAckAfterRenameReconcilesExactReceipt) {
    start();
    faults->observe = [](auto method, auto, bool done) { if (method == "replace" && done) { throw std::runtime_error("lost_ack"); } };
    EXPECT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::indeterminate);
    faults->observe = {}; EXPECT_TRUE(backend->open(window()));
    const auto receipt = backend->inspect(window()); EXPECT_EQ(receipt.phase, BackendPhase::confirmed); EXPECT_EQ(receipt.operation, (Identity{10}));
    EXPECT_EQ(record()["revision"], 2);
}
TEST_F(FileBackendTest, FileAndDirectoryFaultsDoNotFabricateReceipt) {
    for (const auto method : {"write", "replace", "sync"}) {
        for (bool done : {false, true}) {
            file_test::TempRoot directory;
            auto control = std::make_shared<file_test::FaultControl>();
            FileTrialBackend model(std::make_unique<file_test::FaultFiles>(file_test::files(directory.path), control), a, [&] { return current; });
            ASSERT_TRUE(model.open(window(), true));
            bool armed = false;
            control->observe = [&](auto step, auto, bool after) { if (step == "write" && !after) { armed = true; } };
            control->fault = [&](auto step, auto, bool after) -> std::optional<FileError> {
                return armed && step == method && after == done ? std::optional{FileError::io} : std::nullopt;
            };
            EXPECT_EQ(model.confirm(a.binding, {10}, window()), BackendAction::indeterminate) << method << done;
            control->fault = {}; control->observe = {};
            const auto receipt = model.inspect(window()); ASSERT_TRUE(receipt.admitted);
            EXPECT_EQ(receipt.phase, (std::string_view(method) == "write" || (std::string_view(method) == "replace" && !done))
                ? BackendPhase::trial : BackendPhase::confirmed);
        }
    }
}
TEST_F(FileBackendTest, NoSpaceNeverChangesTheMarker) {
    start(); const auto before = file_test::get(root.path / "backend.json");
    faults->fault = [](auto method, auto, bool done) -> std::optional<FileError> { return method == "space" && !done ? std::optional{FileError::no_space} : std::nullopt; };
    EXPECT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::indeterminate);
    EXPECT_EQ(file_test::get(root.path / "backend.json"), before);
}
TEST_F(FileBackendTest, CachedOwnerRejectsValidOldReceiptAndForeignAdmission) {
    start(); const auto old = file_test::get(root.path / "backend.json");
    ASSERT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::accepted);
    const auto latest = file_test::get(root.path / "backend.json");
    file_test::put(root.path / "backend.json", old); EXPECT_FALSE(backend->open(window()));
    file_test::put(root.path / "backend.json", latest); EXPECT_TRUE(backend->open(window()));
    ++a.binding.release[0]; restart(); EXPECT_FALSE(backend->open(window(), true));
}
TEST_F(FileBackendTest, MissingCorruptOrOrphanStateDoesNotBecomeAProvisionedTrial) {
    start(); std::filesystem::remove(root.path / "backend.json"); EXPECT_FALSE(backend->open(window(), true));
    restart(); file_test::put(root.path / "backend.next", "partial"); EXPECT_FALSE(backend->open(window(), true));
    std::filesystem::remove(root.path / "backend.next"); file_test::put(root.path / "backend.json", "corrupt");
    EXPECT_FALSE(backend->open(window(), true));
    std::filesystem::remove(root.path / "backend.json");
    EXPECT_FALSE(backend->open(window(), true));
}
TEST_F(FileBackendTest, RollbackNeedsNewBootAndExactFallbackPairBeforeReceipt) {
    start(); EXPECT_EQ(backend->request_rollback(a.binding, {11}, window()), BackendAction::accepted);
    EXPECT_EQ(backend->inspect(window()).phase, BackendPhase::rollback_pending);
    EXPECT_EQ(backend->complete_rollback(window()), BackendAction::rejected);
    ++current->boot[0]; EXPECT_EQ(backend->complete_rollback(window()), BackendAction::rejected);
    current->active = *a.fallback; EXPECT_EQ(backend->complete_rollback(window()), BackendAction::accepted);
    EXPECT_EQ(backend->inspect(window()).phase, BackendPhase::rolled_back); EXPECT_EQ(record()["revision"], 3);
    const auto mutations = faults->mutations;
    EXPECT_EQ(backend->complete_rollback(window()), BackendAction::accepted); EXPECT_EQ(faults->mutations, mutations);
}
TEST_F(FileBackendTest, ConfirmedReceiptSurvivesNewBootWithSameDataButNeverConfirmsNewAttempt) {
    start(); ASSERT_EQ(backend->confirm(a.binding, {10}, window()), BackendAction::accepted);
    ++current->boot[0]; clock.value = {10, 110}; restart(); const auto observed = backend->inspect(window());
    ASSERT_TRUE(observed.admitted); EXPECT_EQ(observed.binding.boot, a.binding.boot); EXPECT_NE(observed.current_boot, observed.binding.boot);
    EXPECT_EQ(observed.phase, BackendPhase::confirmed);
    auto next = a.binding; ++next.boot[0]; ++next.attempt;
    EXPECT_EQ(backend->confirm(next, {12}, window()), BackendAction::rejected);
}
TEST_F(FileBackendTest, ConfirmationOwnerRecoversAfterBackendEffectWithoutReplayingIt) {
    class Ids final : public UpdateOperationIds {
        std::optional<Identity> next(const UpdateWindow&) override { return Identity{10}; }
    } ids;
    file_test::TempRoot journal_root;
    start();
    bool effect = false;
    faults->observe = [&](auto method, auto, bool done) { if (method == "replace" && done) { effect = true; throw std::runtime_error("lost_ack"); } };
    faults->fault = [&](auto method, auto, bool done) -> std::optional<FileError> {
        return effect && method == "read" && !done ? std::optional{FileError::io} : std::nullopt;
    };
    auto journal = std::make_unique<TrialJournal>(file_test::files(journal_root.path));
    auto owner = std::make_unique<ConfirmationOwner>(*journal, *backend, clock, ids);
    ASSERT_EQ(owner->enroll(true).phase, ConfirmationPhase::waiting_health);
    for (unsigned seq = 1; seq <= 6; ++seq) {
        const auto result = owner->observe({a.binding, {20}, {21}, seq, clock.value.monotonic_ms, true, true, true, true, true});
        (void)result; clock.advance(1000);
    }
    ASSERT_EQ(journal->current()->trial->phase, TrialPhase::confirm_intent);
    faults->observe = {}; faults->fault = {}; owner.reset(); journal.reset(); restart();
    journal = std::make_unique<TrialJournal>(file_test::files(journal_root.path));
    owner = std::make_unique<ConfirmationOwner>(*journal, *backend, clock, ids);
    EXPECT_EQ(owner->resume().phase, ConfirmationPhase::confirmed);
    EXPECT_EQ(owner->report().confirm_calls, 0U); EXPECT_EQ(record()["revision"], 2);
}
}
}
