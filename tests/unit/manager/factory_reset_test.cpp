#include "manager/reset_fixture.hpp"
#include "factory_reset_state.hpp"
#include <gtest/gtest.h>

namespace {
using namespace reset_test;
class ResetOwnerTest : public ::testing::Test {
protected:
    file_test::TempRoot area;
    Harness h{config_directory(area.path)};
    std::filesystem::path site_file = area.path / "site-state.json";
    std::filesystem::path factory_file = area.path / "factory-identity.json";
    std::shared_ptr<LabResetEnvironment> env = std::make_shared<LabResetEnvironment>(h, site_file);
    void SetUp() override {
        file_test::put(site_file, "site data"); file_test::put(factory_file, "factory identity");
        h.reset_environment = env; h.ready();
    }
    OwnerResult reset(unsigned operation = 400, Clock::time_point deadline = {}) {
        const auto v = h.version(); return h.wait(h.owner->factory_reset(request(v, operation, deadline)));
    }
};
TEST_F(ResetOwnerTest, CompletedResetPreservesFactorySentinelAndReturnsUncommissionedWithUnknownApply) {
    const auto old = h.version(); auto retained = h.view();
    const auto result = reset(); ASSERT_EQ(result.outcome, OwnerOutcome::reset_completed);
    ASSERT_TRUE(result.version); EXPECT_NE(result.version->config_epoch, old.config_epoch); EXPECT_EQ(result.version->revision, 1U);
    auto view = h.view(); ASSERT_TRUE(view.lease); ASSERT_TRUE(view.lease.view().authoritative());
    EXPECT_FALSE(view.lease.view().site()->site_id); EXPECT_EQ(view.lease.view().metadata_format(), 3U);
    EXPECT_FALSE(view.lease.view().confirmed_version()); EXPECT_EQ(view.lease.view().status().apply_phase, ApplyPhase::unknown);
    EXPECT_EQ(view.lease.view().status().reset.phase, ResetRunPhase::completed);
    EXPECT_FALSE(std::filesystem::exists(site_file)); EXPECT_EQ(file_test::get(factory_file), "factory identity");
    EXPECT_EQ(*retained.lease.view().version(), old); EXPECT_EQ(env->safety->disposition.load(), ResetDisposition::completed);
    EXPECT_TRUE(env->safety->quiesced.load());
}
TEST_F(ResetOwnerTest, HistoricalRetryKeepsNewCommissioningAndDoesNotPurgeAgain) {
    const auto old = h.version(); const auto r = request(old);
    ASSERT_EQ(h.wait(h.owner->factory_reset(r)).outcome, OwnerOutcome::reset_completed);
    ASSERT_EQ(h.wait(h.save_async("new commissioning", h.version(), 500)).outcome, OwnerOutcome::saved);
    const auto current = h.version(); file_test::put(site_file, "new site");
    const auto purges = env->site_state->purges.load();
    const auto retried = h.wait(h.owner->factory_reset(r)); EXPECT_EQ(retried.outcome, OwnerOutcome::reset_completed);
    EXPECT_EQ(h.version(), current); EXPECT_EQ(file_test::get(site_file), "new site"); EXPECT_EQ(env->site_state->purges.load(), purges);
    auto changed = r; changed.trace_id = id(991);
    EXPECT_EQ(h.wait(h.owner->factory_reset(changed)).outcome, OwnerOutcome::conflict);
}
TEST_F(ResetOwnerTest, CatalogRemainsAvailableAfterFactoryResetAndStoreReopen) {
    ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed);
    for (unsigned pass = 0; pass < 2; ++pass) {
        const auto result = h.call(h.request(OwnerAction::inspect_storage, 990 + pass));
        ASSERT_EQ(result.outcome, OwnerOutcome::loaded); ASSERT_TRUE(result.catalog);
        EXPECT_EQ(result.catalog->metadata.store_metadata_format, 3U);
        EXPECT_EQ(result.catalog->metadata.generation_metadata_format, 2U);
        EXPECT_EQ(result.catalog->metadata.version, h.version());
        h.stop(); h.start();
    }
}
TEST_F(ResetOwnerTest, NewResetTwiceRotatesEpochAndBootstrapDoesNotPurgeLaterData) {
    ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed); const auto first = h.version();
    file_test::put(site_file, "second site"); ASSERT_EQ(reset(401).outcome, OwnerOutcome::reset_completed);
    const auto second = h.version(); EXPECT_NE(first.config_epoch, second.config_epoch);
    file_test::put(site_file, "later commissioning"); h.stop(); h.start();
    EXPECT_EQ(h.version(), second); EXPECT_EQ(file_test::get(site_file), "later commissioning");
}
TEST_F(ResetOwnerTest, AuthorityAndReaderAdmissionRejectBeforeIntentAndReleaseBarrier) {
    const auto old = h.version(); env->readers.store(false);
    EXPECT_EQ(reset().outcome, OwnerOutcome::unavailable); EXPECT_EQ(h.version(), old);
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
    env->readers.store(true); h.authority->allow_reset.store(false);
    EXPECT_EQ(h.owner->factory_reset(request(old)).outcome, OwnerOutcome::denied);
    EXPECT_EQ(h.version(), old); EXPECT_TRUE(std::filesystem::exists(site_file));
    h.authority->allow_reset.store(true); ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed);
}
TEST_F(ResetOwnerTest, InvalidClassificationOrMissingOwnerCannotStartDestructiveWork) {
    const auto old = h.version(); env->catalog->namespaces.push_back({"site.secret", "missing_owner", ResetDataClass::site_reset});
    EXPECT_EQ(reset().outcome, OwnerOutcome::invalid); EXPECT_EQ(h.version(), old);
    EXPECT_TRUE(std::filesystem::exists(site_file)); EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
    env->catalog->namespaces.pop_back(); env->catalog->namespaces.front().classification = static_cast<ResetDataClass>(99);
    EXPECT_EQ(reset().outcome, OwnerOutcome::invalid); EXPECT_EQ(h.version(), old);
}
TEST_F(ResetOwnerTest, PendingQuiesceServesQueriesAndBlocksSavedOrApplyAdmission) {
    env->safety->stall_quiesce.store(true); const auto old = h.version();
    auto submission = h.owner->factory_reset(request(old, 400, Clock::now() + 250ms)); ASSERT_EQ(submission.outcome, OwnerOutcome::accepted);
    EXPECT_EQ(h.save_async("blocked", old, 700).outcome, OwnerOutcome::busy);
    auto query = h.request(OwnerAction::query_operation, 3); EXPECT_EQ(h.call(query).outcome, OwnerOutcome::saved);
    const auto result = h.wait(std::move(submission)); EXPECT_EQ(result.outcome, OwnerOutcome::cancelled);
    EXPECT_EQ(h.version(), old); EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
    EXPECT_EQ(env->safety->disposition.load(), ResetDisposition::aborted_before_intent);
}
TEST_F(ResetOwnerTest, DeadlineAfterIntentLeavesPendingAndNewOwnerResumesWithFreshSession) {
    env->site_state->stall_purge.store(true); const auto old = h.version();
    const auto result = h.wait(h.owner->factory_reset(request(old, 400, Clock::now() + 600ms)));
    ASSERT_EQ(result.outcome, OwnerOutcome::reset_pending); EXPECT_TRUE(std::filesystem::exists(h.root / "reset-state.json"));
    auto status = h.view(); ASSERT_TRUE(status.lease); EXPECT_FALSE(status.lease.view().authoritative()); status = {};
    h.stop(); env->site_state->stall_purge.store(false); env->site_state->replace_session(id(92)); env->safety->replace_session(id(93));
    h.start(); await_ready(h); EXPECT_NE(h.version().config_epoch, old.config_epoch); EXPECT_FALSE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, BadReceiptCannotAdvanceOrRefreshDeadline) {
    env->safety->bad_receipt.store(true); const auto old = h.version();
    const auto result = h.wait(h.owner->factory_reset(request(old, 400, Clock::now() + 200ms)));
    EXPECT_EQ(result.outcome, OwnerOutcome::cancelled); EXPECT_EQ(h.version(), old); EXPECT_TRUE(std::filesystem::exists(site_file));
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
}
TEST_F(ResetOwnerTest, SessionReplacementInvalidatesQuiesceProofBeforePurge) {
    std::atomic<bool> changed{};
    env->site_state->observe = [&](const ResetStepRequest& r) {
        if (r.step == ResetStep::purge && !changed.exchange(true)) { env->site_state->replace_session(id(94)); }
    };
    OwnerStop stop{h};
    ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed); EXPECT_TRUE(changed.load());
    EXPECT_GT(env->site_state->sequence.load(), 2U); EXPECT_FALSE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, StopAndIntentIoFaultKeepPendingOutcomeAndCanRecover) {
    bool fired = false;
    h.faults->fault = [&](std::string_view method, std::string_view path, bool after) -> std::optional<platform::FileError> {
        if (!fired && method == "replace" && path == "reset-state.json" && after) {
            fired = true; h.owner->request_stop(); return platform::FileError::io;
        }
        return {};
    };
    OwnerStop stop{h}; const auto result = reset(); ASSERT_TRUE(fired);
    EXPECT_EQ(result.outcome, OwnerOutcome::indeterminate);
    h.stop(); h.faults->fault = {}; h.start(); await_ready(h); EXPECT_FALSE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, MissingResetEnvironmentNeverFallsBackToLabAndGenericSubmitCannotReset) {
    auto wrong = h.request(OwnerAction::factory_reset, 400); const auto old = h.version(); wrong.expected = &old;
    EXPECT_EQ(h.owner->submit(wrong).outcome, OwnerOutcome::invalid);
    h.stop(); h.reset_environment.reset(); h.start();
    EXPECT_EQ(h.owner->factory_reset(request(old)).outcome, OwnerOutcome::unsupported);
    EXPECT_TRUE(std::filesystem::exists(site_file)); EXPECT_EQ(h.version(), old);
}
TEST_F(ResetOwnerTest, ResetQueryRequiresOriginalActorOrAuditAuthority) {
    ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed);
    auto query = h.request(OwnerAction::query_reset, 400, operator_two());
    EXPECT_EQ(h.call(query).outcome, OwnerOutcome::denied);
    query.auth = admin(); const auto result = h.call(query); EXPECT_EQ(result.outcome, OwnerOutcome::reset_completed);
    EXPECT_TRUE(result.change_context); EXPECT_TRUE(result.version);
}
TEST(ResetReceiptTest, IdentityStepSessionAndStrictSequenceAreRequired) {
    ResetStepRequest q{id(1), file_test::identifier(2), file_test::identifier(3), file_test::identifier(4), "runtime_safety", id(5), ResetStep::quiesce, id(7), id(8)};
    ResetStepReceipt r; static_cast<ResetStepRequest&>(r) = q; r.sequence = 1;
    EXPECT_TRUE(detail::valid_reset_receipt(q, r, 0)); EXPECT_FALSE(detail::valid_reset_receipt(q, r, 1));
    r.session = id(6); EXPECT_FALSE(detail::valid_reset_receipt(q, r, 0)); r.session = q.session;
    r.new_epoch = q.old_epoch; EXPECT_FALSE(detail::valid_reset_receipt(q, r, 0)); r.new_epoch = q.new_epoch;
    r.step = ResetStep::purge; EXPECT_FALSE(detail::valid_reset_receipt(q, r, 0)); r.step = q.step;
    r.attempt = id(9); EXPECT_FALSE(detail::valid_reset_receipt(q, r, 0)); r.attempt = q.attempt;
    r.manager_instance = id(9); EXPECT_FALSE(detail::valid_reset_receipt(q, r, 0)); r.manager_instance = q.manager_instance;
    r.sequence = UINT64_MAX; EXPECT_TRUE(detail::valid_reset_receipt(q, r, UINT64_MAX-1)); EXPECT_FALSE(detail::valid_reset_receipt(q, r, UINT64_MAX));
}
TEST_F(ResetOwnerTest, NamespacePrefixCannotHideBehindAnInterleavingName) {
    env->catalog->namespaces.push_back({"site", "site_state", ResetDataClass::site_reset});
    env->catalog->namespaces.push_back({"site-other", "site_state", ResetDataClass::site_reset});
    EXPECT_FALSE(detail::valid_reset_catalog(*env->catalog)); EXPECT_EQ(reset().outcome, OwnerOutcome::invalid);
    EXPECT_TRUE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, IdentityFailureBeforeIntentCannotPersistDefaultNonceOrBlockAdmission) {
    const auto old = h.version(); h.ids->store(0);
    EXPECT_EQ(reset().outcome, OwnerOutcome::internal_error); EXPECT_EQ(h.version(), old);
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
}
TEST_F(ResetOwnerTest, ExpiredMaintenanceLeaseAfterIntentKeepsFenceUntilTrustedRecovery) {
    std::atomic<bool> revoked{};
    env->site_state->observe = [&](const ResetStepRequest& r) {
        if (r.step == ResetStep::purge && !revoked.exchange(true)) { env->permit->live.store(false); }
    };
    OwnerStop stop{h}; const auto result = reset();
    EXPECT_EQ(result.outcome, OwnerOutcome::reset_pending); ASSERT_TRUE(revoked.load());
    auto v = h.view(); ASSERT_TRUE(v.lease); EXPECT_FALSE(v.lease.view().authoritative()); v = {};
    h.stop(); env->site_state->observe = {}; env->permit->live.store(true); h.start(); await_ready(h);
    EXPECT_FALSE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, InFlightSaveFinishesWhileQueuedWritesCancelAndResetRechecksCas) {
    const auto old = h.version(); Gate gate; std::atomic<bool> entered{}; BoundaryStop cleanup{h, gate};
    h.faults->observe = [&](std::string_view method, std::string_view path, bool after) {
        if (method == "write" && path.ends_with("site.json") && after && !entered.exchange(true)) { gate.block(); }
    };
    auto in_flight = h.save_async("in flight", old, 710); gate.wait();
    auto queued = h.save_async("queued", old, 711);
    auto resetting = h.owner->factory_reset(request(old)); ASSERT_EQ(resetting.outcome, OwnerOutcome::accepted);
    gate.release();
    EXPECT_EQ(h.wait(std::move(in_flight)).outcome, OwnerOutcome::saved);
    EXPECT_EQ(h.wait(std::move(queued)).outcome, OwnerOutcome::cancelled);
    EXPECT_EQ(h.wait(std::move(resetting)).outcome, OwnerOutcome::conflict);
    EXPECT_EQ(h.version().revision, old.revision + 1); EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
    EXPECT_TRUE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, Schema2SaveChecksTheResetFenceBeforePublishingBinding) {
    h.stop();
    h.allow_network_v2_lab = true;
    h.authority->network_v2_compatible.store(true);
    h.start();
    const auto fixtures = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/site";
    h.network = Json::parse(file_test::get(fixtures / "network-v2-2eth.json"));
    ASSERT_EQ(h.wait(h.save_async("schema 2 baseline", h.version(), 720)).outcome, OwnerOutcome::saved);
    const auto baseline = h.version();
    const auto binding_before = file_test::get(h.root / "bindings/local.json");
    Gate gate;
    std::atomic<bool> entered{};
    BoundaryStop cleanup{h, gate};
    h.faults->observe = [&](std::string_view method, std::string_view path, bool after) {
        if (method == "write" && path.starts_with("bindings/local.json.") && after && !entered.exchange(true)) { gate.block(); }
    };
    auto saving = h.save_async("candidate before reset", baseline, 721);
    ASSERT_EQ(saving.outcome, OwnerOutcome::accepted);
    gate.wait();
    auto resetting = h.owner->factory_reset(request(baseline));
    ASSERT_EQ(resetting.outcome, OwnerOutcome::accepted);
    gate.release();
    EXPECT_EQ(h.wait(std::move(saving)).outcome, OwnerOutcome::cancelled);
    EXPECT_EQ(h.wait(std::move(resetting)).outcome, OwnerOutcome::unsupported);
    EXPECT_EQ(h.version(), baseline);
    EXPECT_EQ(file_test::get(h.root / "bindings/local.json"), binding_before);
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
}
TEST_F(ResetOwnerTest, StopBeforeIntentCompletesResetHandleAndDoesNotDetachWorker) {
    env->safety->stall_quiesce.store(true); const auto old = h.version();
    auto resetting = h.owner->factory_reset(request(old)); ASSERT_EQ(resetting.outcome, OwnerOutcome::accepted);
    h.owner->request_stop(); ASSERT_TRUE(h.owner->wait_stopped(Clock::now() + 3s));
    EXPECT_EQ(h.wait(std::move(resetting)).outcome, OwnerOutcome::cancelled);
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json")); EXPECT_TRUE(std::filesystem::exists(site_file));
    h.stop(); h.start(); EXPECT_EQ(h.version(), old);
}
TEST_F(ResetOwnerTest, ChangedRecoveryCatalogNeverSilentlyDropsARequiredParticipant) {
    env->site_state->stall_purge.store(true);
    ASSERT_EQ(reset(400, Clock::now() + 600ms).outcome, OwnerOutcome::reset_pending);
    h.stop(); env->site_state->stall_purge.store(false); env->catalog->namespaces.push_back({"site.additional", "site_state", ResetDataClass::site_reset});
    h.start();
    auto query = h.request(OwnerAction::query_reset, 400); EXPECT_EQ(h.call(query).outcome, OwnerOutcome::reset_pending);
    auto v = h.view(); ASSERT_TRUE(v.lease); EXPECT_FALSE(v.lease.view().authoritative()); v = {};
    EXPECT_TRUE(std::filesystem::exists(site_file));
    h.stop(); env->catalog->namespaces.pop_back(); h.start(); await_ready(h);
    EXPECT_FALSE(std::filesystem::exists(site_file));
}
TEST(ResetInventoryTest, FactoryBundleUsesActualZeroOneAndFourPortInventory) {
    for (const unsigned count : {0U, 1U, 4U}) {
        SCOPED_TRACE(count); Harness h;
        auto profile = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/site/lab-2eth.hardware.json"));
        profile["ethernet_ports"] = Json::array(); h.network["ethernet"] = Json::array();
        for (unsigned i = 0; i < count; ++i) {
            const auto port = "port_" + std::to_string(i);
            profile["ethernet_ports"].push_back({{"id", port}, {"match", {{"name", "labeth" + std::to_string(i)}}}, {"required", true}});
            if (i == 0) { h.network["ethernet"].push_back({{"port_id", port}, {"role", "wan"}, {"ipv4", {{"mode", "dhcp"}}}}); }
            else { h.network["ethernet"].push_back({{"port_id", port}, {"role", "disabled"}}); }
        }
        const auto loaded = config::HardwareConfigLoader{}.load_profile_text(profile.dump()); ASSERT_TRUE(loaded.valid()); h.hardware = loaded.profile;
        auto environment = std::make_shared<LabResetEnvironment>(h); h.reset_environment = environment; h.ready();
        const auto old = h.version(); ASSERT_EQ(h.wait(h.owner->factory_reset(request(old))).outcome, OwnerOutcome::reset_completed);
        auto v = h.view(); ASSERT_TRUE(v.lease); ASSERT_TRUE(v.lease.view().network()); EXPECT_EQ(v.lease.view().network()->ethernet.size(), count);
    }
}
TEST_F(ResetOwnerTest, SecondAttemptPublishesItsOwnIdentityBeforePersistentIntent) {
    ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed);
    env->safety->stall_quiesce.store(true); const auto expected = h.version();
    auto submission = h.owner->factory_reset(request(expected, 401, Clock::now() + 350ms));
    ASSERT_EQ(submission.outcome, OwnerOutcome::accepted);
    const auto deadline = Clock::now() + 250ms; bool seen = false;
    while (Clock::now() < deadline) {
        auto v = h.view();
        if (v.lease && v.lease.view().status().reset.phase == ResetRunPhase::quiescing) {
            EXPECT_EQ(v.lease.view().status().reset.operation, id(401));
            EXPECT_EQ(v.lease.view().status().reset.old_epoch, *parse_owner_id(expected.config_epoch));
            seen = true; break;
        }
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_TRUE(seen); EXPECT_EQ(h.wait(std::move(submission)).outcome, OwnerOutcome::cancelled);
    EXPECT_EQ(h.version(), expected);
}
TEST(ResetAdmissionTest, ResetBeforeProvisionDoesNotLatchMaintenance) {
    Harness h;
    h.reset_environment = std::make_shared<LabResetEnvironment>(h);
    h.start();
    const storage::ConfigVersion nominal{file_test::identifier(1), "local", file_test::identifier(2), 1, file_test::identifier(3)};
    EXPECT_EQ(h.wait(h.owner->factory_reset(request(nominal))).outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(h.status().readiness, ConfigReadiness::uninitialized);
    EXPECT_EQ(h.provision().outcome, OwnerOutcome::saved);
}
TEST_F(ResetOwnerTest, RejectedResetCannotReleaseTheNextQueuedResetBarrier) {
    const auto old = h.version();
    Gate first, second;
    struct Cleanup {
        Harness& owner;
        Gate& first;
        Gate& second;
        ~Cleanup() { first.release(); second.release(); owner.stop(); }
    } cleanup{h, first, second};
    env->observe = [&](const ResetAdmissionRequest& r) {
        if (r.operation == id(880)) { first.block(); env->allow.store(false); }
        if (r.operation == id(881)) { second.block(); env->allow.store(true); }
    };
    auto rejected = h.owner->factory_reset(request(old, 880, Clock::now() + 4s));
    ASSERT_EQ(rejected.outcome, OwnerOutcome::accepted);
    first.wait();
    auto queued = h.owner->factory_reset(request(old, 881, Clock::now() + 4s));
    ASSERT_EQ(queued.outcome, OwnerOutcome::accepted);
    first.release();
    ASSERT_EQ(h.wait(std::move(rejected)).outcome, OwnerOutcome::unavailable);
    second.wait();
    EXPECT_EQ(h.save_async("blocked by second reset", old, 882).outcome, OwnerOutcome::busy);
    second.release();
    EXPECT_EQ(h.wait(std::move(queued)).outcome, OwnerOutcome::reset_completed);
}
TEST_F(ResetOwnerTest, PurgeCannotSubstituteForSeparateVerification) {
    env->site_state->stall_verify.store(true);
    const auto old = h.version();
    auto pending = h.owner->factory_reset(request(old, 400, Clock::now() + 3s));
    ASSERT_EQ(pending.outcome, OwnerOutcome::accepted);
    const auto until = Clock::now() + 2s;
    for (;;) {
        auto view = h.view();
        if (view.lease) {
            const auto& progress = view.lease.view().status().reset;
            if (progress.persisted == storage::ResetPhase::purging && progress.purged == 2) {
                EXPECT_FALSE(view.lease.view().authoritative());
                break;
            }
        }
        ASSERT_LT(Clock::now(), until);
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_FALSE(pending.handle.result());
    env->site_state->fail_verify.store(true);
    env->site_state->stall_verify.store(false);
    const auto result = h.wait(std::move(pending));
    EXPECT_EQ(result.outcome, OwnerOutcome::reset_pending);
    EXPECT_EQ(result.reset.reason, ResetReason::participant);
    const auto blocked = h.view();
    ASSERT_TRUE(blocked.lease);
    EXPECT_FALSE(blocked.lease.view().authoritative());
    env->site_state->fail_verify.store(false);
    await_ready(h);
    EXPECT_NE(h.version().config_epoch, old.config_epoch);
}
TEST_F(ResetOwnerTest, HistoricalResultUsesOnlyTheAuthorizedResetRecord) {
    h.authority->audit_admin.store(false);
    const auto old = h.version();
    const auto first = request(old);
    ASSERT_EQ(h.wait(h.owner->factory_reset(first)).outcome, OwnerOutcome::reset_completed);
    const auto target = h.version();
    auto second = request(target, 401, Clock::now() + 4s);
    second.auth = operator_two();
    env->site_state->stall_purge.store(true);
    auto pending = h.owner->factory_reset(second);
    ASSERT_EQ(pending.outcome, OwnerOutcome::accepted);
    const auto until = Clock::now() + 2s;
    auto query_second = h.request(OwnerAction::query_reset, 401, operator_two());
    while (h.call(query_second).outcome != OwnerOutcome::reset_pending) {
        ASSERT_LT(Clock::now(), until);
        std::this_thread::sleep_for(5ms);
    }
    auto query_first = h.request(OwnerAction::query_reset, 400);
    const auto historical = h.call(query_first);
    const auto retry = h.wait(h.owner->factory_reset(first));
    for (const auto& result : {historical, retry}) {
        EXPECT_EQ(result.outcome, OwnerOutcome::reset_completed);
        EXPECT_EQ(result.version, target);
        EXPECT_EQ(result.reset.phase, ResetRunPhase::completed);
        EXPECT_EQ(result.reset.persisted, storage::ResetPhase::completed);
        EXPECT_EQ(result.reset.operation, first.operation_id);
        EXPECT_EQ(result.reset.old_epoch, *parse_owner_id(old.config_epoch));
        EXPECT_EQ(result.reset.new_epoch, *parse_owner_id(target.config_epoch));
    }
    query_second.auth = admin();
    EXPECT_EQ(h.call(query_second).outcome, OwnerOutcome::denied);
    env->site_state->stall_purge.store(false);
    EXPECT_EQ(h.wait(std::move(pending)).outcome, OwnerOutcome::reset_completed);
}
TEST_F(ResetOwnerTest, RevokedLeaseAfterIntentTempSyncLeavesOldEpochUsable) {
    const auto old = h.version();
    OwnerStop cleanup{h};
    h.faults->observe = [&](auto method, auto path, bool after) {
        if (after && method == "write" && path.starts_with("reset-state.json.")) { env->permit->live.store(false); }
    };
    const auto result = reset();
    EXPECT_EQ(result.outcome, OwnerOutcome::cancelled);
    EXPECT_EQ(result.reset.reason, ResetReason::admission);
    EXPECT_FALSE(env->permit->live.load());
    EXPECT_EQ(h.version(), old);
    EXPECT_EQ(env->safety->disposition.load(), ResetDisposition::aborted_before_intent);
    EXPECT_FALSE(env->safety->quiesced.load());
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
    EXPECT_TRUE(std::filesystem::exists(site_file));
}
TEST_F(ResetOwnerTest, ReconcileAbortsQuiesceBeforePublishingOldConfiguration) {
    const auto old = h.version();
    std::atomic<bool> injected{};
    OwnerStop cleanup{h};
    h.faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "replace" && path == "reset-state.json" && !injected.exchange(true)) {
            return platform::FileError::io;
        }
        return {};
    };
    ASSERT_EQ(reset().outcome, OwnerOutcome::indeterminate);
    ASSERT_TRUE(injected.load());
    const auto until = Clock::now() + 4s;
    for (;;) {
        auto acquired = h.view();
        if (acquired.lease && acquired.lease.view().authoritative()) {
            EXPECT_EQ(*acquired.lease.view().version(), old);
            EXPECT_EQ(env->safety->disposition.load(), ResetDisposition::aborted_before_intent);
            EXPECT_EQ(env->safety->terminal_notifications.load(), 1U);
            EXPECT_FALSE(env->safety->quiesced.load());
            break;
        }
        ASSERT_LT(Clock::now(), until);
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_TRUE(std::filesystem::exists(site_file));
    EXPECT_FALSE(std::filesystem::exists(h.root / "reset-state.json"));
}
TEST_F(ResetOwnerTest, ReconcileNotifiesCompletionBeforePublishingFactoryConfiguration) {
    std::atomic<bool> injected{};
    const auto old = h.version();
    OwnerStop cleanup{h};
    h.faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (after && method == "replace" && path == "reset-state.json" && !injected.load()) {
            const auto marker = Json::parse(file_test::get(h.root / path));
            if (marker.at("state").at("pending").is_null()) {
                injected.store(true); return platform::FileError::io;
            }
        }
        return {};
    };
    ASSERT_EQ(reset().outcome, OwnerOutcome::indeterminate);
    ASSERT_TRUE(injected.load());
    await_ready(h);
    EXPECT_NE(h.version().config_epoch, old.config_epoch);
    EXPECT_EQ(env->safety->disposition.load(), ResetDisposition::completed);
    EXPECT_EQ(env->safety->terminal_notifications.load(), 1U);
    EXPECT_EQ(env->site_state->purges.load(), 1U);
}
TEST_F(ResetOwnerTest, ValidMarkerWithMismatchedControlCannotReportCompleted) {
    const auto old = h.version();
    ASSERT_EQ(reset().outcome, OwnerOutcome::reset_completed);
    const auto control_path = h.root / "store.json";
    const auto valid_control = file_test::get(control_path);
    h.stop();
    auto wrong_control = Json::parse(valid_control);
    wrong_control["last_reset_id"] = file_test::identifier(999);
    file_test::put(control_path, wrong_control.dump());
    h.start();
    const auto unavailable = h.call(h.request(OwnerAction::query_reset, 400));
    EXPECT_EQ(unavailable.outcome, OwnerOutcome::recovery_required);
    EXPECT_FALSE(unavailable.version);
    EXPECT_EQ(h.wait(h.owner->factory_reset(request(old))).outcome, OwnerOutcome::recovery_required);
    EXPECT_EQ(h.status().reset.phase, ResetRunPhase::blocked);
    h.stop();
    file_test::put(control_path, valid_control);
    h.start(); await_ready(h);
    EXPECT_EQ(h.call(h.request(OwnerAction::query_reset, 400)).outcome, OwnerOutcome::reset_completed);
}
TEST_F(ResetOwnerTest, ResetIntentFencesOldJournalAcrossEpochSwitch) {
    const auto old = h.version();
    const auto query = h.request(OwnerAction::query_operation, 3);
    ASSERT_EQ(h.call(query).version, old);
    env->site_state->stall_purge.store(true);
    auto pending = h.owner->factory_reset(request(old));
    ASSERT_EQ(pending.outcome, OwnerOutcome::accepted);
    const auto until = Clock::now() + 4s;
    for (;;) {
        const auto reset_status = h.call(h.request(OwnerAction::query_reset, 400));
        if (reset_status.outcome == OwnerOutcome::reset_pending && reset_status.reset.persisted == storage::ResetPhase::purging) { break; }
        ASSERT_LT(Clock::now(), until);
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_NE(Json::parse(file_test::get(h.root / "store.json")).at("config_epoch"), old.config_epoch);
    EXPECT_EQ(Json::parse(file_test::get(h.root / "operations.json")).at("config_epoch"), old.config_epoch);
    const auto hidden = h.call(query);
    EXPECT_EQ(hidden.outcome, OwnerOutcome::unavailable);
    EXPECT_FALSE(hidden.version);
    EXPECT_FALSE(hidden.change_context);

    env->site_state->stall_purge.store(false);
    ASSERT_EQ(h.wait(std::move(pending)).outcome, OwnerOutcome::reset_completed);
    EXPECT_EQ(h.call(query).outcome, OwnerOutcome::operation_unknown);
    ASSERT_EQ(h.wait(h.save_async("new site", h.version(), 712)).outcome, OwnerOutcome::saved);
    const auto fresh = h.call(h.request(OwnerAction::query_operation, 712));
    EXPECT_EQ(fresh.outcome, OwnerOutcome::saved);
    EXPECT_EQ(fresh.version, h.version());
}
TEST_F(ResetOwnerTest, ExactRetryPublishesCompletedPhaseAfterTerminalSyncFailure) {
    const auto old = h.version();
    const auto context = request(old);
    Gate failing_sync;
    bool injected = false;
    BoundaryStop cleanup{h, failing_sync};
    h.faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "sync" && path.empty() && !injected && std::filesystem::exists(h.root / "reset-state.json")) {
            const auto marker = Json::parse(file_test::get(h.root / "reset-state.json"));
            if (marker.at("state").at("pending").is_null()) {
                injected = true; failing_sync.block(); return platform::FileError::io;
            }
        }
        return {};
    };
    auto first = h.owner->factory_reset(context);
    ASSERT_EQ(first.outcome, OwnerOutcome::accepted);
    failing_sync.wait();
    auto retry = h.owner->factory_reset(context);
    ASSERT_EQ(retry.outcome, OwnerOutcome::accepted);
    failing_sync.release();
    const auto uncertain = h.wait(std::move(first));
    EXPECT_EQ(uncertain.outcome, OwnerOutcome::indeterminate);
    EXPECT_EQ(uncertain.reset.phase, ResetRunPhase::blocked);
    const auto completed = h.wait(std::move(retry));
    EXPECT_EQ(completed.outcome, OwnerOutcome::reset_completed);
    EXPECT_EQ(completed.reset.phase, ResetRunPhase::completed);
    EXPECT_EQ(h.status().reset.phase, ResetRunPhase::completed);
    EXPECT_EQ(h.status().reset.operation, context.operation_id);
    EXPECT_EQ(h.version(), completed.version);
    EXPECT_NE(h.version().config_epoch, old.config_epoch);
    EXPECT_EQ(env->safety->terminal_notifications.load(), 1U);
    EXPECT_EQ(env->site_state->purges.load(), 1U);
}
TEST_F(ResetOwnerTest, RejectedRetryPublishesIdleAfterIntentReconcilesAbsent) {
    const auto old = h.version();
    const auto context = request(old);
    Gate before_intent;
    BoundaryStop cleanup{h, before_intent};
    h.faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "replace" && path == "reset-state.json") {
            before_intent.block(); return platform::FileError::io;
        }
        return {};
    };
    auto first = h.owner->factory_reset(context);
    ASSERT_EQ(first.outcome, OwnerOutcome::accepted);
    before_intent.wait();
    env->allow.store(false);
    auto retry = h.owner->factory_reset(context);
    ASSERT_EQ(retry.outcome, OwnerOutcome::accepted);
    before_intent.release();
    EXPECT_EQ(h.wait(std::move(first)).outcome, OwnerOutcome::indeterminate);
    EXPECT_EQ(h.wait(std::move(retry)).outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(h.status().reset.phase, ResetRunPhase::idle);
    EXPECT_FALSE(valid_owner_id(h.status().reset.operation));
    EXPECT_EQ(h.version(), old);
    EXPECT_FALSE(env->safety->quiesced.load());
    EXPECT_EQ(env->safety->terminal_notifications.load(), 1U);
}
}  // namespace
