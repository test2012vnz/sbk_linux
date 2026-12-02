#include <sbk_edge/storage/storage_inventory.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <stop_token>

namespace {
using namespace sbk::edge::storage;
using namespace file_test;
using J = nlohmann::json;
using Clock = std::chrono::steady_clock;

std::string raw_hash(std::string_view bytes) {
    std::array<unsigned char, 32> output{}; unsigned size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), output.data(), &size, EVP_sha256(), nullptr) != 1 || size != output.size()) {
        throw std::runtime_error("fixture digest failed");
    }
    constexpr char digits[] = "0123456789abcdef";
    std::string result(64, '0');
    for (std::size_t i = 0; i < output.size(); ++i) { result[2*i] = digits[output[i] >> 4U]; result[2*i+1] = digits[output[i] & 15U]; }
    return result;
}
class StorageInventoryTest : public ::testing::Test {
protected:
    TempRoot root;
    std::shared_ptr<FaultControl> control = std::make_shared<FaultControl>();
    std::unique_ptr<FileConfigStore> store;
    const ChangeContext context{identifier(10), ChangeSource::local_cli, identifier(11)};
    void SetUp() override {
        StoreLimits limits; limits.retained_generations = 4;
        store = std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(root.path), control), limits);
    }
    FileConfigCandidate candidate(unsigned value = 1) {
        return {std::string(64, 'a'), {{"site.json", "sbk.config.site", "1", J{{"value", value}}.dump()}}};
    }
    void init(bool audited = false) {
        const auto result = audited ? store->initialize_audited("local", identifier(1), identifier(2), candidate(), identifier(3), context) :
            store->initialize("local", identifier(1), identifier(2), candidate(), identifier(3));
        if (result.outcome != StoreOutcome::saved) { throw std::runtime_error("fixture initialize failed"); }
    }
    ConfigInventoryResult inspect(FileOperation operation = {}) { return store->inspect_storage(store->current()->version, operation); }
    void no_effects() {
        control->observe = [](auto method, auto, bool) {
            if (method != "check" && method != "list" && method != "read") { throw std::runtime_error("inspection caused IO effect"); }
        };
    }
    ConfigVersion commit(unsigned value) {
        const auto result = store->commit_audited(candidate(value), store->current()->version, identifier(20 + value), context);
        if (result.outcome != StoreOutcome::saved) { throw std::runtime_error("fixture commit failed"); }
        return *result.version;
    }
    void reset_complete() {
        const ConfigResetPlan plan{store->current()->version, identifier(50), context, identifier(40), candidate(99),
            std::string(64, 'b'), {"local"}, {"config_store"}};
        ASSERT_EQ(store->prepare_reset(plan).outcome, ResetOutcome::pending);
        for (unsigned step = 0; step < 24; ++step) {
            const auto result = store->advance_reset(identifier(50));
            if (result.outcome == ResetOutcome::completed) { return; }
            ASSERT_EQ(result.outcome, ResetOutcome::pending);
        }
        FAIL() << "reset step bound exceeded";
    }
};
TEST_F(StorageInventoryTest, ClosedAndConflictingRequestsDoNotReadOrInitialize) {
    control->observe = [](auto, auto, bool) { throw std::runtime_error("unexpected IO"); };
    EXPECT_FALSE(store->inspect_storage({}).inventory); EXPECT_EQ(store->state(), StoreState::closed);
    control->observe = {}; init();
    auto stale = store->current()->version; ++stale.revision;
    control->observe = [](auto, auto, bool) { throw std::runtime_error("unexpected IO"); };
    EXPECT_EQ(store->inspect_storage(stale).outcome, StoreOutcome::conflict);
    EXPECT_EQ(store->state(), StoreState::ready);
}
TEST_F(StorageInventoryTest, ActualRawMetadataIsOwnedBoundedAndHasNoIoEffects) {
    init(); const auto current = store->current(); const auto mutations = control->mutations;
    no_effects(); auto result = inspect();
    ASSERT_EQ(result.outcome, StoreOutcome::loaded); ASSERT_TRUE(result.inventory);
    const auto& inventory = *result.inventory;
    EXPECT_EQ(inventory.active, current->version);
    EXPECT_EQ(inventory.control.schema_id, "sbk.config.store"); EXPECT_EQ(inventory.control.format_version, 1U);
    EXPECT_EQ(inventory.control.raw_sha256, raw_hash(get(root.path / "store.json")));
    EXPECT_EQ(inventory.operations.format_version, 1U);
    EXPECT_EQ(inventory.operations.raw_sha256, raw_hash(get(root.path / "operations.json")));
    ASSERT_EQ(inventory.bindings.size(), 1U); ASSERT_EQ(inventory.generations.size(), 1U);
    EXPECT_EQ(inventory.bindings[0].raw_sha256, raw_hash(get(root.path / "bindings/local.json")));
    EXPECT_EQ(inventory.bindings[0].metadata_format, 1U);
    const auto& generation = inventory.generations[0];
    EXPECT_EQ(generation.manifest_sha256, raw_hash(get(root.path / "generations" / generation.generation_id / "manifest.json")));
    EXPECT_EQ(generation.content_digest, current->content_digest); EXPECT_EQ(generation.documents[0].schema_id, "sbk.config.site");
    EXPECT_EQ(inventory.inventory_sha256.size(), 64U); EXPECT_FALSE(inventory.reset); EXPECT_FALSE(inventory.reset_protocol);
    EXPECT_LE(inventory.began_at, inventory.sampled_at); EXPECT_LT(inventory.sampled_at, inventory.valid_until);
    EXPECT_LE(inventory.valid_until - inventory.began_at, config_inventory_max_window);
    EXPECT_EQ(control->mutations, mutations); EXPECT_EQ(store->current(), current);
    store.reset(); EXPECT_EQ(result.inventory->active, current->version);
}
TEST_F(StorageInventoryTest, UpgradedWriterDoesNotInventOperationsOrGenerationFormatTwo) {
    init(); ASSERT_EQ(store->upgrade_metadata_v2(store->current()->version, context).outcome, StoreOutcome::saved);
    no_effects(); const auto result = inspect(); ASSERT_TRUE(result.inventory);
    EXPECT_EQ(result.inventory->control.format_version, 2U); EXPECT_EQ(result.inventory->operations.format_version, 1U);
    EXPECT_EQ(result.inventory->generations[0].metadata_format, 1U);
}
TEST_F(StorageInventoryTest, MixedConfirmedPinnedAndUnreferencedGenerationsAreAllCaptured) {
    init(); const auto first = store->current()->version;
    ASSERT_EQ(store->mark_confirmed(first).outcome, StoreOutcome::saved); ASSERT_EQ(store->pin(first).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->upgrade_metadata_v2(first, context).outcome, StoreOutcome::saved);
    const auto second = commit(2); const auto third = commit(3);
    no_effects(); const auto result = inspect(); ASSERT_TRUE(result.inventory);
    const auto& inventory = *result.inventory;
    EXPECT_EQ(inventory.operations.format_version, 2U); ASSERT_EQ(inventory.generations.size(), 3U);
    EXPECT_EQ(inventory.bindings[0].active, third); EXPECT_EQ(inventory.bindings[0].confirmed, first);
    EXPECT_EQ(inventory.bindings[0].pins, (std::vector<ConfigVersion>{first}));
    EXPECT_EQ(std::count_if(inventory.generations.begin(), inventory.generations.end(), [](const auto& g) { return g.metadata_format == 1; }), 1);
    EXPECT_TRUE(std::any_of(inventory.generations.begin(), inventory.generations.end(), [&](const auto& g) { return g.generation_id == second.generation_id; }));
}
TEST_F(StorageInventoryTest, AllBindingsAreCheckedIncludingSharedGenerationReferences) {
    init(); auto alias = J::parse(get(root.path / "bindings/local.json")); alias["binding_id"] = "alias";
    put(root.path / "bindings/alias.json", alias.dump(2) + '\n');
    no_effects(); const auto result = inspect(); ASSERT_TRUE(result.inventory); ASSERT_EQ(result.inventory->bindings.size(), 2U);
    EXPECT_EQ(result.inventory->bindings[0].binding_id, "alias");
    EXPECT_EQ(result.inventory->bindings[0].active.generation_id, result.inventory->active.generation_id);
}
TEST_F(StorageInventoryTest, ConflictingReferenceInAnotherBindingFailsClosed) {
    init(); auto alias = J::parse(get(root.path / "bindings/local.json")); alias["binding_id"] = "alias";
    alias["active"]["revision"] = "2"; put(root.path / "bindings/alias.json", alias.dump(2) + '\n');
    no_effects(); EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, RetentionCapacityRemainsFour) {
    init(true); (void)commit(2); (void)commit(3); (void)commit(4);
    ASSERT_EQ(store->commit_audited(candidate(5), store->current()->version, identifier(25), context).outcome, StoreOutcome::capacity);
    no_effects(); const auto result = inspect(); ASSERT_TRUE(result.inventory); EXPECT_EQ(result.inventory->generations.size(), 4U);
}
TEST_F(StorageInventoryTest, RawWhitespaceChangesIdentityWithoutChangingTypedOwnerState) {
    init(); const auto first = inspect(); ASSERT_TRUE(first.inventory);
    const auto current = store->current(); const auto control_path = root.path / "store.json";
    put(control_path, get(control_path) + "\n"); no_effects(); const auto second = inspect(); ASSERT_TRUE(second.inventory);
    EXPECT_NE(first.inventory->control.raw_sha256, second.inventory->control.raw_sha256);
    EXPECT_NE(first.inventory->inventory_sha256, second.inventory->inventory_sha256); EXPECT_EQ(store->current(), current);
}
TEST_F(StorageInventoryTest, MissingCurrentPayloadCannotBeReplacedWithCachedSnapshot) {
    init(); std::filesystem::remove(root.path / "generations" / store->current()->version.generation_id / "site.json");
    no_effects(); EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, CorruptUnreferencedGenerationCannotBeFilteredOut) {
    init(true); const auto old = store->current()->version; (void)commit(2);
    put(root.path / "generations" / old.generation_id / "site.json", "{}\n");
    no_effects(); EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, MissingReferencedGenerationFailsClosed) {
    init(true); const auto old = store->current()->version;
    ASSERT_EQ(store->mark_confirmed(old).outcome, StoreOutcome::saved); (void)commit(2);
    std::filesystem::remove(root.path / "generations" / old.generation_id / "site.json");
    std::filesystem::remove(root.path / "generations" / old.generation_id / "manifest.json");
    std::filesystem::remove(root.path / "generations" / old.generation_id);
    no_effects(); EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, UnknownRootEntryFencesWithoutCleanup) {
    init(); put(root.path / "foreign.json", "{}\n"); no_effects();
    EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(root.path / "foreign.json"));
}
TEST_F(StorageInventoryTest, NonemptyReservedLockFailsWithoutReadingOrRewritingIt) {
    init(); put(root.path / "owner.lock", "unexpected"); no_effects();
    const auto result = inspect(); EXPECT_FALSE(result.inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
    EXPECT_EQ(get(root.path / "owner.lock"), "unexpected");
}
TEST_F(StorageInventoryTest, AtomicResetTempIsNotReconciledDuringInspection) {
    init(); const auto temp = root.path / ("reset-state.json." + identifier(80) + ".tmp"); put(temp, "{}\n"); no_effects();
    const auto result = inspect(); EXPECT_EQ(result.outcome, StoreOutcome::maintenance); EXPECT_FALSE(result.inventory);
    EXPECT_EQ(store->state(), StoreState::ready); EXPECT_TRUE(std::filesystem::exists(temp));
}
TEST_F(StorageInventoryTest, BindingTempIsNotRemovedOrPromoted) {
    init(); const auto temp = root.path / "bindings" / ("local.json." + identifier(80) + ".tmp"); put(temp, "{}\n"); no_effects();
    EXPECT_EQ(inspect().outcome, StoreOutcome::maintenance); EXPECT_TRUE(std::filesystem::exists(temp));
}
TEST_F(StorageInventoryTest, StagingOrphanRequiresExplicitRecoveryWithoutCleanup) {
    init(); const auto orphan = root.path / "staging" / identifier(80);
    ASSERT_TRUE(std::filesystem::create_directory(orphan)); ASSERT_EQ(::chmod(orphan.c_str(), 0700), 0);
    no_effects(); EXPECT_EQ(inspect().outcome, StoreOutcome::maintenance); EXPECT_TRUE(std::filesystem::exists(orphan));
}
TEST_F(StorageInventoryTest, FutureJournalDoesNotReturnPartialInventory) {
    init(); auto journal = J::parse(get(root.path / "operations.json")); journal["format_version"] = 3;
    put(root.path / "operations.json", journal.dump(2) + '\n'); no_effects();
    const auto result = inspect(); EXPECT_EQ(result.outcome, StoreOutcome::unsupported); EXPECT_FALSE(result.inventory);
    EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, MissingJournalDoesNotReturnPartialInventory) {
    init(); ASSERT_TRUE(std::filesystem::remove(root.path / "operations.json")); no_effects();
    EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, JournalWithValidChecksumStillHasToMatchSerialOwnerCache) {
    init(); auto journal = J::parse(get(root.path / "operations.json")); journal["entries"][0]["phase"] = "not_committed";
    journal["entries_sha256"] = raw_hash(journal["entries"].dump(2) + '\n');
    put(root.path / "operations.json", journal.dump(2) + '\n'); no_effects();
    EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, DocumentChangedAfterVerifiedReadIsDetectedByClosingHashCheck) {
    init(); bool changed = false;
    control->observe = [&](auto method, auto path, bool after) {
        if (!changed && method == "read" && path.ends_with("/site.json") && after) {
            changed = true; auto bytes = get(root.path / std::string(path));
            const auto position = bytes.find('1'); ASSERT_NE(position, std::string::npos); bytes[position] = '2';
            put(root.path / std::string(path), bytes);
        }
    };
    EXPECT_FALSE(inspect().inventory); EXPECT_TRUE(changed); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, NewRootEntryDuringCaptureIsDetectedByClosingDirectoryCheck) {
    init(); bool changed = false;
    control->observe = [&](auto method, auto path, bool after) {
        if (!changed && method == "read" && path.ends_with("/site.json") && after) { changed = true; put(root.path / "foreign.json", "{}\n"); }
    };
    EXPECT_FALSE(inspect().inventory); EXPECT_TRUE(changed); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, ExpiredOrRevokedAdmissionDoesNotTouchHealthyStore) {
    init(); control->observe = [](auto, auto, bool) { throw std::runtime_error("unexpected IO"); };
    EXPECT_EQ(inspect({Clock::now(), {}}).outcome, StoreOutcome::cancelled);
    EXPECT_EQ(inspect({Clock::now() + std::chrono::seconds(1), {}, [](const void*) noexcept { return false; }, nullptr}).outcome, StoreOutcome::cancelled);
    EXPECT_EQ(store->state(), StoreState::ready);
}
TEST_F(StorageInventoryTest, CancellationDuringReadDoesNotFenceHealthyStore) {
    init(); std::stop_source stop;
    control->observe = [&](auto method, auto path, bool after) { if (method == "read" && path == "store.json" && after) { stop.request_stop(); } };
    const auto result = inspect({Clock::now() + std::chrono::seconds(1), stop.get_token()});
    EXPECT_EQ(result.outcome, StoreOutcome::cancelled); EXPECT_FALSE(result.inventory); EXPECT_EQ(store->state(), StoreState::ready);
}
TEST_F(StorageInventoryTest, StopRaisedByFinalAdmissionCallbackCannotPublishInventory) {
    init(); std::stop_source stop; unsigned root_checks = 0;
    control->observe = [&](auto method, auto, bool after) { if (method == "check" && after) { ++root_checks; } };
    struct Context { unsigned& checks; std::stop_source& stop; } context_value{root_checks, stop};
    const auto result = inspect({Clock::now() + std::chrono::seconds(1), stop.get_token(), [](const void* pointer) noexcept {
        const auto& value = *static_cast<const Context*>(pointer);
        if (value.checks >= 2) { value.stop.request_stop(); }
        return true;
    }, &context_value});
    EXPECT_GE(root_checks, 2U); EXPECT_EQ(result.outcome, StoreOutcome::cancelled);
    EXPECT_FALSE(result.inventory); EXPECT_EQ(store->state(), StoreState::ready);
}
TEST_F(StorageInventoryTest, ReadIoFailureFencesWithoutReturningCachedFacts) {
    init(); control->fault = [](auto method, auto path, bool after) -> std::optional<FileError> {
        if (method == "read" && path == "operations.json" && !after) { return FileError::io; } return {};
    };
    const auto result = inspect(); EXPECT_EQ(result.file_error, FileError::io); EXPECT_FALSE(result.inventory);
    EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, CompletedResetReportsActualControlProtocolAndRecordVersions) {
    init(true); reset_complete(); no_effects(); const auto result = inspect(); ASSERT_TRUE(result.inventory);
    EXPECT_EQ(result.inventory->control.format_version, 3U); EXPECT_EQ(result.inventory->operations.format_version, 2U);
    ASSERT_TRUE(result.inventory->reset); EXPECT_EQ(result.inventory->reset->format_version, 1U);
    EXPECT_EQ(result.inventory->reset->raw_sha256, raw_hash(get(root.path / "reset-state.json")));
    EXPECT_EQ(result.inventory->reset_protocol, 1U); EXPECT_EQ(result.inventory->active.config_epoch, identifier(40));
    EXPECT_EQ(result.inventory->generations.size(), 1U);
}
TEST_F(StorageInventoryTest, PendingResetDoesNotInspectOrInitializeAnotherStore) {
    init(true); const auto old = store->current()->version;
    const ConfigResetPlan plan{old, identifier(50), context, identifier(40), candidate(99), std::string(64, 'b'), {"local"}, {"config_store"}};
    ASSERT_EQ(store->prepare_reset(plan).outcome, ResetOutcome::pending);
    control->observe = [](auto, auto, bool) { throw std::runtime_error("unexpected IO"); };
    EXPECT_EQ(store->inspect_storage(old).outcome, StoreOutcome::maintenance);
}
TEST_F(StorageInventoryTest, MissingResetAfterCompletedEpochCannotBeIgnored) {
    init(true); reset_complete(); ASSERT_TRUE(std::filesystem::remove(root.path / "reset-state.json")); no_effects();
    EXPECT_FALSE(inspect().inventory); EXPECT_EQ(store->state(), StoreState::recovery_required);
}
TEST_F(StorageInventoryTest, SummaryKeepsMixedVersionsAndKnownAbsenceWithoutInventingFormatOne) {
    init(); ASSERT_EQ(store->upgrade_metadata_v2(store->current()->version, context).outcome, StoreOutcome::saved);
    (void)commit(2); const auto actual = inspect(); ASSERT_TRUE(actual.inventory);
    const auto summary = summarize_config_inventory(*actual.inventory); ASSERT_TRUE(summary);
    EXPECT_EQ(summary->generation_count, 2U); EXPECT_EQ(summary->inventory_sha256, actual.inventory->inventory_sha256);
    const auto find = [&](std::string_view id) -> const ConfigFormatInventory& {
        const auto found = std::find_if(summary->formats.begin(), summary->formats.end(), [&](const auto& row) { return row.id == id; });
        if (found == summary->formats.end()) { throw std::runtime_error("summary contract missing"); } return *found;
    };
    EXPECT_EQ(find("sbk.config.generation").observed, (ConfigFormatRange{1, 2}));
    EXPECT_EQ(find("sbk.config.operations").observed, (ConfigFormatRange{2, 2}));
    EXPECT_FALSE(find("sbk.config.reset").observed); EXPECT_FALSE(find("sbk.config.reset-protocol").observed);
    EXPECT_EQ(find("sbk.config.site").observed, (ConfigFormatRange{1, 1}));
}
TEST_F(StorageInventoryTest, SummaryDoesNotDiscardAnUnsupportedRetainedDocumentVersion) {
    init(true); auto next = candidate(2); next.files[0].schema_version = "future-version";
    ASSERT_EQ(store->commit_audited(std::move(next), store->current()->version, identifier(60), context).outcome, StoreOutcome::saved);
    const auto actual = inspect(); ASSERT_TRUE(actual.inventory); EXPECT_FALSE(summarize_config_inventory(*actual.inventory));
}
TEST_F(StorageInventoryTest, SummaryRejectsReservedSchemaAliasesInsteadOfMergingTheirMeaning) {
    init(true); auto next = candidate(2); next.files[0].schema_id = "sbk.config.store";
    ASSERT_EQ(store->commit_audited(std::move(next), store->current()->version, identifier(60), context).outcome, StoreOutcome::saved);
    const auto actual = inspect(); ASSERT_TRUE(actual.inventory); EXPECT_FALSE(summarize_config_inventory(*actual.inventory));
}
TEST_F(StorageInventoryTest, SummaryChecksCompletedResetPresenceAndCaptureBounds) {
    init(true); reset_complete(); const auto actual = inspect(); ASSERT_TRUE(actual.inventory);
    auto copy = *actual.inventory; const auto summary = summarize_config_inventory(copy); ASSERT_TRUE(summary);
    const auto reset_format = std::find_if(summary->formats.begin(), summary->formats.end(), [](const auto& row) { return row.id == "sbk.config.reset"; });
    ASSERT_NE(reset_format, summary->formats.end()); EXPECT_EQ(reset_format->observed, (ConfigFormatRange{1, 1}));
    copy.reset.reset(); EXPECT_FALSE(summarize_config_inventory(copy)); copy = *actual.inventory;
    copy.valid_until = copy.began_at + std::chrono::seconds(1); EXPECT_FALSE(summarize_config_inventory(copy));
}
}  // namespace
