#include <sbk_edge/storage/config_reset.hpp>
#include "support/durable_test_support.hpp"
#include "config_reset_codec.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <array>

namespace {
using namespace file_test;
using namespace sbk::edge::storage;
using J = nlohmann::json;
FileConfigCandidate reset_candidate(std::string name = "factory") {
    return {std::string(64, 'a'), {{"site.json", "lab.site", "1", J{{"name", name}}.dump()},
        {"network.json", "lab.network", "1", R"({"enabled":false})"}}};
}
class ResetStoreTest : public ::testing::Test {
protected:
    TempRoot root;
    std::shared_ptr<FaultControl> control = std::make_shared<FaultControl>();
    std::unique_ptr<FileConfigStore> store;
    ChangeContext context{identifier(10), ChangeSource::local_cli, identifier(11)};
    void make(StoreLimits limits = {}) { store = std::make_unique<FileConfigStore>(std::make_unique<FaultFiles>(files(root.path), control), limits); }
    void SetUp() override {
        make();
        if (store->initialize_audited("local", identifier(1), identifier(2), reset_candidate("site"), identifier(3), context).outcome != StoreOutcome::saved) {
            throw std::runtime_error("reset fixture initialization failed");
        }
    }
    void reopen() { store.reset(); make(); }
    ConfigResetPlan plan(unsigned operation = 50, unsigned epoch = 40) {
        return {store->current()->version, identifier(operation), context, identifier(epoch), reset_candidate(), std::string(64, 'b'),
            {"local"}, {"config_store", "runtime_safety", "site_state"}};
    }
    ConfigResetResult advance_pending(std::string_view operation) {
        const auto state = store->reset_state();
        if (!state || !state->pending) { return {ResetOutcome::recovery_required, {}, state, {}}; }
        std::optional<ConfigResetReceipt> receipt;
        if (state->pending->phase == ResetPhase::purging) {
            for (const auto& p : state->pending->participants) {
                if (p.id != "config_store" && !p.purged) { receipt = ConfigResetReceipt{p.id, identifier(90), 1}; break; }
            }
        }
        return store->advance_reset(operation, receipt ? &*receipt : nullptr);
    }
    ConfigResetResult finish(std::string operation = identifier(50)) {
        for (unsigned i = 0; i < 24; ++i) {
            auto result = advance_pending(operation);
            if (result.outcome != ResetOutcome::pending) { return result; }
        }
        throw std::runtime_error("reset fixture step bound exceeded");
    }
};
TEST_F(ResetStoreTest, ResetChangesEpochPurgesConfirmedPinsAndJournalThenNormalWritesRemainAudited) {
    const auto old = store->current()->version;
    ASSERT_EQ(store->mark_confirmed(old).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->pin(old).outcome, StoreOutcome::saved);
    auto request = plan(); ASSERT_EQ(store->prepare_reset(request).outcome, ResetOutcome::pending);
    EXPECT_FALSE(store->current()); EXPECT_FALSE(store->retention_view());
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    const auto now = store->current()->version;
    EXPECT_EQ(now.store_id, old.store_id); EXPECT_EQ(now.config_epoch, identifier(40)); EXPECT_EQ(now.revision, 1U);
    EXPECT_NE(now.generation_id, old.generation_id); EXPECT_EQ(store->current()->metadata_format, 2U);
    ASSERT_TRUE(store->retention_view()); EXPECT_EQ(store->retention_view()->metadata_format, 3U);
    EXPECT_FALSE(store->retention_view()->confirmed); EXPECT_TRUE(store->retention_view()->pins.empty());
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root.path / "generations"), std::filesystem::directory_iterator{}), 1);
    EXPECT_TRUE(J::parse(get(root.path / "operations.json"))["entries"].empty());
    EXPECT_EQ(store->commit_audited(reset_candidate("commissioned"), old, identifier(60), context).outcome, StoreOutcome::conflict);
    ASSERT_EQ(store->commit_audited(reset_candidate("commissioned"), now, identifier(60), context).outcome, StoreOutcome::saved);
    EXPECT_EQ(J::parse(get(root.path / "operations.json"))["format_version"], 2);
    EXPECT_EQ(store->upgrade_metadata_v2(store->current()->version, context).outcome, StoreOutcome::no_change);
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded); EXPECT_EQ(store->current()->version.revision, 2U);
    const auto current = store->current()->version;
    EXPECT_EQ(store->prepare_reset(request).outcome, ResetOutcome::completed); EXPECT_EQ(store->current()->version, current);
}
TEST_F(ResetStoreTest, DesiredJournalIsHiddenDuringTheResetEpochSwitch) {
    const auto old = store->current()->version;
    const auto provision = identifier(3);
    ASSERT_EQ(store->operation_status(provision).version, old);
    ASSERT_TRUE(store->operation_info(provision));
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    EXPECT_EQ(store->operation_status(provision).outcome, StoreOutcome::maintenance);
    EXPECT_FALSE(store->operation_info(provision));
    const auto operation = identifier(50);
    ASSERT_EQ(advance_pending(operation).outcome, ResetOutcome::pending);
    ASSERT_EQ(advance_pending(operation).outcome, ResetOutcome::pending);
    ASSERT_EQ(store->reset_state()->pending->phase, ResetPhase::purging);
    EXPECT_EQ(J::parse(get(root.path / "store.json")).at("config_epoch"), identifier(40));
    EXPECT_EQ(J::parse(get(root.path / "operations.json")).at("config_epoch"), old.config_epoch);
    const auto hidden = store->operation_status(provision);
    EXPECT_EQ(hidden.outcome, StoreOutcome::maintenance);
    EXPECT_FALSE(hidden.version);
    EXPECT_FALSE(hidden.snapshot);
    EXPECT_FALSE(store->operation_info(provision));

    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    EXPECT_EQ(store->operation_status(provision).outcome, StoreOutcome::not_initialized);
    ASSERT_EQ(store->commit_audited(reset_candidate("new site"), store->current()->version, identifier(60), context).outcome, StoreOutcome::saved);
    const auto commissioned = store->operation_info(identifier(60));
    ASSERT_TRUE(commissioned);
    EXPECT_EQ(commissioned->target, store->current()->version);
    EXPECT_NE(commissioned->target.config_epoch, old.config_epoch);
}
TEST_F(ResetStoreTest, CompleteResetPublishesEightCanonicalMarkers) {
    unsigned markers = 0;
    control->observe = [&](auto method, auto path, bool after) {
        if (after && method == "replace" && path == "reset-state.json") {
            const auto bytes = get(root.path / path);
            EXPECT_EQ(bytes, reset_detail::encode(reset_detail::decode(bytes)));
            ++markers;
        }
    };
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    EXPECT_EQ(markers, 8U);
    control->observe = {};
}
TEST_F(ResetStoreTest, SecondResetKeepsPreviousSummaryUntilNewFenceAndHistoricalTargetMayBeGarbageCollected) {
    auto first = plan(); ASSERT_EQ(store->prepare_reset(first).outcome, ResetOutcome::pending);
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    ASSERT_EQ(store->commit_audited(reset_candidate("new site"), store->current()->version, identifier(60), context).outcome, StoreOutcome::saved);
    ASSERT_EQ(store->collect_garbage().outcome, StoreOutcome::saved);
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->prepare_reset(first).outcome, ResetOutcome::completed);
    auto second = plan(51, 41); ASSERT_EQ(store->prepare_reset(second).outcome, ResetOutcome::pending);
    ASSERT_TRUE(store->reset_state()->completed); EXPECT_EQ(store->reset_state()->completed->operation_id, identifier(50));
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::maintenance);
    ASSERT_EQ(finish(identifier(51)).outcome, ResetOutcome::completed);
    EXPECT_EQ(store->current()->version.config_epoch, identifier(41)); EXPECT_FALSE(store->reset_state()->pending);
    EXPECT_EQ(store->reset_state()->completed->operation_id, identifier(51));
}
TEST_F(ResetStoreTest, AllAdmittedBindingsAreReplacedAndUnknownInventoryCannotBegin) {
    auto b = J::parse(get(root.path / "bindings/local.json")); b["binding_id"] = "rollback";
    put(root.path / "bindings/rollback.json", b.dump(2) + '\n');
    auto p = plan(); EXPECT_EQ(store->prepare_reset(p).outcome, ResetOutcome::conflict);
    EXPECT_FALSE(std::filesystem::exists(root.path / "reset-state.json"));
    p.bindings.push_back("rollback"); ASSERT_EQ(store->prepare_reset(p).outcome, ResetOutcome::pending);
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    const auto factory = store->current()->version;
    reopen(); ASSERT_EQ(store->open("rollback").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->current()->version.generation_id, factory.generation_id); EXPECT_EQ(store->current()->version.config_epoch, factory.config_epoch);
}
TEST_F(ResetStoreTest, KnownRetryChecksFingerprintBeforeFreshCasOrDefaults) {
    auto p = plan(); ASSERT_EQ(store->prepare_reset(p).outcome, ResetOutcome::pending);
    p.defaults.files.clear(); p.new_epoch = "not an epoch";
    EXPECT_EQ(store->prepare_reset(p).outcome, ResetOutcome::pending);
    p.context.actor_id = identifier(12); EXPECT_EQ(store->prepare_reset(p).outcome, ResetOutcome::conflict);
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
}
TEST_F(ResetStoreTest, FenceCommittedBeforePhaseWriteIsRecoveredWithoutNewEpoch) {
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    bool fired = false;
    control->fault = [&](std::string_view method, std::string_view path, bool after) -> std::optional<sbk::edge::platform::FileError> {
        if (!fired && method == "write" && path.starts_with("reset-state.json.") && !after) { fired = true; return sbk::edge::platform::FileError::io; }
        return {};
    };
    EXPECT_EQ(store->advance_reset(identifier(50)).outcome, ResetOutcome::indeterminate); ASSERT_TRUE(fired);
    EXPECT_EQ(J::parse(get(root.path / "store.json"))["config_epoch"], identifier(40));
    control->fault = {}; reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::maintenance);
    EXPECT_EQ(store->reset_state()->pending->phase, ResetPhase::prepared);
    ASSERT_EQ(finish().outcome, ResetOutcome::completed); EXPECT_EQ(store->current()->version.config_epoch, identifier(40));
}
TEST_F(ResetStoreTest, IntentRenameErrorReconcilesTargetOrTempWithoutPromotingTemp) {
    const auto original = store->current()->version;
    bool fired = false;
    control->fault = [&](std::string_view method, std::string_view path, bool after) -> std::optional<sbk::edge::platform::FileError> {
        if (!fired && method == "replace" && path == "reset-state.json" && !after) { fired = true; return sbk::edge::platform::FileError::io; }
        return {};
    };
    EXPECT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::indeterminate); ASSERT_TRUE(fired);
    control->fault = {}; reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->current()->version, original); EXPECT_FALSE(store->reset_state());
}
TEST_F(ResetStoreTest, ExceptionAfterIntentRenameFencesBeforeReopen) {
    auto pending = plan();
    control->observe = [](auto method, auto path, bool after) {
        if (after && method == "replace" && path == "reset-state.json") { throw std::runtime_error("injected"); }
    };
    EXPECT_EQ(store->prepare_reset(std::move(pending)).outcome, ResetOutcome::indeterminate);
    EXPECT_EQ(store->state(), StoreState::reconcile_required);
    EXPECT_FALSE(store->current());
    ASSERT_TRUE(store->reset_state() && store->reset_state()->pending);
    EXPECT_FALSE(store->verified_reset_state());
    unsigned syncs = 0;
    control->observe = [&](auto method, auto path, bool after) {
        if (after && method == "sync" && path.empty()) { ++syncs; }
    };
    EXPECT_EQ(store->load_reset_defaults().outcome, StoreOutcome::loaded);
    EXPECT_EQ(syncs, 1U);
    const auto verified = store->verified_reset_state();
    ASSERT_TRUE(verified && verified->pending);
    EXPECT_EQ(store->load_reset_defaults().outcome, StoreOutcome::loaded);
    EXPECT_EQ(syncs, 1U);
    control->observe = {};
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::maintenance);
    EXPECT_EQ(finish().outcome, ResetOutcome::completed);
}
TEST_F(ResetStoreTest, PendingCancellationDoesNotDiscardIntentOrExposeOldSnapshot) {
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    std::stop_source stop; stop.request_stop();
    EXPECT_EQ(store->advance_reset(identifier(50), nullptr, {std::chrono::steady_clock::time_point::max(), stop.get_token()}).outcome, ResetOutcome::pending);
    EXPECT_TRUE(std::filesystem::exists(root.path / "reset-state.json")); EXPECT_FALSE(store->current());
    reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::maintenance);
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
}
TEST_F(ResetStoreTest, StoreThreeRequiresResetLinkageAndUnknownRecordVersionsStayClosed) {
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending); ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    const auto record = get(root.path / "reset-state.json");
    std::filesystem::remove(root.path / "reset-state.json"); reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
    put(root.path / "reset-state.json", record); reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    auto j = J::parse(record); j["format_version"] = 2; put(root.path / "reset-state.json", j.dump());
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::unsupported);
}
TEST_F(ResetStoreTest, InvalidOrOversizedMetadataCannotAuthorizePurge) {
    put(root.path / "reset-state.json", R"({"format":"sbk.config.reset","format_version":1,"format_version":1})");
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
    put(root.path / "reset-state.json", std::string(reset_record_bytes + 1, ' '));
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
}
TEST_F(ResetStoreTest, RawNulInValidPendingRecordPreventsOpening) {
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    const auto path = root.path / "reset-state.json";
    const auto bytes = get(path) + '\0' + "ignored";
    put(path, bytes);
    reopen(); EXPECT_EQ(store->open("local").outcome, StoreOutcome::recovery_required);
    EXPECT_FALSE(store->current());
    EXPECT_EQ(get(path), bytes);
}
TEST_F(ResetStoreTest, CapacityAndInvalidInventoryCannotStartIntentOrDiscardPinnedData) {
    const auto old = store->current()->version;
    ASSERT_EQ(store->mark_confirmed(old).outcome, StoreOutcome::saved); ASSERT_EQ(store->pin(old).outcome, StoreOutcome::saved);
    auto p = plan(); p.participants = {"runtime_safety"}; EXPECT_EQ(store->prepare_reset(p).outcome, ResetOutcome::invalid);
    EXPECT_FALSE(std::filesystem::exists(root.path / "reset-state.json"));
    store.reset(); StoreLimits limits; limits.retained_generations = 1; make(limits);
    ASSERT_EQ(store->open("local").outcome, StoreOutcome::loaded);
    EXPECT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::capacity);
    EXPECT_EQ(store->current()->version, old); EXPECT_EQ(store->retention_view()->confirmed, old);
}
TEST_F(ResetStoreTest, UnknownCleanupEntryIsPreservedAndBlocksCompletion) {
    const auto old = store->current()->version;
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    for (unsigned i = 0; i < 12 && store->reset_state()->pending->phase != ResetPhase::factory_bound; ++i) {
        const auto state = store->reset_state(); std::optional<ConfigResetReceipt> receipt;
        if (state->pending->phase == ResetPhase::purging) {
            for (const auto& p : state->pending->participants) { if (p.id != "config_store" && !p.purged) { receipt = {p.id, identifier(90), 1}; break; } }
        }
        ASSERT_EQ(store->advance_reset(identifier(50), receipt ? &*receipt : nullptr).outcome, ResetOutcome::pending);
    }
    ASSERT_EQ(store->reset_state()->pending->phase, ResetPhase::factory_bound);
    const auto foreign = root.path / "generations" / old.generation_id / "unknown-backup.key";
    put(foreign, "lab unknown entry");
    EXPECT_EQ(store->advance_reset(identifier(50)).outcome, ResetOutcome::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(foreign)); EXPECT_TRUE(store->reset_state()->pending);
}
class ResetCleanupTest : public ResetStoreTest, public ::testing::WithParamInterface<std::string_view> {};
TEST_P(ResetCleanupTest, EmptyCleanupRetryMustSyncParentBeforeAdvancingMarker) {
    const auto parent = GetParam();
    const auto old = store->current()->version;
    const auto operation = identifier(50);
    ASSERT_EQ(store->prepare_reset(plan()).outcome, ResetOutcome::pending);
    for (unsigned i = 0; i < 8 && store->reset_state()->pending->phase != ResetPhase::factory_bound; ++i) {
        ASSERT_EQ(advance_pending(operation).outcome, ResetOutcome::pending);
    }
    ASSERT_EQ(store->reset_state()->pending->phase, ResetPhase::factory_bound);
    auto victim = root.path / parent;
    if (parent == "generations") { victim /= old.generation_id; }
    if (parent == "staging") {
        victim /= identifier(75);
        ASSERT_TRUE(std::filesystem::create_directory(victim));
        ASSERT_EQ(::chmod(victim.c_str(), 0700), 0);
        put(victim / "site.json", "orphan");
    }
    if (parent == "bindings") {
        victim /= "local.json." + identifier(75) + ".tmp";
        put(victim, "orphan");
    }
    ASSERT_TRUE(std::filesystem::exists(victim));
    unsigned sync_failures = 0;
    control->fault = [&](auto method, auto path, bool after) -> std::optional<sbk::edge::platform::FileError> {
        if (!after && method == "sync" && path == parent) {
            ++sync_failures; return sbk::edge::platform::FileError::io;
        }
        return {};
    };
    for (unsigned attempt = 1; attempt <= 2; ++attempt) {
        const auto failed = advance_pending(operation);
        EXPECT_EQ(failed.outcome, ResetOutcome::indeterminate);
        EXPECT_EQ(failed.file_error, sbk::edge::platform::FileError::io);
        EXPECT_FALSE(std::filesystem::exists(victim));
        EXPECT_EQ(sync_failures, attempt);
        reopen(); ASSERT_EQ(store->open("local").outcome, StoreOutcome::maintenance);
        ASSERT_EQ(store->reset_state()->pending->phase, ResetPhase::factory_bound);
    }
    control->fault = {};
    constexpr std::array<std::string_view, 3> parents{"staging", "generations", "bindings"};
    std::array<bool, parents.size()> synced{};
    unsigned transitions = 0;
    control->observe = [&](auto method, auto path, bool after) {
        if (after && method == "sync") {
            for (std::size_t i = 0; i < parents.size(); ++i) { if (path == parents[i]) { synced[i] = true; } }
        }
        if (!after && method == "replace" && path == "reset-state.json") {
            for (std::size_t i = 0; i < parents.size(); ++i) { EXPECT_TRUE(synced[i]) << parents[i]; }
            synced.fill(false);
            ++transitions;
        }
    };
    ASSERT_EQ(finish().outcome, ResetOutcome::completed);
    EXPECT_EQ(transitions, 2U);
    control->observe = {};
}
INSTANTIATE_TEST_SUITE_P(ResetCleanupParents, ResetCleanupTest, ::testing::Values("generations", "staging", "bindings"),
    [](const auto& p) { return std::string(p.param); });
TEST(ResetCodecTest, GoldenPendingCompletedAndStoreFloorRepresentIndependentVersions) {
    const auto directory = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/reset";
    for (const auto* name : {"pending-v1.golden.json", "completed-v1.golden.json"}) {
        const auto bytes = get(directory / name); const auto state = reset_detail::decode(bytes);
        EXPECT_EQ(reset_detail::encode(state), bytes);
        const auto& r = state.pending ? *state.pending : *state.completed;
        EXPECT_EQ(r.expected.revision, 7U); EXPECT_EQ(r.target.revision, 1U); EXPECT_NE(r.expected.config_epoch, r.target.config_epoch);
    }
    const auto store = J::parse(get(directory / "store-v3.golden.json"));
    EXPECT_EQ(store.at("format_version"), 3); EXPECT_EQ(store.at("reset_protocol"), 1);
    auto broken = get(directory / "pending-v1.golden.json"); broken.insert(1, "\"format\":\"sbk.config.reset\",");
    EXPECT_THROW((void)reset_detail::decode(broken), reset_detail::CodecError);
    auto future = J::parse(get(directory / "pending-v1.golden.json")); future["format_version"] = 2;
    EXPECT_THROW((void)reset_detail::decode(future.dump()), reset_detail::CodecError);
}
struct ResetBoundary { const char* name; const char* phase; const char* method; const char* path; bool after; };
class ResetFaultTest : public ResetStoreTest, public ::testing::WithParamInterface<ResetBoundary> {};
TEST_P(ResetFaultTest, EveryDurableBoundaryKeepsOldOrResumesTheRecordedFactoryTarget) {
    const auto p = GetParam(); const auto original = store->current()->version; bool fired = false;
    control->fault = [&](std::string_view method, std::string_view path, bool after) -> std::optional<sbk::edge::platform::FileError> {
        if (fired || method != p.method || after != p.after || !path.starts_with(p.path)) { return {}; }
        std::string phase = "none";
        if (std::filesystem::exists(root.path / "reset-state.json")) {
            const auto record = J::parse(get(root.path / "reset-state.json")).at("state").at("pending");
            phase = record.is_null() ? "completed" : record.at("phase").get<std::string>();
        }
        if (phase != p.phase) { return {}; }
        fired = true; return sbk::edge::platform::FileError::io;
    };
    auto result = store->prepare_reset(plan());
    if (!fired && result.outcome == ResetOutcome::pending) { result = finish(); }
    ASSERT_TRUE(fired) << p.name;
    EXPECT_NE(result.outcome, ResetOutcome::completed);
    control->fault = {}; reopen(); const auto opened = store->open("local");
    if (opened.outcome == StoreOutcome::maintenance) {
        const auto target = store->reset_state()->pending->target;
        ASSERT_EQ(finish().outcome, ResetOutcome::completed);
        EXPECT_EQ(store->current()->version, target); EXPECT_NE(target.config_epoch, original.config_epoch);
    } else {
        ASSERT_EQ(opened.outcome, StoreOutcome::loaded);
        if (!store->reset_state()) { EXPECT_EQ(store->current()->version, original); }
        else { ASSERT_TRUE(store->reset_state()->completed); EXPECT_NE(store->current()->version.config_epoch, original.config_epoch); }
    }
}
INSTANTIATE_TEST_SUITE_P(ResetBoundaries, ResetFaultTest, ::testing::Values(
    ResetBoundary{"IntentWriteBefore", "none", "write", "reset-state.json.", false},
    ResetBoundary{"IntentWriteAfter", "none", "write", "reset-state.json.", true},
    ResetBoundary{"IntentReplaceBefore", "none", "replace", "reset-state.json", false},
    ResetBoundary{"IntentReplaceAfter", "prepared", "replace", "reset-state.json", true},
    ResetBoundary{"IntentSync", "prepared", "sync", "", false},
    ResetBoundary{"FenceWrite", "prepared", "write", "store.json.", false},
    ResetBoundary{"FenceReplaceBefore", "prepared", "replace", "store.json", false},
    ResetBoundary{"FenceReplaceAfter", "prepared", "replace", "store.json", true},
    ResetBoundary{"FencePhaseWrite", "prepared", "write", "reset-state.json.", false},
    ResetBoundary{"PurgeReceiptWrite", "purging", "write", "reset-state.json.", false},
    ResetBoundary{"BindingBefore", "purging", "replace", "bindings/local.json", false},
    ResetBoundary{"BindingAfter", "purging", "replace", "bindings/local.json", true},
    ResetBoundary{"JournalBefore", "purging", "replace", "operations.json", false},
    ResetBoundary{"JournalAfter", "purging", "replace", "operations.json", true},
    ResetBoundary{"CleanupUnlinkBefore", "factory_bound", "unlink", "generations/", false},
    ResetBoundary{"CleanupUnlinkAfter", "factory_bound", "unlink", "generations/", true},
    ResetBoundary{"CleanupDirectoryAfter", "factory_bound", "rmdir", "generations/", true},
    ResetBoundary{"CompleteWrite", "cleaning", "write", "reset-state.json.", false},
    ResetBoundary{"CompleteBefore", "cleaning", "replace", "reset-state.json", false},
    ResetBoundary{"CompleteAfter", "completed", "replace", "reset-state.json", true},
    ResetBoundary{"CompleteSync", "completed", "sync", "", false}),
    [](const auto& p) { return p.param.name; });
}  // namespace
