#include <sbk_edge/storage/file_config_store.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <utility>

namespace {
using namespace file_test;
using namespace sbk::edge::storage;
using Json = nlohmann::json;
FileConfigCandidate candidate(std::string name = "alpha") {
    return {std::string(64, 'a'), {{"site.json", "lab.site", "1", Json{{"name", name}}.dump()},
                                  {"network.json", "lab.network", "1", R"({"enabled":false})"}}};
}
class StoreTest : public ::testing::Test {
protected:
    TempRoot root;
    std::shared_ptr<FaultControl> control = std::make_shared<FaultControl>();
    std::unique_ptr<FileConfigStore> store;
    void make(StoreLimits limits = {}) {
        store = std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(root.path), control), limits);
    }
    void SetUp() override { make(); }
    void init() {
        const auto r = store->initialize("local", identifier(1), identifier(2), candidate(), identifier(3));
        if (r.outcome != StoreOutcome::saved) { throw std::runtime_error("fixture initialize failed"); }
    }
    void reopen() { store.reset(); make(); }
};
ChangeContext audit(unsigned actor = 10, unsigned trace = 11) {
    return {identifier(actor), ChangeSource::local_cli, identifier(trace)};
}
void write_journal_fixture(const std::filesystem::path& path, Json value) {
    const auto bytes = value.at("entries").dump(2) + '\n';
    std::array<unsigned char, 32> digest{}; unsigned length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 || length != 32) {
        throw std::runtime_error("fixture checksum failed");
    }
    constexpr char alphabet[] = "0123456789abcdef";
    std::string hash(64, '0');
    for (std::size_t i = 0; i < digest.size(); ++i) { hash[2*i] = alphabet[digest[i] >> 4]; hash[2*i+1] = alphabet[digest[i] & 15]; }
    value["entries_sha256"] = hash; put(path, value.dump(2) + '\n');
}
TEST_F(StoreTest, MetadataGoldenRecordsRemainExactAcrossUpgrade) {
    init();
    const auto fixtures = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/owner";
    EXPECT_EQ(get(root.path / "store.json"), get(fixtures / "store-v1.golden.json"));
    ASSERT_EQ(store->upgrade_metadata_v2(store->current()->version, audit()).outcome, StoreOutcome::saved);
    EXPECT_EQ(get(root.path / "store.json"), get(fixtures / "store-v2.golden.json"));
}
TEST_F(StoreTest, ContextMismatchWithValidJournalChecksumFailsClosed) {
    ASSERT_EQ(store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit()).outcome, StoreOutcome::saved);
    auto journal = Json::parse(get(root.path / "operations.json"));
    journal["entries"][0]["change_context"]["actor_id"] = identifier(99);
    write_journal_fixture(root.path / "operations.json", journal);
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required); EXPECT_FALSE(store->current());
}
TEST_F(StoreTest, InvalidLaterJournalEntryDoesNotPublishEarlierPartialMetadata) {
    const auto first = store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit());
    ASSERT_EQ(first.outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit_audited(candidate("beta"), *first.version, identifier(4), audit(12, 13)).outcome, StoreOutcome::saved);
    auto journal = Json::parse(get(root.path / "operations.json")); journal["entries"][1]["change_context"]["source"] = "claimed_admin";
    write_journal_fixture(root.path / "operations.json", journal); reopen();
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
    EXPECT_FALSE(store->operation_info(identifier(3)));
}
TEST_F(StoreTest, UpgradedStoreRejectsLegacyIntentEvenWithValidChecksum) {
    init(); ASSERT_EQ(store->upgrade_metadata_v2(store->current()->version, audit()).outcome, StoreOutcome::saved);
    auto journal = Json::parse(get(root.path / "operations.json")); journal["entries"][0]["phase"] = "intent";
    write_journal_fixture(root.path / "operations.json", journal);
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
}
TEST_F(StoreTest, DowngradedOrUnknownControlCannotBeUsedByLiveAuditedWriter) {
    ASSERT_EQ(store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit()).outcome, StoreOutcome::saved);
    auto record = Json::parse(get(root.path / "store.json")); record["format_version"] = 1; record.erase("format_context");
    put(root.path / "store.json", record.dump(2) + '\n');
    EXPECT_EQ(store->commit_audited(candidate("beta"), store->current()->version, identifier(4), audit()).outcome, StoreOutcome::recovery_required);
    EXPECT_FALSE(store->retention_view());
    record["format_version"] = 4; put(root.path / "store.json", record.dump(2) + '\n');
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::unsupported);
}
TEST_F(StoreTest, AuditedInitializeCommitAndReopenCarryContext) {
    const auto first = store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit());
    ASSERT_EQ(first.outcome, StoreOutcome::saved);
    EXPECT_EQ(first.snapshot->metadata_format, 2U); EXPECT_EQ(first.snapshot->change_context, audit());
    EXPECT_EQ(store->retention_view()->metadata_format, 2U);
    const auto second = store->commit_audited(candidate("beta"), *first.version, identifier(4), audit(12, 13));
    ASSERT_EQ(second.outcome, StoreOutcome::saved);
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->current()->change_context, audit(12, 13));
    EXPECT_EQ(store->operation_info(identifier(4))->change_context, audit(12, 13));
    EXPECT_EQ(store->operation_info(identifier(4))->phase, OperationPhase::saved);
    EXPECT_EQ(store->commit(candidate("legacy"), store->current()->version, identifier(5)).outcome, StoreOutcome::unsupported);
}
TEST_F(StoreTest, AuditedInitializationRetryVerifiesBodyAndDoesNotResetCurrent) {
    const auto first = store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit());
    ASSERT_EQ(first.outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit_audited(candidate("beta"), *first.version, identifier(4), audit(12, 13)).outcome, StoreOutcome::saved);
    const auto replay = store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit());
    EXPECT_EQ(replay.outcome, StoreOutcome::saved); EXPECT_EQ(replay.version, first.version); EXPECT_EQ(replay.snapshot->version.revision, 2U);
    EXPECT_EQ(store->initialize_audited("local", identifier(1), identifier(2), candidate("wrong"), identifier(3), audit()).outcome, StoreOutcome::conflict);
    EXPECT_EQ(store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(8), audit()).outcome, StoreOutcome::conflict);
}
TEST_F(StoreTest, UpgradePreservesLegacyGenerationAndRetainedReferences) {
    init(); const auto before = store->current();
    ASSERT_EQ(store->mark_confirmed(before->version).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->pin(before->version).outcome, StoreOutcome::saved);
    const auto manifest_path = root.path / "generations" / before->version.generation_id / "manifest.json";
    const auto original_manifest = get(manifest_path);
    EXPECT_EQ(store->commit_audited(candidate("beta"), before->version, identifier(4), audit()).outcome, StoreOutcome::unsupported);
    ASSERT_EQ(store->upgrade_metadata_v2(before->version, audit()).outcome, StoreOutcome::saved);
    EXPECT_EQ(store->current()->version, before->version); EXPECT_EQ(store->current()->metadata_format, 1U);
    const auto retained = store->retention_view(); ASSERT_TRUE(retained);
    EXPECT_EQ(retained->metadata_format, 2U); EXPECT_EQ(retained->format_context, audit());
    EXPECT_EQ(retained->confirmed, before->version); EXPECT_EQ(retained->pins, (std::vector<ConfigVersion>{before->version}));
    EXPECT_EQ(get(manifest_path), original_manifest);
    EXPECT_EQ(Json::parse(get(root.path / "operations.json"))["format_version"], 1);
    const auto mutations = control->mutations;
    EXPECT_EQ(store->upgrade_metadata_v2(before->version, audit(12, 13)).outcome, StoreOutcome::no_change);
    EXPECT_EQ(control->mutations, mutations); EXPECT_EQ(store->retention_view()->format_context, audit());
    const auto second = store->commit_audited(candidate("beta"), before->version, identifier(4), audit(12, 13));
    ASSERT_EQ(second.outcome, StoreOutcome::saved);
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->retention_view()->confirmed, before->version); EXPECT_FALSE(store->operation_info(identifier(3))->change_context);
    EXPECT_EQ(store->operation_info(identifier(4))->change_context, audit(12, 13));
    EXPECT_EQ(store->retention_view()->active, *second.version);
}
TEST_F(StoreTest, AuditedRetryChecksEveryContextFieldAndKeepsCurrent) {
    const auto a = store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit());
    ASSERT_EQ(a.outcome, StoreOutcome::saved);
    const auto b = store->commit_audited(candidate("beta"), *a.version, identifier(4), audit(12, 13));
    ASSERT_EQ(b.outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit_audited(candidate("gamma"), *b.version, identifier(5), audit(14, 15)).outcome, StoreOutcome::saved);
    const auto replay = store->commit_audited(candidate("beta"), *a.version, identifier(4), audit(12, 13));
    EXPECT_EQ(replay.outcome, StoreOutcome::saved); EXPECT_EQ(replay.version, b.version); EXPECT_EQ(replay.snapshot->version.revision, 3U);
    for (unsigned field = 0; field < 3; ++field) {
        auto changed = audit(12, 13);
        if (field == 0) { changed.actor_id = identifier(20); }
        if (field == 1) { changed.source = ChangeSource::cloud; }
        if (field == 2) { changed.trace_id = identifier(20); }
        EXPECT_EQ(store->commit_audited(candidate("beta"), *a.version, identifier(4), changed).outcome, StoreOutcome::conflict);
    }
    const auto mutations = control->mutations;
    EXPECT_EQ(store->commit_audited(candidate("gamma"), store->current()->version, identifier(6), audit()).outcome, StoreOutcome::no_change);
    EXPECT_EQ(control->mutations, mutations);
}
TEST_F(StoreTest, AuditedContextsAreClosedAndValidatedBeforeWriting) {
    for (unsigned field = 0; field < 3; ++field) {
        auto bad = audit();
        if (field == 0) { bad.actor_id = "username@example.com"; }
        if (field == 1) { bad.source = static_cast<ChangeSource>(100); }
        if (field == 2) { bad.trace_id = std::string(32, '0'); }
        EXPECT_FALSE(valid_change_context(bad));
        EXPECT_EQ(store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), bad).outcome, StoreOutcome::invalid_input);
    }
    EXPECT_FALSE(store->retention_view()); EXPECT_EQ(control->mutations, 0U);
}
TEST_F(StoreTest, RetentionCacheHasNoIoAndIsUnavailableUntilReconciled) {
    init(); const auto view = store->retention_view(); ASSERT_TRUE(view);
    control->observe = [](auto, auto, bool) { throw std::runtime_error("getter must not perform IO"); };
    EXPECT_EQ(store->retention_view(), view); EXPECT_FALSE(store->operation_info(identifier(80)));
    control->observe = {};
    control->fault = [](auto method, auto path, bool after) -> std::optional<FileError> {
        if (method == "replace" && path == "store.json" && !after) { return FileError::io; } return {};
    };
    EXPECT_EQ(store->upgrade_metadata_v2(view->active, audit()).outcome, StoreOutcome::commit_indeterminate);
    EXPECT_FALSE(store->retention_view()); EXPECT_EQ(view->metadata_format, 1U);
    control->fault = {}; ASSERT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->retention_view()->metadata_format, 1U);
}
TEST_F(StoreTest, UpgradeAfterRenameExceptionReconcilesNewFormatWithoutChangingConfig) {
    init(); const auto v = store->current()->version;
    control->observe = [](auto method, auto path, bool after) {
        if (method == "replace" && path == "store.json" && after) { throw std::runtime_error("after rename"); }
    };
    EXPECT_EQ(store->upgrade_metadata_v2(v, audit()).outcome, StoreOutcome::commit_indeterminate);
    control->observe = {}; ASSERT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->retention_view()->metadata_format, 2U); EXPECT_EQ(store->current()->version, v);
    EXPECT_EQ(store->commit_audited(candidate("beta"), v, identifier(4), audit()).outcome, StoreOutcome::saved);
}
TEST_F(StoreTest, AuditedTerminalJournalFaultStillReturnsSavedAndReconcilesContext) {
    const auto first = store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), audit());
    ASSERT_EQ(first.outcome, StoreOutcome::saved);
    unsigned journals = 0;
    control->fault = [&](auto method, auto path, bool after) -> std::optional<FileError> {
        if (method == "replace" && path == "operations.json" && !after && ++journals == 2) { return FileError::io; } return {};
    };
    EXPECT_EQ(store->commit_audited(candidate("beta"), *first.version, identifier(4), audit(12, 13)).outcome, StoreOutcome::saved);
    EXPECT_FALSE(store->retention_view());
    control->fault = {}; ASSERT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->current()->change_context, audit(12, 13));
}
TEST_F(StoreTest, VersionTwoRequiresContextAndOldReaderFloorCannotBeBypassed) {
    init(); auto expected = store->current()->version; ++expected.revision;
    EXPECT_EQ(store->upgrade_metadata_v2(expected, audit()).outcome, StoreOutcome::conflict);
    EXPECT_EQ(Json::parse(get(root.path / "store.json"))["format_version"], 1);
    auto control_record = Json::parse(get(root.path / "store.json")); control_record["format_version"] = 2;
    put(root.path / "store.json", control_record.dump(2) + '\n');
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required); EXPECT_FALSE(store->retention_view());
}
TEST_F(StoreTest, InitializeCommitAndReopenPreserveWholeGeneration) {
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::not_initialized); init();
    const auto old = store->current(); ASSERT_NE(old, nullptr);
    const auto saved = store->commit(candidate("beta"), old->version, identifier(4)); ASSERT_EQ(saved.outcome, StoreOutcome::saved);
    EXPECT_EQ(saved.version->revision, 2U); EXPECT_EQ(old->version.revision, 1U);
    EXPECT_NE(old->files, saved.snapshot->files);
    reopen(); const auto loaded = store->open("local"); ASSERT_EQ(loaded.outcome, StoreOutcome::loaded);
    EXPECT_EQ(loaded.snapshot->version, *saved.version); EXPECT_EQ(loaded.snapshot->files, saved.snapshot->files);
}
TEST_F(StoreTest, InitializeNeverOverwritesNonemptyOrDamagedStore) {
    put(root.path / "unknown", "keep");
    EXPECT_EQ(store->initialize("local", identifier(1), identifier(2), candidate(), identifier(3)).outcome, StoreOutcome::recovery_required);
    EXPECT_EQ(get(root.path / "unknown"), "keep");
    std::filesystem::remove(root.path / "unknown"); init();
    std::filesystem::remove(root.path / "bindings/local.json"); reopen();
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
    EXPECT_EQ(store->initialize("local", identifier(1), identifier(2), candidate(), identifier(4)).outcome, StoreOutcome::recovery_required);
}
TEST_F(StoreTest, CasChecksEveryIdentityField) {
    init(); const auto good = store->current()->version;
    for (int field = 0; field < 5; ++field) {
        auto bad = good;
        if (field == 0) { bad.store_id = identifier(8); }
        if (field == 1) { bad.binding_id = "other"; }
        if (field == 2) { bad.config_epoch = identifier(8); }
        if (field == 3) { ++bad.revision; }
        if (field == 4) { bad.generation_id = identifier(8); }
        EXPECT_EQ(store->commit(candidate("beta"), bad, identifier(4)).outcome, StoreOutcome::conflict);
    }
    EXPECT_EQ(store->current()->version, good);
}
TEST_F(StoreTest, NormalizedNoChangeDoesNotWriteFilesOrIncrementRevision) {
    init(); auto c = candidate(); c.files[0].bytes = " { \"name\" : \"alpha\" } "; std::reverse(c.files.begin(), c.files.end());
    const auto before = control->mutations; const auto v = store->current()->version;
    EXPECT_EQ(store->commit(c, v, identifier(4)).outcome, StoreOutcome::no_change);
    EXPECT_EQ(control->mutations, before); EXPECT_EQ(store->current()->version, v);
}
TEST_F(StoreTest, DuplicateOperationHasHistoricalVersionWithoutRelabellingCurrent) {
    init(); const auto a = store->current()->version;
    const auto b = store->commit(candidate("beta"), a, identifier(4)); ASSERT_EQ(b.outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit(candidate("gamma"), *b.version, identifier(5)).outcome, StoreOutcome::saved);
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    const auto replay = store->commit(candidate("beta"), a, identifier(4));
    EXPECT_EQ(replay.outcome, StoreOutcome::saved); EXPECT_EQ(replay.version->revision, 2U); EXPECT_EQ(replay.snapshot->version.revision, 3U);
    EXPECT_EQ(store->commit(candidate("different"), a, identifier(4)).outcome, StoreOutcome::conflict);
}
TEST_F(StoreTest, RejectsMalformedDuplicateDeepLongAndUnsupportedDocumentNames) {
    init(); const auto v = store->current()->version; const auto before = control->mutations;
    const std::vector<std::string> invalid_json{"{", "[]", R"({"x":1,"x":2})", Json{{"x", std::string(4097, 'x')}}.dump(), std::string(34, '[') + "0" + std::string(34, ']')};
    for (const auto& bytes : invalid_json) {
        auto c = candidate(); c.files[0].bytes = bytes;
        EXPECT_EQ(store->commit(c, v, identifier(4)).outcome, StoreOutcome::invalid_input);
    }
    auto c = candidate(); c.files[0].name = "../site.json";
    EXPECT_EQ(store->commit(c, v, identifier(4)).outcome, StoreOutcome::invalid_input);
    c = candidate(); c.files.push_back(c.files[0]);
    EXPECT_EQ(store->commit(c, v, identifier(4)).outcome, StoreOutcome::invalid_input);
    EXPECT_EQ(control->mutations, before);
}
TEST_F(StoreTest, HardwareDependencyChangeIsNotNoChange) {
    init(); auto c = candidate(); c.hardware_profile_digest = std::string(64, 'b');
    const auto result = store->commit(c, store->current()->version, identifier(4));
    EXPECT_EQ(result.outcome, StoreOutcome::saved); EXPECT_EQ(result.version->revision, 2U);
}
TEST_F(StoreTest, BeforePublishFailureLeavesOldVersionAndOrphanIsCollectable) {
    init(); const auto old = store->current()->version;
    control->fault = [](auto method, auto path, bool after) -> std::optional<FileError> {
        if (!after && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) { return FileError::no_space; } return {};
    };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::capacity);
    EXPECT_EQ(store->current()->version, old); control->fault = {};
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    EXPECT_TRUE(std::filesystem::is_empty(root.path / "staging"));
}
TEST_F(StoreTest, IdenticalRetentionRefsReadManifestOnlyOncePerCheck) {
    init(); const auto version = store->current()->version;
    ASSERT_EQ(store->mark_confirmed(version).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->pin(version).outcome, StoreOutcome::saved);
    unsigned manifest_reads = 0;
    control->observe = [&](auto method, auto path, bool after) {
        if (!after && method == "read" && path.ends_with("/manifest.json")) { ++manifest_reads; }
    };
    EXPECT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    EXPECT_EQ(std::exchange(manifest_reads, 0), 1U);
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    EXPECT_EQ(std::exchange(manifest_reads, 0), 1U);
    EXPECT_EQ(store->upgrade_metadata_v2(version, audit()).outcome, StoreOutcome::saved);
    EXPECT_EQ(manifest_reads, 1U);
    control->observe = {};
    const auto binding = root.path / "bindings/local.json";
    auto mismatched = Json::parse(get(binding));
    mismatched["confirmed"]["manifest_sha256"] = std::string(64, '0');
    put(binding, mismatched.dump());
    EXPECT_EQ(store->reconcile().outcome, StoreOutcome::recovery_required);
    EXPECT_FALSE(store->retention_view());
}
TEST_F(StoreTest, SameOperationReclaimsOnlyItsPreIntentStagingOrphan) {
    init(); const auto old = store->current()->version;
    ASSERT_EQ(store->mark_confirmed(old).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->pin(old).outcome, StoreOutcome::saved);
    const auto op = identifier(4);
    const auto staging = "staging/" + op;
    control->fault = [&](auto method, auto path, bool after) -> std::optional<FileError> {
        if (after && method == "write" && path == staging + "/site.json") { return FileError::io; }
        return {};
    };
    const auto failed = store->commit(candidate("beta"), old, op);
    EXPECT_EQ(failed.file_error, FileError::io);
    ASSERT_TRUE(std::filesystem::exists(root.path / staging / "site.json"));
    control->fault = [&](auto method, auto path, bool after) -> std::optional<FileError> {
        if (!after && method == "unlink" && path == staging + "/site.json") { return FileError::io; }
        return {};
    };
    EXPECT_EQ(store->commit(candidate("beta"), old, op).file_error, FileError::io);
    ASSERT_TRUE(store->current()); EXPECT_EQ(store->current()->version, old);
    ASSERT_TRUE(store->retention_view());
    EXPECT_EQ(store->retention_view()->confirmed, old);
    EXPECT_EQ(store->retention_view()->pins, std::vector{old});
    control->fault = {};
    ASSERT_EQ(store->commit(candidate("beta"), old, op).outcome, StoreOutcome::saved);
    EXPECT_FALSE(std::filesystem::exists(root.path / staging));
    EXPECT_EQ(store->current()->version.revision, old.revision + 1);
    EXPECT_EQ(store->retention_view()->confirmed, old);
    EXPECT_EQ(store->retention_view()->pins, std::vector{old});
}
TEST_F(StoreTest, RawNulInControlOrJournalPreventsOpening) {
    init();
    for (const auto name : {"store.json", "operations.json"}) {
        const auto path = root.path / name;
        const auto valid = get(path);
        put(path, valid + '\0' + "ignored");
        store.reset(); make();
        EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
        EXPECT_FALSE(store->current());
        put(path, valid);
    }
}
TEST_F(StoreTest, BindingFailureBeforeRenameIsIndeterminateThenReconcilesOld) {
    init(); const auto old = store->current()->version;
    control->fault = [](auto m, auto p, bool after) -> std::optional<FileError> { if (!after && m == "replace" && p == "bindings/local.json") { return FileError::io; } return {}; };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::commit_indeterminate);
    EXPECT_EQ(store->state(), StoreState::reconcile_required);
    EXPECT_EQ(store->commit(candidate("gamma"), old, identifier(5)).outcome, StoreOutcome::recovery_required);
    control->fault = {};
    unsigned reads = 0;
    control->observe = [&](auto method, auto path, bool after) {
        if (!after && method == "read" && path.ends_with("/manifest.json")) { ++reads; }
    };
    EXPECT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    control->observe = {};
    EXPECT_EQ(reads, 1U);
    EXPECT_EQ(store->current()->version, old); EXPECT_EQ(store->operation_status(identifier(4)).outcome, StoreOutcome::not_committed);
}
TEST_F(StoreTest, BindingSyncFailureReconcilesNewAndDuplicateDoesNotCommitAgain) {
    init(); const auto old = store->current()->version;
    control->fault = [](auto m, auto p, bool after) -> std::optional<FileError> { if (!after && m == "sync" && p == "bindings") { return FileError::io; } return {}; };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::commit_indeterminate);
    control->fault = {};
    unsigned target_manifest_reads = 0;
    control->observe = [&](auto method, auto path, bool after) {
        if (!after && method == "read" && path.ends_with("/manifest.json") &&
            !path.starts_with("generations/" + old.generation_id + '/')) { ++target_manifest_reads; }
    };
    EXPECT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    control->observe = {};
    EXPECT_EQ(target_manifest_reads, 1U); // The selected binding reuses the verified intent snapshot.
    EXPECT_EQ(store->current()->version.revision, 2U);
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::saved);
    EXPECT_EQ(store->current()->version.revision, 2U);
}
TEST_F(StoreTest, ChangedBindingCannotReuseRecoveredSnapshot) {
    init(); const auto old = store->current()->version;
    const auto path = root.path / "bindings/local.json";
    const auto previous = get(path);
    control->fault = [](auto method, auto path, bool after) -> std::optional<FileError> {
        if (!after && method == "sync" && path == "bindings") { return FileError::io; }
        return {};
    };
    ASSERT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::commit_indeterminate);
    control->fault = {};
    bool changed = false;
    control->observe = [&](auto method, auto name, bool after) {
        if (after && method == "replace" && name == "operations.json") { put(path, previous); changed = true; }
    };
    EXPECT_EQ(store->reconcile().outcome, StoreOutcome::recovery_required);
    EXPECT_TRUE(changed);
    EXPECT_FALSE(store->current());
    EXPECT_FALSE(store->retention_view());
}
TEST_F(StoreTest, ExceptionAfterActualRenameCannotReportNotCommitted) {
    init(); const auto old = store->current()->version;
    control->observe = [](auto m, auto p, bool after) { if (after && m == "replace" && p == "bindings/local.json") { throw std::runtime_error("injected"); } };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::commit_indeterminate);
    control->observe = {}; EXPECT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->current()->version.revision, 2U);
}
TEST_F(StoreTest, TerminalJournalFailureKeepsSavedButBlocksNextMutation) {
    init(); unsigned journal_writes = 0; const auto old = store->current()->version;
    control->fault = [&](auto m, auto p, bool after) -> std::optional<FileError> {
        if (!after && m == "replace" && p == "operations.json" && ++journal_writes == 2) { return FileError::io; } return {};
    };
    const auto saved = store->commit(candidate("beta"), old, identifier(4)); EXPECT_EQ(saved.outcome, StoreOutcome::saved);
    EXPECT_EQ(store->state(), StoreState::reconcile_required); EXPECT_EQ(store->current()->version.revision, 2U);
    control->fault = {}; EXPECT_EQ(store->reconcile().outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->operation_status(identifier(4)).outcome, StoreOutcome::saved);
}
TEST_F(StoreTest, CancellationBeforePublishIsCleanButAfterRenameIsSaved) {
    init(); std::stop_source stop; stop.request_stop(); const auto old = store->current()->version;
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4), {{}, stop.get_token()}).outcome, StoreOutcome::cancelled);
    std::stop_source during;
    control->observe = [&](auto m, auto p, bool after) { if (after && m == "replace" && p == "bindings/local.json") { during.request_stop(); } };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(5), {std::chrono::steady_clock::time_point::max(), during.get_token()}).outcome, StoreOutcome::saved);
}
TEST_F(StoreTest, IntegrityAndFutureFormatFailuresDoNotInitializeDefaults) {
    init(); const auto data = root.path / "generations" / store->current()->version.generation_id / "site.json";
    put(data, R"({"name":"tampered"})"); reopen();
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required); EXPECT_EQ(store->current(), nullptr);
    auto control_json = Json::parse(get(root.path / "store.json")); control_json["format_version"] = 99;
    put(root.path / "store.json", control_json.dump()); reopen();
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::unsupported);
}
TEST_F(StoreTest, JournalChecksumDetectsChangedHistory) {
    init(); auto j = Json::parse(get(root.path / "operations.json")); j["entries"][0]["phase"] = "not_committed";
    put(root.path / "operations.json", j.dump()); reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
}
TEST_F(StoreTest, MalformedResetMarkerBlocksOpenAndNeverPurges) {
    init(); put(root.path / "reset-state.json", R"({"phase":"intent"})"); reopen();
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / "store.json"));
}
TEST_F(StoreTest, RetainsConfirmedPinnedAndOtherBindingAcrossGarbageCollection) {
    init(); const auto a = store->current(); ASSERT_EQ(store->mark_confirmed(a->version).outcome, StoreOutcome::saved);
    const auto b = store->commit(candidate("beta"), a->version, identifier(4)); ASSERT_EQ(b.outcome, StoreOutcome::saved);
    ASSERT_EQ(store->pin(*b.version).outcome, StoreOutcome::saved);
    const auto c = store->commit(candidate("gamma"), *b.version, identifier(5)); ASSERT_EQ(c.outcome, StoreOutcome::saved);
    auto other = Json::parse(get(root.path / "bindings/local.json")); other["binding_id"] = "rollback";
    put(root.path / "bindings/rollback.json", other.dump());
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    EXPECT_TRUE(std::filesystem::exists(root.path / "generations" / a->version.generation_id));
    EXPECT_TRUE(std::filesystem::exists(root.path / "generations" / b.version->generation_id));
    EXPECT_EQ(store->unpin(*b.version).outcome, StoreOutcome::saved);
    std::filesystem::remove(root.path / "bindings/rollback.json");
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    EXPECT_FALSE(std::filesystem::exists(root.path / "generations" / b.version->generation_id));
    EXPECT_EQ(a->version.revision, 1U); EXPECT_FALSE(a->files.empty());
}
TEST_F(StoreTest, MissingActiveBindingMustNotLetGcDeleteCurrentGeneration) {
    init(); const auto gen = store->current()->version.generation_id;
    std::filesystem::remove(root.path / "bindings/local.json");
    EXPECT_NE(store->collect_garbage().outcome, StoreOutcome::saved);
    EXPECT_TRUE(std::filesystem::exists(root.path / "generations" / gen));
}
TEST_F(StoreTest, NeverSelectsOrphanOrNewerLookingGeneration) {
    init(); const auto old = store->current()->version;
    const auto orphan = root.path / "generations" / std::string(32, 'f');
    std::filesystem::create_directory(orphan); ASSERT_EQ(::chmod(orphan.c_str(), 0700), 0); put(orphan / "site.json", R"({"name":"orphan"})");
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded); EXPECT_EQ(store->current()->version, old);
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved); EXPECT_FALSE(std::filesystem::exists(orphan));
}
TEST_F(StoreTest, GenerationCapacityRequiresGcAndDoesNotErasePins) {
    store.reset(); StoreLimits limits; limits.retained_generations = 2; make(limits); init();
    const auto a = store->current()->version; ASSERT_EQ(store->mark_confirmed(a).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit(candidate("beta"), a, identifier(4)).outcome, StoreOutcome::saved);
    const auto b = store->current()->version;
    EXPECT_EQ(store->commit(candidate("gamma"), b, identifier(5)).outcome, StoreOutcome::capacity);
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    EXPECT_TRUE(std::filesystem::exists(root.path / "generations" / a.generation_id));
    EXPECT_EQ(store->commit(candidate("gamma"), b, identifier(6)).outcome, StoreOutcome::capacity);
}
TEST_F(StoreTest, InvalidLimitsAndDocumentCeilingAreRejected) {
    store.reset(); StoreLimits bad; bad.document_bytes = 0;
    EXPECT_THROW(FileConfigStore(files(root.path), bad), std::invalid_argument);
    StoreLimits limits; limits.document_bytes = 128; make(limits); init();
    auto c = candidate(std::string(200, 'x'));
    EXPECT_EQ(store->commit(c, store->current()->version, identifier(4)).outcome, StoreOutcome::invalid_input);
}
struct FaultPoint { const char* name; const char* method; const char* path; bool after; unsigned occurrence; StoreOutcome outcome; unsigned revision; };
class StoreFaultTest : public StoreTest, public ::testing::WithParamInterface<FaultPoint> {};
TEST_P(StoreFaultTest, FaultCannotExposeHalfGenerationOrLoseConfirmedCommit) {
    init(); const auto old = store->current()->version; const auto point = GetParam(); unsigned count = 0; bool hit = false;
    control->fault = [&](auto method, auto path, bool after) -> std::optional<FileError> {
        const bool path_match = std::string_view(point.path) == "document" ? path.starts_with("staging/") && path.ends_with("site.json") :
                                std::string_view(point.path) == "generation" ? path.starts_with("generations/") : path == point.path;
        if (method == point.method && path_match && after == point.after && ++count == point.occurrence) { hit = true; return FileError::io; }
        return {};
    };
    const auto r = store->commit(candidate("beta"), old, identifier(4)); EXPECT_TRUE(hit); EXPECT_EQ(r.outcome, point.outcome);
    control->fault = {}; reopen(); const auto loaded = store->open("local");
    ASSERT_EQ(loaded.outcome, StoreOutcome::loaded); EXPECT_EQ(loaded.version->revision, point.revision);
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->current()->version.revision, point.revision);
}
INSTANTIATE_TEST_SUITE_P(CommitBoundaries, StoreFaultTest, ::testing::Values(
    FaultPoint{"DocumentWriteBefore", "write", "document", false, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"DocumentWriteAfter", "write", "document", true, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"GenerationPublishBefore", "publish", "generation", false, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"GenerationPublishAfter", "publish", "generation", true, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"GenerationDirectorySync", "sync", "generations", false, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"StagingDirectorySync", "sync", "staging", false, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"IntentReplaceBefore", "replace", "operations.json", false, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"IntentReplaceAfter", "replace", "operations.json", true, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"IntentDirectorySync", "sync", "", false, 1, StoreOutcome::not_committed, 1},
    FaultPoint{"BindingReplaceBefore", "replace", "bindings/local.json", false, 1, StoreOutcome::commit_indeterminate, 1},
    FaultPoint{"BindingReplaceAfter", "replace", "bindings/local.json", true, 1, StoreOutcome::commit_indeterminate, 2},
    FaultPoint{"BindingSyncAfter", "sync", "bindings", true, 1, StoreOutcome::commit_indeterminate, 2},
    FaultPoint{"TerminalReplaceBefore", "replace", "operations.json", false, 2, StoreOutcome::saved, 2},
    FaultPoint{"TerminalReplaceAfter", "replace", "operations.json", true, 2, StoreOutcome::saved, 2},
    FaultPoint{"TerminalDirectorySync", "sync", "", false, 2, StoreOutcome::saved, 2}
), [](const auto& p) { return p.param.name; });

TEST_F(StoreTest, LowSpaceFailsInitializationBeforeCreatingMetadata) {
    control->fault = [](auto method, auto, bool after) -> std::optional<FileError> { if (!after && method == "space") { return FileError::no_space; } return {}; };
    EXPECT_EQ(store->initialize("local", identifier(1), identifier(2), candidate(), identifier(3)).outcome, StoreOutcome::capacity);
    EXPECT_EQ(control->mutations, 0U); EXPECT_FALSE(std::filesystem::exists(root.path / "store.json"));
}
TEST_F(StoreTest, BindingChangedDuringPreparationDoesNotGetOverwritten) {
    init(); const auto old = store->current()->version;
    control->observe = [&](auto method, auto, bool after) {
        if (after && method == "publish") {
            auto binding = Json::parse(get(root.path / "bindings/local.json")); binding["config_epoch"] = identifier(99);
            put(root.path / "bindings/local.json", binding.dump());
        }
    };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::recovery_required);
    EXPECT_EQ(Json::parse(get(root.path / "bindings/local.json")).at("config_epoch"), identifier(99));
    EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StoreTest, CorruptConfirmedDependencyDoesNotPublishPartialOpenSnapshot) {
    init(); const auto old = store->current()->version; ASSERT_EQ(store->mark_confirmed(old).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::saved);
    put(root.path / "generations" / old.generation_id / "site.json", "{}"); reopen();
    EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required); EXPECT_EQ(store->current(), nullptr);
}
TEST_F(StoreTest, UnknownBindingFileStopsGcBeforeDeletingAnyGeneration) {
    init(); const auto old = store->current()->version;
    ASSERT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::saved);
    put(root.path / "bindings/rollback.jsom", "{}");
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / "generations" / old.generation_id));
}
TEST_F(StoreTest, OperationHistorySurvivesGcAndCompactionHasBoundedWindow) {
    store.reset(); StoreLimits limits; limits.operation_records = 2; make(limits); init();
    const auto a = store->current()->version;
    const auto b = store->commit(candidate("beta"), a, identifier(4)); ASSERT_EQ(b.outcome, StoreOutcome::saved);
    ASSERT_EQ(store->commit(candidate("gamma"), *b.version, identifier(5)).outcome, StoreOutcome::saved);
    EXPECT_EQ(store->collect_garbage().outcome, StoreOutcome::saved); reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->operation_status(identifier(4)).outcome, StoreOutcome::saved);
    EXPECT_EQ(store->operation_status(identifier(4)).version->revision, 2U);
    EXPECT_EQ(store->operation_status(identifier(3)).outcome, StoreOutcome::not_initialized);
}
class ControlledIds final : public GenerationIdSource {
public:
    unsigned counter = 1000;
    std::function<std::optional<std::string>()> override;
    std::optional<std::string> next() override { return override ? override() : std::optional<std::string>(identifier(counter++)); }
};
TEST_F(StoreTest, GenerationCollisionRetriesAndEntropyFailureNeverPublishes) {
    store.reset(); auto ids = std::make_unique<ControlledIds>(); auto* source = ids.get();
    store = std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(root.path), control), StoreLimits{}, std::move(ids)); init();
    const auto old = store->current()->version; bool first = true;
    source->override = [&]() -> std::optional<std::string> { if (std::exchange(first, false)) { return old.generation_id; } return identifier(source->counter++); };
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::saved);
    const auto b = store->current()->version;
    source->override = []() -> std::optional<std::string> { return {}; };
    EXPECT_EQ(store->commit(candidate("gamma"), b, identifier(5)).outcome, StoreOutcome::not_committed);
    EXPECT_EQ(store->current()->version, b);
}
TEST_F(StoreTest, UnexpectedNestedGenerationTreeStopsBeforeCommit) {
    init(); const auto old = store->current()->version;
    const auto nested = root.path / "generations" / old.generation_id / "unexpected";
    std::filesystem::create_directory(nested); ASSERT_EQ(::chmod(nested.c_str(), 0700), 0);
    EXPECT_EQ(store->commit(candidate("beta"), old, identifier(4)).outcome, StoreOutcome::recovery_required);
    EXPECT_EQ(store->current()->version, old);
}
}  // namespace
