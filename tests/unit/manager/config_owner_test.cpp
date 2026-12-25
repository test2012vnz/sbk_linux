#include "owner_fixture.hpp"
#include <gtest/gtest.h>
#include <future>
#include <vector>

namespace {
using namespace owner_test;
class OwnerTest : public testing::Test, public Harness {};
TEST_F(OwnerTest, ActualInventoryUsesWorkerAndKeepsLegacyCatalogMetadataOnly) {
    ready(); const auto before = version(); const auto revision = status().revision; const auto mutations = faults->mutations;
    auto read = request(OwnerAction::inspect_storage, 660); read.storage_inventory = true;
    const auto result = call(read); ASSERT_EQ(result.outcome, OwnerOutcome::loaded); ASSERT_TRUE(result.catalog); ASSERT_TRUE(result.catalog->inventory);
    EXPECT_EQ(result.catalog->inventory->generation_count, 1U); EXPECT_EQ(result.catalog->metadata.version, before);
    EXPECT_EQ(status().revision, revision); EXPECT_EQ(faults->mutations, mutations);
    const auto legacy = call(request(OwnerAction::inspect_storage, 661)); ASSERT_TRUE(legacy.catalog); EXPECT_FALSE(legacy.catalog->inventory);
    read.action = OwnerAction::read_view; EXPECT_EQ(owner->submit(read).outcome, OwnerOutcome::invalid);
}
TEST_F(OwnerTest, ActualInventoryCannotReturnHealthyCachedMetadataAfterDiskLoss) {
    ready(); const auto before = version(); file_test::put(root / "generations" / before.generation_id / "site.json", "{}\n");
    auto read = request(OwnerAction::inspect_storage, 662); read.storage_inventory = true;
    const auto result = call(read); EXPECT_FALSE(result.catalog); EXPECT_EQ(status().readiness, ConfigReadiness::recovery_required);
}
TEST_F(OwnerTest, ActualAndLegacyCatalogSamplesShareTheSameEightCredits) {
    ready(); std::vector<std::shared_ptr<const ConfigCatalogSample>> held;
    for (unsigned n = 0; n < 8; ++n) {
        auto read = request(OwnerAction::inspect_storage, 670 + n); read.storage_inventory = (n % 2 == 0);
        auto captured = call(read); ASSERT_TRUE(captured.catalog); held.push_back(std::move(captured.catalog));
    }
    auto read = request(OwnerAction::inspect_storage, 678); read.storage_inventory = true;
    EXPECT_EQ(call(read).outcome, OwnerOutcome::busy); held.clear(); EXPECT_TRUE(call(read).catalog);
}
TEST_F(OwnerTest, CatalogCaptureHasWorkerProgressAndDoesNotPublishOrMutateConfig) {
    ready(); const auto current = version(); const auto revision = status().revision; const auto begin = Clock::now();
    auto first = call(request(OwnerAction::inspect_storage, 620));
    ASSERT_EQ(first.outcome, OwnerOutcome::loaded); ASSERT_TRUE(first.catalog);
    EXPECT_EQ(first.catalog->instance, status().instance); EXPECT_EQ(first.catalog->metadata.version, current);
    EXPECT_GE(first.catalog->sampled_at, begin); EXPECT_LE(first.catalog->sampled_at, Clock::now());
    EXPECT_EQ(first.catalog->metadata.documents.size(), 2U); EXPECT_EQ(status().revision, revision); EXPECT_EQ(version(), current);
    auto second = call(request(OwnerAction::inspect_storage, 621)); ASSERT_TRUE(second.catalog);
    EXPECT_GT(second.catalog->sequence, first.catalog->sequence); EXPECT_GE(second.catalog->sampled_at, first.catalog->sampled_at);
    stop(); EXPECT_EQ(first.catalog->metadata.version, current);
    start(); auto restarted = call(request(OwnerAction::inspect_storage, 622)); ASSERT_TRUE(restarted.catalog);
    EXPECT_NE(restarted.catalog->instance, first.catalog->instance); EXPECT_EQ(restarted.catalog->metadata.version, current);
}
TEST_F(OwnerTest, CatalogCaptureChecksPermissionCasAndExpiry) {
    ready(); auto denied = owner->submit(request(OwnerAction::inspect_storage, 623, factory())); EXPECT_EQ(denied.outcome, OwnerOutcome::denied);
    auto stale = version(); ++stale.revision;
    auto read = request(OwnerAction::inspect_storage, 624); read.expected = &stale;
    auto conflict = call(read); EXPECT_EQ(conflict.outcome, OwnerOutcome::conflict); EXPECT_FALSE(conflict.catalog);
    read = request(OwnerAction::inspect_storage, 625); read.deadline = Clock::now() - 1ms;
    auto expired = call(read); EXPECT_EQ(expired.outcome, OwnerOutcome::cancelled); EXPECT_FALSE(expired.catalog);
}
TEST_F(OwnerTest, CatalogDistinguishesGenerationAndStoreFormatsAfterUpgrade) {
    auto candidate = validated_candidate();
    { storage::FileConfigStore old(file_test::files(root)); ASSERT_EQ(old.initialize("local", file_test::identifier(1), file_test::identifier(2), candidate, file_test::identifier(3)).outcome, storage::StoreOutcome::saved); }
    start(); const auto original = version();
    auto unavailable = call(request(OwnerAction::inspect_storage, 626)); EXPECT_EQ(unavailable.outcome, OwnerOutcome::unavailable); EXPECT_FALSE(unavailable.catalog);
    auto upgrade = request(OwnerAction::upgrade_metadata, 627); upgrade.expected = &original;
    ASSERT_EQ(call(upgrade).outcome, OwnerOutcome::saved);
    auto captured = call(request(OwnerAction::inspect_storage, 628)); ASSERT_TRUE(captured.catalog);
    EXPECT_EQ(captured.catalog->metadata.version, original); EXPECT_EQ(captured.catalog->metadata.generation_metadata_format, 1U);
    EXPECT_EQ(captured.catalog->metadata.store_metadata_format, 2U);
}
TEST_F(OwnerTest, RetainedCatalogSamplesHaveIndependentBoundedCredits) {
    ready(); std::vector<std::shared_ptr<const ConfigCatalogSample>> held;
    for (unsigned n = 0; n < 8; ++n) {
        auto result = call(request(OwnerAction::inspect_storage, 630 + n)); ASSERT_TRUE(result.catalog); held.push_back(std::move(result.catalog));
    }
    auto blocked = call(request(OwnerAction::inspect_storage, 640)); EXPECT_EQ(blocked.outcome, OwnerOutcome::busy); EXPECT_FALSE(blocked.catalog);
    held.erase(held.begin()); EXPECT_TRUE(call(request(OwnerAction::inspect_storage, 641)).catalog);
    stop(); held.clear(); // No destructor reaches into the stopped owner.
}
TEST_F(OwnerTest, StalledWorkerCannotReturnCachedCatalogOrRenewExpiredRead) {
    ready(); const auto current = version(); Gate gate; BoundaryStop cleanup{*this, gate};
    faults->observe = [&](auto method, auto, bool after) { if (method == "write" && !after) { gate.block(); } };
    auto saved = save_async("blocked writer", current, 650); gate.wait();
    auto read = request(OwnerAction::inspect_storage, 651); read.deadline = Clock::now() + 50ms;
    auto pending = owner->submit(read); ASSERT_EQ(pending.outcome, OwnerOutcome::accepted);
    EXPECT_FALSE(pending.handle.wait_until(Clock::now() + 75ms));
    gate.release(); EXPECT_EQ(wait(std::move(saved)).outcome, OwnerOutcome::saved);
    const auto expired = wait(std::move(pending)); EXPECT_EQ(expired.outcome, OwnerOutcome::cancelled); EXPECT_FALSE(expired.catalog);
}
TEST_F(OwnerTest, LateFinalAuthorizationCannotReturnPostDeadlineCatalog) {
    ready(); Gate gate; BoundaryStop cleanup{*this, gate}; std::atomic<unsigned> checks{};
    authority->observe = [&](const AuthorizationScope& scope) { if (scope.action == OwnerAction::inspect_storage && ++checks == 3) { gate.block(); } };
    auto read = request(OwnerAction::inspect_storage, 652); read.deadline = Clock::now() + 200ms;
    auto pending = owner->submit(read); ASSERT_EQ(pending.outcome, OwnerOutcome::accepted); gate.wait();
    EXPECT_FALSE(pending.handle.wait_until(Clock::now() + 250ms)); gate.release();
    auto result = wait(std::move(pending)); EXPECT_EQ(result.outcome, OwnerOutcome::cancelled); EXPECT_FALSE(result.catalog);
}
TEST_F(OwnerTest, NetworkV2SaveRequiresGateAndReopensWithoutDowngrading) {
    allow_network_v2_lab = true;
    ready();
    sessions();
    const auto original = version();
    const auto v1 = network;
    const auto fixtures = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/site";
    network = Json::parse(file_test::get(fixtures / "network-v2-2eth.json"));
    EXPECT_EQ(wait(save_async("v2 denied", original, 600)).outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(version(), original);
    authority->network_v2_compatible.store(true);
    const auto saved = wait(save_async("v2 saved", original, 601));
    ASSERT_EQ(saved.outcome, OwnerOutcome::saved);
    ASSERT_TRUE(saved.version);
    EXPECT_EQ(saved.version->revision, original.revision + 1);
    EXPECT_EQ(wait(save_async("stale", original, 602)).outcome, OwnerOutcome::conflict);
    EXPECT_EQ(apply_start().outcome, OwnerOutcome::unavailable);
    EXPECT_FALSE(owner->take_apply(peer(Participant::network), {Participant::network, id(51)}));
    const auto v2 = network;
    network = v1;
    EXPECT_EQ(wait(save_async("downgrade", *saved.version, 603)).outcome, OwnerOutcome::conflict);
    network = v2;
    network["firewall"]["protected_destinations"].erase(1);
    EXPECT_EQ(wait(save_async("reduced guard", *saved.version, 604)).outcome, OwnerOutcome::conflict);
    stop();
    allow_network_v2_lab = false;
    start();
    EXPECT_EQ(status().readiness, ConfigReadiness::unsupported);
    EXPECT_FALSE(view().lease.view().authoritative());
    stop();
    allow_network_v2_lab = true;
    start();
    EXPECT_EQ(version(), *saved.version);
    const auto reopened = view();
    ASSERT_TRUE(reopened.lease.view().network()->policy_v2);
    EXPECT_EQ(reopened.lease.view().network()->policy_v2->protected_destinations.size(), 2U);
    EXPECT_EQ(reopened.lease.view().status().apply_phase, ApplyPhase::unknown);
    auto audit = request(OwnerAction::query_operation, 601);
    const auto operation = call(audit);
    ASSERT_TRUE(operation.change_context);
    EXPECT_EQ(operation.version, saved.version);
}
TEST_F(OwnerTest, ProvisionSaveTypedViewAndReopenPreserveVersion) {
    ready(); const auto initial = version();
    auto before = view(); ASSERT_TRUE(before.lease.view().authoritative());
    EXPECT_EQ(before.lease.view().metadata_format(), 2U);
    EXPECT_EQ(before.lease.view().status().apply_phase, ApplyPhase::pending);
    const auto result = wait(save_async("beta", initial, 4)); ASSERT_EQ(result.outcome, OwnerOutcome::saved);
    EXPECT_EQ(result.version->revision, 2U);
    EXPECT_EQ(before.lease.view().site()->display_name, "Gateway lab");
    stop(); start(); auto current = view(); ASSERT_TRUE(current.lease);
    EXPECT_EQ(current.lease.view().version()->revision, 2U); EXPECT_EQ(current.lease.view().site()->display_name, "beta");
    EXPECT_EQ(current.lease.view().status().apply_phase, ApplyPhase::unknown);
}
TEST_F(OwnerTest, SaveAndProvisionRetriesReturnHistoryWithoutRepublishingOldConfig) {
    ready(); const auto a = version();
    const auto b = wait(save_async("beta", a, 4)); ASSERT_EQ(b.outcome, OwnerOutcome::saved);
    ASSERT_EQ(wait(save_async("gamma", *b.version, 5)).outcome, OwnerOutcome::saved);
    const auto retry = wait(save_async("beta", a, 4));
    EXPECT_EQ(retry.outcome, OwnerOutcome::saved); EXPECT_EQ(retry.version, b.version);
    EXPECT_EQ(version().revision, 3U); EXPECT_EQ(view().lease.view().site()->display_name, "gamma");
    const auto original = provision(); EXPECT_EQ(original.outcome, OwnerOutcome::saved); EXPECT_EQ(original.version, a);
    EXPECT_EQ(version().revision, 3U);
    EXPECT_EQ(wait(save_async("wrong body", a, 4)).outcome, OwnerOutcome::conflict);
    EXPECT_EQ(wait(save_async("beta", a, 4, operator_two())).outcome, OwnerOutcome::conflict);
}
TEST_F(OwnerTest, OptionalStoragePolicyPersistsAndLegacySaveCannotDropIt) {
    using config::StorageVolume;
    ready();
    const auto legacy = view();
    ASSERT_TRUE(legacy.lease.view().storage());
    EXPECT_EQ(legacy.lease.view().storage()->outbox, StorageVolume::sd_data);
    const auto old_version = version();

    const auto a = site.dump();
    const auto b = network.dump();
    const auto save_policy = [&](std::string_view bytes, unsigned operation, const storage::ConfigVersion& expected) {
        const std::array docs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b},
            config::SiteConfigInput{"storage.json", bytes}};
        auto r = request(OwnerAction::save, operation);
        r.expected = &expected;
        r.documents = docs;
        return call(r);
    };
    EXPECT_EQ(save_policy("", 4, old_version).outcome, OwnerOutcome::invalid);
    constexpr auto policy = R"({"schema_version":1,"stores":{"history":{"volume":"emmc_userdata"}}})";
    const auto result = save_policy(policy, 5, old_version);
    ASSERT_EQ(result.outcome, OwnerOutcome::saved);
    EXPECT_EQ(wait(save_async("beta", *result.version, 6)).outcome, OwnerOutcome::conflict);
    EXPECT_EQ(save_policy(policy, 5, old_version).version, result.version);
    EXPECT_EQ(provision().version, old_version);
    stop();
    start();
    const auto current = view();
    ASSERT_TRUE(current.lease);
    ASSERT_TRUE(current.lease.view().storage());
    ASSERT_TRUE(current.lease.view().version());
    EXPECT_EQ(*current.lease.view().version(), *result.version);
    EXPECT_EQ(current.lease.view().storage()->history, StorageVolume::emmc_userdata);
    EXPECT_EQ(current.lease.view().storage()->outbox, StorageVolume::sd_data);
    EXPECT_EQ(current.lease.view().storage()->journal, StorageVolume::emmc_userdata);
    EXPECT_EQ(current.lease.view().documents().size(), 3U);
    EXPECT_EQ(legacy.lease.view().storage()->history, StorageVolume::sd_data);
}
TEST_F(OwnerTest, ConcurrentCasAllowsOnlyOneSave) {
    ready(); const auto v = version();
    auto first = std::async(std::launch::async, [&] { return save_async("one", v, 4); });
    auto second = std::async(std::launch::async, [&] { return save_async("two", v, 5); });
    const auto a = wait(first.get()); const auto b = wait(second.get());
    EXPECT_TRUE((a.outcome == OwnerOutcome::saved && b.outcome == OwnerOutcome::conflict) || (b.outcome == OwnerOutcome::saved && a.outcome == OwnerOutcome::conflict));
    EXPECT_EQ(version().revision, 2U);
}
TEST_F(OwnerTest, NoChangeDoesNotRewriteAndAssociationCannotBeRebound) {
    ready(); const auto v = version();
    EXPECT_EQ(wait(save_async("Gateway lab", v, 4)).outcome, OwnerOutcome::no_change);
    auto bind = [&](std::optional<std::string> association, unsigned operation) {
        auto desired = site; desired["site_id"] = association ? Json(*association) : Json(nullptr);
        const auto a = desired.dump(); const auto b = network.dump(); const auto expected = version();
        const std::array docs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
        auto r = request(OwnerAction::save, operation); r.expected = &expected; r.documents = docs; return call(r);
    };
    ASSERT_EQ(bind("Site-A", 5).outcome, OwnerOutcome::saved);
    EXPECT_EQ(bind("Site-B", 6).outcome, OwnerOutcome::conflict);
    EXPECT_EQ(bind({}, 7).outcome, OwnerOutcome::conflict);
    EXPECT_EQ(version().revision, 2U);
}
TEST_F(OwnerTest, DefaultDenyAndQueryAuditScopeDoNotLeakOtherActor) {
    ready(); const auto v = version();
    const auto denied = save_async("denied", v, 4, AuthContext{id(999)});
    EXPECT_EQ(denied.outcome, OwnerOutcome::denied);
    ASSERT_EQ(wait(save_async("beta", v, 5)).outcome, OwnerOutcome::saved);
    auto own = request(OwnerAction::query_operation, 5); EXPECT_EQ(call(own).outcome, OwnerOutcome::saved);
    own.auth = operator_two(); EXPECT_EQ(call(own).outcome, OwnerOutcome::denied);
    own.operation_id = id(999); EXPECT_EQ(call(own).outcome, OwnerOutcome::operation_unknown);
    for (unsigned i = 0; i < 20; ++i) { EXPECT_EQ(owner->acquire_view(AuthContext{id(999)}).outcome, OwnerOutcome::denied); }
    settle_completions(0); EXPECT_EQ(owner->diagnostics().completion_objects, 0U); EXPECT_EQ(owner->diagnostics().view_leases, 0U);
}
TEST_F(OwnerTest, ExplicitCompatibilityGateBlocksProvisionAndUpgrade) {
    start(); authority->compatible.store(false);
    EXPECT_EQ(provision().outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(status().readiness, ConfigReadiness::uninitialized);
    authority->compatible.store(true); ASSERT_EQ(provision().outcome, OwnerOutcome::saved);
    EXPECT_EQ(provision(4).outcome, OwnerOutcome::unavailable);
}
TEST_F(OwnerTest, LegacyStoreRequiresExplicitAuthorizedMetadataUpgrade) {
    config::SiteConfigLoader loader;
    const auto a = site.dump(); const auto b = network.dump();
    const std::array inputs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
    const auto valid = loader.load(inputs, hardware); ASSERT_TRUE(valid.valid());
    storage::FileConfigCandidate c{hardware->sha256(), {}};
    for (const auto& d : valid.bundle->documents()) { c.files.push_back({d.name, d.schema_id, d.schema_version, d.bytes}); }
    { storage::FileConfigStore old(file_test::files(root)); ASSERT_EQ(old.initialize("local", file_test::identifier(1), file_test::identifier(2), c, file_test::identifier(3)).outcome, storage::StoreOutcome::saved); }
    start(); EXPECT_EQ(status().readiness, ConfigReadiness::metadata_upgrade_required);
    const auto v = version(); EXPECT_EQ(wait(save_async("blocked", v, 4)).outcome, OwnerOutcome::unsupported);
    auto upgrade = request(OwnerAction::upgrade_metadata, 8); upgrade.expected = &v;
    authority->compatible.store(false); EXPECT_EQ(call(upgrade).outcome, OwnerOutcome::unavailable);
    authority->compatible.store(true); EXPECT_EQ(call(upgrade).outcome, OwnerOutcome::saved);
    EXPECT_EQ(version(), v); EXPECT_EQ(status().readiness, ConfigReadiness::ready);
    EXPECT_EQ(wait(save_async("allowed", v, 4)).outcome, OwnerOutcome::saved);
}
TEST_F(OwnerTest, CorruptionAndUnsupportedSchemaNeverTriggerDefaults) {
    file_test::put(root / "unknown", "keep"); start();
    EXPECT_EQ(status().readiness, ConfigReadiness::recovery_required);
    EXPECT_EQ(provision().outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(file_test::get(root / "unknown"), "keep");
}
TEST_F(OwnerTest, FutureStoreFormatReportsUnsupportedWithoutProvisioning) {
    ready(); stop();
    const auto path = root / "store.json";
    auto control = Json::parse(file_test::get(path));
    control["format_version"] = 4;
    file_test::put(path, control.dump());
    start();
    EXPECT_EQ(status().readiness, ConfigReadiness::unsupported);
    EXPECT_EQ(provision().outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(file_test::get(path), control.dump());
}
TEST_F(OwnerTest, RetainedCompletionObjectsBoundNewRequestsAcrossOwnerRestart) {
    ready(); std::vector<OperationHandle> handles; handles.reserve(16);
    for (unsigned i = 0; i < 16; ++i) {
        auto r = request(OwnerAction::query_operation, 100 + i);
        auto s = owner->submit(r); ASSERT_EQ(s.outcome, OwnerOutcome::accepted);
        ASSERT_TRUE(s.handle.wait_until(Clock::now() + 3s)); handles.push_back(std::move(s.handle));
    }
    EXPECT_EQ(owner->diagnostics().completion_objects, 16U);
    EXPECT_EQ(owner->submit(request(OwnerAction::query_operation, 200)).outcome, OwnerOutcome::busy);
    stop(); start(); EXPECT_EQ(owner->submit(request(OwnerAction::query_operation, 200)).outcome, OwnerOutcome::busy);
    handles.pop_back(); settle_completions(15); EXPECT_EQ(call(request(OwnerAction::query_operation, 200)).outcome, OwnerOutcome::operation_unknown);
    EXPECT_EQ(handles.front().result()->outcome, OwnerOutcome::operation_unknown);
}
TEST_F(OwnerTest, ViewLeasesStayAliveAndConsumeSharedBudgetAcrossRestart) {
    ready(); std::vector<ViewLease> views; views.reserve(8);
    for (unsigned i = 0; i < 8; ++i) { auto acquired = view(); ASSERT_TRUE(acquired.lease); views.push_back(std::move(acquired.lease)); }
    const auto old = views.front().view().status().instance;
    EXPECT_EQ(view().outcome, OwnerOutcome::busy);
    stop(); start(); EXPECT_EQ(view().outcome, OwnerOutcome::busy);
    EXPECT_EQ(views.front().view().site()->display_name, "Gateway lab");
    views.pop_back(); const auto current = view(); ASSERT_TRUE(current.lease);
    EXPECT_NE(current.lease.view().status().instance, old);
}
TEST_F(OwnerTest, StopBeforeStartIsOneShotAndDoesNotCreateWorker) {
    make_owner(); owner->request_stop(); EXPECT_TRUE(owner->wait_stopped(Clock::now() + 10ms));
    EXPECT_EQ(owner->diagnostics().lifecycle, OwnerLifecycle::stopped); EXPECT_EQ(owner->start(), OwnerOutcome::invalid);
}
TEST_F(OwnerTest, QueueBoundsRevokedPermissionAndStopAreIndependentOfSlowIo) {
    Gate gate; std::atomic<bool> armed{};
    BoundaryStop cleanup{*this, gate};
    faults->observe = [&](auto method, auto path, bool after) {
        if (armed.load() && !after && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) { gate.block(); }
    };
    ready(); const auto v = version(); armed.store(true);
    auto first = save_async("one", v, 4); ASSERT_EQ(first.outcome, OwnerOutcome::accepted); gate.wait();
    std::vector<Submission> pending;
    for (unsigned i = 0; i < 4; ++i) { pending.push_back(save_async("queued", v, 10+i)); EXPECT_EQ(pending.back().outcome, OwnerOutcome::accepted); }
    EXPECT_EQ(save_async("excess", v, 20).outcome, OwnerOutcome::busy);
    EXPECT_LE(owner->diagnostics().candidate_bytes, 512U*1024U);
    authority->allow_save.store(false); armed.store(false); gate.release();
    EXPECT_EQ(wait(std::move(first)).outcome, OwnerOutcome::saved);
    for (auto& s : pending) { EXPECT_EQ(wait(std::move(s)).outcome, OwnerOutcome::denied); }
}
TEST_F(OwnerTest, StopWaitsForProducerReservationWithoutHoldingStateLock) {
    Gate gate; std::atomic<bool> armed{};
    BoundaryStop cleanup{*this, gate};
    authority->observe = [&](const auto& scope) { if (armed.load() && scope.action == OwnerAction::save && scope.evidence.empty()) { gate.block(); } };
    ready(); const auto v = version(); armed.store(true);
    auto producer = std::async(std::launch::async, [&] { return save_async("late", v, 4); }); gate.wait();
    owner->request_stop(); EXPECT_FALSE(owner->wait_stopped(Clock::now() + 20ms));
    gate.release(); EXPECT_EQ(producer.get().outcome, OwnerOutcome::unavailable);
    EXPECT_TRUE(owner->wait_stopped(Clock::now() + 3s)); EXPECT_EQ(owner->diagnostics().candidate_bytes, 0U);
}
TEST_F(OwnerTest, SavedJournalFailureRemainsSavedWhenStopArrivesAtSameBoundary) {
    Gate gate; std::atomic<bool> armed{}; unsigned journals = 0;
    BoundaryStop cleanup{*this, gate};
    faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (armed.load() && !after && method == "replace" && path == "operations.json" && ++journals == 2) { gate.block(); return platform::FileError::io; } return {};
    };
    ready(); const auto v = version(); armed.store(true);
    auto submitted = save_async("committed", v, 4); gate.wait();
    owner->request_stop(); EXPECT_FALSE(owner->wait_stopped(Clock::now() + 20ms)); gate.release();
    const auto saved = wait(std::move(submitted)); EXPECT_EQ(saved.outcome, OwnerOutcome::saved); EXPECT_EQ(saved.file_error, platform::FileError::io);
    EXPECT_TRUE(owner->wait_stopped(Clock::now() + 3s)); EXPECT_EQ(owner->diagnostics().primary_error, OwnerOutcome::unavailable);
    armed.store(false); stop(); start(); EXPECT_EQ(view().lease.view().site()->display_name, "committed");
}
TEST_F(OwnerTest, ExpiredAdmissionDoesNotWriteAndFailingIdentityDoesNotPublishDefaultId) {
    ready(); const auto before = version(); auto r = request(OwnerAction::reconcile, 8); r.deadline = Clock::now() - 1ms;
    EXPECT_EQ(call(r).outcome, OwnerOutcome::cancelled); EXPECT_EQ(version(), before);
    stop();
    class MissingIds final : public OwnerIdentitySource { public: std::optional<OwnerId> next() override { return {}; } };
    auto store = std::make_unique<storage::FileConfigStore>(file_test::files(root));
    owner = std::make_unique<ConfigOwner>(std::move(store), hardware, authority, resources, OwnerOptions{}, std::make_unique<MissingIds>());
    EXPECT_EQ(owner->start(), OwnerOutcome::accepted); EXPECT_TRUE(owner->wait_stopped(Clock::now() + 3s));
    EXPECT_EQ(owner->diagnostics().lifecycle, OwnerLifecycle::failed); EXPECT_FALSE(view().lease);
}
TEST_F(OwnerTest, ProductionAuthorityHasNoImplicitAllowAll) {
    auto store = std::make_unique<storage::FileConfigStore>(file_test::files(root));
    owner = std::make_unique<ConfigOwner>(std::move(store), hardware, std::make_shared<OwnerAuthority>(), resources);
    start();
    EXPECT_EQ(owner->acquire_view(admin()).outcome, OwnerOutcome::denied);
    EXPECT_EQ(owner->submit(request(OwnerAction::query_operation, 3)).outcome, OwnerOutcome::denied);
    EXPECT_FALSE(std::filesystem::exists(root / "store.json"));
}
TEST_F(OwnerTest, WorkerExceptionFailsClosedAndCompletesTheRequest) {
    std::atomic<bool> armed{}; OwnerStop cleanup{*this};
    authority->observe = [&](const auto& scope) { if (armed.load() && scope.action == OwnerAction::save && !scope.evidence.empty()) { throw std::runtime_error("private policy failure"); } };
    ready(); const auto v = version(); armed.store(true);
    EXPECT_EQ(wait(save_async("blocked", v, 4)).outcome, OwnerOutcome::internal_error);
    EXPECT_TRUE(owner->wait_stopped(Clock::now() + 3s));
    EXPECT_EQ(owner->diagnostics().lifecycle, OwnerLifecycle::failed);
    EXPECT_EQ(owner->diagnostics().primary_error, OwnerOutcome::internal_error);
}
TEST_F(OwnerTest, StartupIoFailureIsNotMaskedBySimultaneousStop) {
    ready(); stop(); Gate gate; std::atomic<bool> armed{true}; BoundaryStop cleanup{*this, gate};
    faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (armed.load() && !after && method == "read" && path == "store.json") { gate.block(); return platform::FileError::io; } return {};
    };
    make_owner(); ASSERT_EQ(owner->start(), OwnerOutcome::accepted); gate.wait();
    owner->request_stop(); EXPECT_FALSE(owner->wait_stopped(Clock::now() + 20ms)); gate.release();
    EXPECT_TRUE(owner->wait_stopped(Clock::now() + 3s)); EXPECT_EQ(owner->diagnostics().primary_error, OwnerOutcome::unavailable);
}
TEST_F(OwnerTest, StopCancelsQueuedMutationsEvenWhenQueueIsFull) {
    Gate gate; std::atomic<bool> armed{}; BoundaryStop cleanup{*this, gate};
    faults->observe = [&](auto method, auto path, bool after) {
        if (armed.load() && !after && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) { gate.block(); }
    };
    ready(); const auto v = version(); armed.store(true);
    auto first = save_async("one", v, 4); gate.wait();
    std::vector<Submission> queued;
    for (unsigned i = 0; i < 4; ++i) { queued.push_back(save_async("pending", v, 10+i)); ASSERT_EQ(queued.back().outcome, OwnerOutcome::accepted); }
    EXPECT_EQ(save_async("excess", v, 20).outcome, OwnerOutcome::busy);
    owner->request_stop(); armed.store(false); gate.release();
    EXPECT_EQ(wait(std::move(first)).outcome, OwnerOutcome::cancelled);
    for (auto& submission : queued) { EXPECT_EQ(wait(std::move(submission)).outcome, OwnerOutcome::cancelled); }
    EXPECT_TRUE(owner->wait_stopped(Clock::now() + 3s)); EXPECT_EQ(owner->diagnostics().candidate_bytes, 0U);
}
TEST_F(OwnerTest, ControlMailboxIsBoundedAndCannotStarvePendingMutation) {
    Gate gate; std::atomic<bool> armed{}; std::mutex log_mutex; std::vector<OwnerAction> order; BoundaryStop cleanup{*this, gate};
    authority->observe = [&](const auto& scope) {
        if (armed.load() && !scope.evidence.empty() && (scope.action == OwnerAction::query_operation || scope.action == OwnerAction::reconcile)) {
            std::lock_guard lock(log_mutex); order.push_back(scope.action);
        }
    };
    faults->observe = [&](auto method, auto path, bool after) {
        if (armed.load() && !after && method == "write" && path.starts_with("staging/") && path.ends_with("site.json")) { gate.block(); }
    };
    ready(); const auto v = version(); armed.store(true);
    auto first = save_async("first", v, 4); gate.wait();
    std::vector<Submission> controls;
    for (unsigned i = 0; i < 8; ++i) { controls.push_back(owner->submit(request(OwnerAction::query_operation, 200+i))); ASSERT_EQ(controls.back().outcome, OwnerOutcome::accepted); }
    EXPECT_EQ(owner->submit(request(OwnerAction::query_operation, 210)).outcome, OwnerOutcome::busy);
    auto reconcile = owner->submit(request(OwnerAction::reconcile, 220)); ASSERT_EQ(reconcile.outcome, OwnerOutcome::accepted);
    gate.release(); EXPECT_EQ(wait(std::move(first)).outcome, OwnerOutcome::saved);
    EXPECT_EQ(wait(std::move(reconcile)).outcome, OwnerOutcome::loaded);
    for (auto& submission : controls) { EXPECT_EQ(wait(std::move(submission)).outcome, OwnerOutcome::operation_unknown); }
    std::lock_guard lock(log_mutex); ASSERT_EQ(order.size(), 9U); EXPECT_EQ(order[4], OwnerAction::reconcile);
}
TEST_F(OwnerTest, BootstrapRejectsHardwareProfileMismatch) {
    config::SiteConfigLoader loader; const auto a = site.dump(); const auto b = network.dump();
    const std::array inputs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
    const auto valid = loader.load(inputs, hardware); ASSERT_TRUE(valid.valid());
    storage::FileConfigCandidate c{std::string(64, 'a'), {}};
    for (const auto& d : valid.bundle->documents()) { c.files.push_back({d.name, d.schema_id, d.schema_version, d.bytes}); }
    { storage::FileConfigStore store(file_test::files(root)); ASSERT_EQ(store.initialize_audited("local", file_test::identifier(1), file_test::identifier(2), c, file_test::identifier(3), {file_test::identifier(10), storage::ChangeSource::local_cli, file_test::identifier(11)}).outcome, storage::StoreOutcome::saved); }
    start(); EXPECT_EQ(status().readiness, ConfigReadiness::profile_mismatch); EXPECT_FALSE(view().lease.view().authoritative());
    EXPECT_EQ(wait(save_async("wrong", version(), 4)).outcome, OwnerOutcome::unavailable);
}
TEST_F(OwnerTest, BusinessLabelsAndFuturePayloadStayBlockedWithoutLosingAuditQueries) {
    for (const bool wrong_label : {true, false}) {
        Harness lab; auto c = lab.validated_candidate();
        if (wrong_label) { c.files[0].schema_id = "lab.network"; }
        else { auto payload = Json::parse(c.files[0].bytes); payload["schema_version"] = 2; c.files[0].bytes = payload.dump(); }
        { storage::FileConfigStore store(file_test::files(lab.root)); ASSERT_EQ(store.initialize_audited("local", file_test::identifier(1), file_test::identifier(2), c,
            file_test::identifier(3), {file_test::identifier(10), storage::ChangeSource::local_cli, file_test::identifier(11)}).outcome, storage::StoreOutcome::saved); }
        lab.start(); EXPECT_EQ(lab.status().readiness, ConfigReadiness::unsupported); EXPECT_FALSE(lab.view().lease.view().authoritative());
        EXPECT_EQ(lab.call(lab.request(OwnerAction::reconcile, 4)).outcome, OwnerOutcome::unsupported);
        const auto query = lab.call(lab.request(OwnerAction::query_operation, 3));
        EXPECT_EQ(query.outcome, OwnerOutcome::saved); EXPECT_EQ(query.readiness, ConfigReadiness::unsupported);
    }
}
TEST_F(OwnerTest, SharedResourcePoolAllowsOnlyOneAttachedOwner) {
    ready(); file_test::TempRoot other_root;
    ConfigOwner other(std::make_unique<storage::FileConfigStore>(file_test::files(other_root.path)), hardware, authority, resources);
    EXPECT_EQ(other.start(), OwnerOutcome::busy);
    owner->request_stop(); ASSERT_TRUE(owner->wait_stopped(Clock::now() + 3s));
    EXPECT_EQ(other.start(), OwnerOutcome::accepted); other.request_stop(); EXPECT_TRUE(other.wait_stopped(Clock::now() + 3s));
}
}
