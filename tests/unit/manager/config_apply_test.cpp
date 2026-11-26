#include "owner_fixture.hpp"
#include "config_apply_state.hpp"
#include <gtest/gtest.h>

namespace {
using namespace owner_test;
class ApplyTest : public testing::Test, public Harness {};
TEST_F(ApplyTest, MissingParticipantsNeverBecomeAppliedOrConfirmed) {
    ready(); EXPECT_EQ(apply_start().outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(status().apply_phase, ApplyPhase::unavailable); EXPECT_EQ(status().apply_reason, ApplyReason::missing_session);
    EXPECT_FALSE(view().lease.view().confirmed_version());
}
TEST_F(ApplyTest, ProjectionReceiptsAndExplicitConfirmationRemainDistinct) {
    ready(); sessions(); const auto began = apply_start(); ASSERT_EQ(began.outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto b = owner->take_apply(peer(Participant::network), {Participant::network, id(51)});
    ASSERT_TRUE(a); ASSERT_TRUE(b);
    EXPECT_NE(a.envelope().site(), nullptr); EXPECT_EQ(a.envelope().network(), nullptr);
    EXPECT_NE(b.envelope().network(), nullptr); EXPECT_EQ(b.envelope().site(), nullptr);
    EXPECT_EQ(receipt(a.envelope(), 1, ReceiptOutcome::accepted).outcome, OwnerOutcome::accepted);
    EXPECT_EQ(status().apply_phase, ApplyPhase::applying);
    EXPECT_EQ(receipt(a.envelope(), 2).outcome, OwnerOutcome::accepted);
    EXPECT_EQ(receipt(b.envelope()).outcome, OwnerOutcome::accepted); EXPECT_EQ(status().apply_phase, ApplyPhase::applied);
    const auto v = version(); auto confirm = request(OwnerAction::confirm, 110); confirm.expected = &v; confirm.apply_id = began.apply_id;
    EXPECT_EQ(call(confirm).outcome, OwnerOutcome::unavailable); EXPECT_FALSE(view().lease.view().confirmed_version());
    authority->confirm_allowed.store(true); EXPECT_EQ(call(confirm).outcome, OwnerOutcome::saved);
    EXPECT_EQ(*view().lease.view().confirmed_version(), v);
    stop(); start(); EXPECT_EQ(status().apply_phase, ApplyPhase::unknown); EXPECT_EQ(*view().lease.view().confirmed_version(), v);
}
TEST_F(ApplyTest, WrongIdentityTokenSessionAndDuplicateResultsCannotAdvanceState) {
    ready(); sessions(); ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)}); ASSERT_TRUE(a);
    const auto& e = a.envelope();
    const ApplyReceipt good{e.manager_instance(), e.apply_id(), e.version(), e.participant(), e.session_epoch(), 1, ReceiptOutcome::accepted};
    for (unsigned field = 0; field < 5; ++field) {
        auto bad = good;
        if (field == 0) { bad.manager_instance = id(700); }
        if (field == 1) { bad.apply_id = id(700); }
        if (field == 2) { ++bad.version.revision; }
        if (field == 3) { bad.session_epoch = id(700); }
        if (field == 4) { bad.sequence = 0; }
        auto r = request(OwnerAction::receive_receipt, 111, peer(Participant::site)); r.receipt = &bad;
        EXPECT_EQ(call(r).outcome, OwnerOutcome::invalid);
    }
    EXPECT_EQ(receipt(e, 1, ReceiptOutcome::accepted).outcome, OwnerOutcome::accepted);
    const auto before = status();
    EXPECT_EQ(receipt(e, 1, ReceiptOutcome::failed).outcome, OwnerOutcome::invalid);
    EXPECT_EQ(status().revision, before.revision); EXPECT_EQ(status().participants[0].received_at, before.participants[0].received_at);
    EXPECT_EQ(receipt(e, 2).outcome, OwnerOutcome::accepted);
    EXPECT_EQ(receipt(e, 3, ReceiptOutcome::failed).outcome, OwnerOutcome::invalid);
}
TEST_F(ApplyTest, PeerCannotTakeOrAcknowledgeOtherParticipant) {
    ready(); sessions(); ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted);
    for (unsigned i = 0; i < 20; ++i) { EXPECT_FALSE(owner->take_apply(AuthContext{id(999)}, {Participant::site, id(50)})); }
    EXPECT_FALSE(owner->take_apply(peer(Participant::site), {Participant::network, id(51)}));
    auto network_lease = owner->take_apply(peer(Participant::network), {Participant::network, id(51)}); ASSERT_TRUE(network_lease);
    const auto& e = network_lease.envelope();
    const ApplyReceipt r{e.manager_instance(), e.apply_id(), e.version(), Participant::network, e.session_epoch(), 1, ReceiptOutcome::applied};
    auto job = request(OwnerAction::receive_receipt, 120, peer(Participant::site)); job.receipt = &r;
    EXPECT_EQ(owner->submit(job).outcome, OwnerOutcome::denied); EXPECT_EQ(status().apply_phase, ApplyPhase::applying);
}
TEST_F(ApplyTest, QuietApplyDeadlineExpiresWithoutInputTraffic) {
    ready(); sessions(); ASSERT_EQ(apply_start(90, Clock::now() + 150ms).outcome, OwnerOutcome::accepted);
    const auto end = Clock::now() + 3s;
    while (status().apply_phase == ApplyPhase::applying && Clock::now() < end) { std::this_thread::sleep_for(1ms); }
    EXPECT_EQ(status().apply_phase, ApplyPhase::failed); EXPECT_EQ(status().apply_reason, ApplyReason::expired);
}
TEST_F(ApplyTest, StartApplyRechecksDeadlineAfterAuthorization) {
    ready(); sessions();
    const auto v = version();
    Gate authorization;
    std::atomic<unsigned> calls{};
    BoundaryStop cleanup{*this, authorization};
    authority->observe = [&](const AuthorizationScope& scope) {
        if (scope.action == OwnerAction::start_apply && ++calls == 2) { authorization.block(); }
    };
    auto start = request(OwnerAction::start_apply, 90);
    start.expected = &v;
    start.deadline = Clock::now() + 300ms;
    auto pending = owner->submit(start);
    ASSERT_EQ(pending.outcome, OwnerOutcome::accepted);
    authorization.wait();
    std::this_thread::sleep_until(start.deadline);
    authorization.release();
    EXPECT_EQ(wait(std::move(pending)).outcome, OwnerOutcome::cancelled);
    EXPECT_FALSE(owner->take_apply(peer(Participant::site), {Participant::site, id(50)}));
}
TEST_F(ApplyTest, ClaimChecksExpiryAndStopBeforeWorkerCanWithdrawEnvelope) {
    for (const bool stop_first : {false, true}) {
        SCOPED_TRACE(stop_first);
        Harness harness;
        harness.ready(); harness.sessions();
        const auto deadline = Clock::now() + (stop_first ? 3s : 500ms);
        ASSERT_EQ(harness.apply_start(90, deadline).outcome, OwnerOutcome::accepted);
        Gate authorization;
        std::atomic<unsigned> calls{};
        BoundaryStop cleanup{harness, authorization};
        harness.authority->observe = [&](const AuthorizationScope& scope) {
            if (scope.action == OwnerAction::query_operation && ++calls == 2) { authorization.block(); }
        };
        auto held = harness.owner->submit(harness.request(OwnerAction::query_operation, 3));
        ASSERT_EQ(held.outcome, OwnerOutcome::accepted);
        authorization.wait();
        ASSERT_TRUE(harness.owner->take_apply(peer(Participant::network), {Participant::network, id(51)}));
        if (stop_first) { harness.owner->request_stop(); }
        else { std::this_thread::sleep_until(deadline); }
        EXPECT_FALSE(harness.owner->take_apply(peer(Participant::site), {Participant::site, id(50)}));
    }
}
TEST_F(ApplyTest, SaveReconcileAndSecondApplyAreBusyWhileApplying) {
    ready(); sessions(); ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted); const auto v = version();
    EXPECT_EQ(wait(save_async("blocked", v, 4)).outcome, OwnerOutcome::busy);
    EXPECT_EQ(call(request(OwnerAction::reconcile, 7)).outcome, OwnerOutcome::busy);
    EXPECT_EQ(apply_start(91).outcome, OwnerOutcome::busy); EXPECT_EQ(version(), v);
}
TEST_F(ApplyTest, PartialFailureNeverConfirmsOrRollsBackDesired) {
    ready(); sessions(); const auto began = apply_start(); ASSERT_EQ(began.outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto b = owner->take_apply(peer(Participant::network), {Participant::network, id(51)}); ASSERT_TRUE(a); ASSERT_TRUE(b);
    EXPECT_EQ(receipt(a.envelope()).outcome, OwnerOutcome::accepted);
    EXPECT_EQ(receipt(b.envelope(), 1, ReceiptOutcome::failed).outcome, OwnerOutcome::accepted);
    EXPECT_EQ(status().apply_phase, ApplyPhase::failed); EXPECT_EQ(status().participants[0].phase, ApplyPhase::applied);
    const auto v = version(); authority->confirm_allowed.store(true);
    auto r = request(OwnerAction::confirm, 125); r.expected = &v; r.apply_id = began.apply_id;
    EXPECT_EQ(call(r).outcome, OwnerOutcome::unavailable); EXPECT_EQ(version(), v); EXPECT_FALSE(view().lease.view().confirmed_version());
}
TEST_F(ApplyTest, OldEnvelopeLeaseConsumesCreditAcrossRestartAndOldReceiptIsRejected) {
    ready(); sessions(); ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto b = owner->take_apply(peer(Participant::network), {Participant::network, id(51)}); ASSERT_TRUE(a); ASSERT_TRUE(b);
    const auto& e = a.envelope();
    const ApplyReceipt stale{e.manager_instance(), e.apply_id(), e.version(), e.participant(), e.session_epoch(), 1, ReceiptOutcome::applied};
    stop(); start(); sessions(60); EXPECT_EQ(apply_start().outcome, OwnerOutcome::busy);
    a = {}; EXPECT_EQ(apply_start().outcome, OwnerOutcome::busy); b = {};
    ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted);
    auto r = request(OwnerAction::receive_receipt, 126, peer(Participant::site)); r.receipt = &stale;
    EXPECT_EQ(call(r).outcome, OwnerOutcome::invalid); EXPECT_EQ(status().apply_phase, ApplyPhase::applying);
}
TEST_F(ApplyTest, SessionReplacementInvalidatesEvidenceAndOldRevokeCannotRemoveNewSession) {
    ready(); sessions(); ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)}); ASSERT_TRUE(a);
    EXPECT_EQ(receipt(a.envelope()).outcome, OwnerOutcome::accepted);
    const ParticipantSession newer{Participant::site, id(60)}, older{Participant::site, id(50)};
    auto r = request(OwnerAction::register_session, 130); r.session = &newer; EXPECT_EQ(call(r).outcome, OwnerOutcome::accepted);
    EXPECT_EQ(status().apply_phase, ApplyPhase::unavailable);
    r.action = OwnerAction::revoke_session; r.session = &older; EXPECT_EQ(call(r).outcome, OwnerOutcome::no_change);
    a = {}; ASSERT_EQ(apply_start().outcome, OwnerOutcome::accepted);
    EXPECT_TRUE(owner->take_apply(peer(Participant::site), newer));
}
TEST(ApplyReducer, SequenceCannotWrapAndLateReceiptCannotExtendDeadline) {
    detail::ApplyState state; state.sessions = {id(50), id(51)};
    const storage::ConfigVersion v{file_test::identifier(1), "local", file_test::identifier(2), 1, file_test::identifier(3)};
    const auto now = Clock::now(); state.begin(id(10), id(11), v, now + 1s);
    ApplyReceipt r{id(10), id(11), v, Participant::site, id(50), UINT64_MAX, ReceiptOutcome::accepted};
    EXPECT_TRUE(state.receive(r, now)); r.sequence = 0; r.outcome = ReceiptOutcome::applied;
    EXPECT_FALSE(state.receive(r, now)); EXPECT_TRUE(state.expire(now + 2s)); EXPECT_FALSE(state.receive(r, now + 2s));
    EXPECT_EQ(state.reason, ApplyReason::expired);
}
TEST_F(ApplyTest, AppliedReceiptCannotConfirmAfterItsFreshnessWindow) {
    ready(); sessions(); const auto expiry = Clock::now() + 250ms;
    const auto began = apply_start(90, expiry); ASSERT_EQ(began.outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto b = owner->take_apply(peer(Participant::network), {Participant::network, id(51)}); ASSERT_TRUE(a); ASSERT_TRUE(b);
    EXPECT_EQ(receipt(a.envelope()).outcome, OwnerOutcome::accepted); EXPECT_EQ(receipt(b.envelope()).outcome, OwnerOutcome::accepted);
    authority->confirm_allowed.store(true); std::this_thread::sleep_until(expiry + 1ms);
    const auto v = version(); auto r = request(OwnerAction::confirm, 140); r.expected = &v; r.apply_id = began.apply_id;
    EXPECT_EQ(call(r).outcome, OwnerOutcome::unavailable); EXPECT_FALSE(view().lease.view().confirmed_version());
}
TEST_F(ApplyTest, ConfirmationAfterRenameErrorRemainsIndeterminateUntilReconcile) {
    std::atomic<bool> armed{}; OwnerStop cleanup{*this};
    faults->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (armed.load() && after && method == "replace" && path == "bindings/local.json") { return platform::FileError::io; } return {};
    };
    ready(); sessions(); const auto began = apply_start(); ASSERT_EQ(began.outcome, OwnerOutcome::accepted);
    auto a = owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto b = owner->take_apply(peer(Participant::network), {Participant::network, id(51)}); ASSERT_TRUE(a); ASSERT_TRUE(b);
    EXPECT_EQ(receipt(a.envelope()).outcome, OwnerOutcome::accepted); EXPECT_EQ(receipt(b.envelope()).outcome, OwnerOutcome::accepted);
    authority->confirm_allowed.store(true); armed.store(true);
    const auto v = version(); auto r = request(OwnerAction::confirm, 141); r.expected = &v; r.apply_id = began.apply_id;
    EXPECT_EQ(call(r).outcome, OwnerOutcome::indeterminate); EXPECT_FALSE(view().lease.view().confirmed_version());
    EXPECT_EQ(status().readiness, ConfigReadiness::reconcile_required);
    armed.store(false); EXPECT_EQ(call(request(OwnerAction::reconcile, 142)).outcome, OwnerOutcome::loaded);
    EXPECT_EQ(*view().lease.view().confirmed_version(), v); EXPECT_EQ(status().apply_phase, ApplyPhase::unknown);
}
TEST_F(ApplyTest, ConfirmationRechecksDeadlineStopAndNetworkLeaseAfterTempSync) {
    enum class Revoke { deadline, stop, network };
    for (const auto revoke : {Revoke::deadline, Revoke::stop, Revoke::network}) {
        SCOPED_TRACE(static_cast<int>(revoke));
        Harness h; h.ready(); h.sessions();
        const ParticipantSession network{Participant::network, id(55)};
        auto lifetime = std::make_shared<detail::ParticipantLifetime>(Clock::now() + 5s);
        auto registration = h.request(OwnerAction::register_session, 133);
        registration.session = &network; registration.session_lifetime = lifetime;
        ASSERT_EQ(h.call(registration).outcome, OwnerOutcome::accepted);
        const auto began = h.apply_start(); ASSERT_EQ(began.outcome, OwnerOutcome::accepted);
        auto site = h.owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
        auto remote = h.owner->take_apply(peer(Participant::network), network);
        ASSERT_TRUE(site && remote);
        ASSERT_EQ(h.receipt(site.envelope()).outcome, OwnerOutcome::accepted);
        ASSERT_EQ(h.receipt(remote.envelope()).outcome, OwnerOutcome::accepted);
        h.authority->confirm_allowed.store(true);
        const auto version = h.version();
        Gate writing;
        BoundaryStop cleanup{h, writing};
        h.faults->observe = [&](auto method, auto path, bool after) {
            if (after && method == "write" && path.starts_with("bindings/local.json.")) { writing.block(); }
        };
        auto confirm = h.request(OwnerAction::confirm, 134);
        confirm.expected = &version; confirm.apply_id = began.apply_id;
        confirm.deadline = Clock::now() + 650ms;
        auto work = h.owner->submit(confirm);
        ASSERT_EQ(work.outcome, OwnerOutcome::accepted);
        writing.wait();
        if (revoke == Revoke::deadline) { std::this_thread::sleep_until(confirm.deadline); }
        if (revoke == Revoke::stop) { h.owner->request_stop(); }
        if (revoke == Revoke::network) { lifetime->invalidate(); }
        writing.release();
        EXPECT_EQ(h.wait(std::move(work)).outcome, OwnerOutcome::cancelled);
        EXPECT_TRUE(Json::parse(file_test::get(h.root / "bindings/local.json")).at("confirmed").is_null());
    }
}
TEST_F(ApplyTest, UnsafeRootDuringConfirmationWithdrawsAuthoritativeView) {
    ready(); sessions();
    const auto began = apply_start(); ASSERT_EQ(began.outcome, OwnerOutcome::accepted);
    auto site = owner->take_apply(peer(Participant::site), {Participant::site, id(50)});
    auto network = owner->take_apply(peer(Participant::network), {Participant::network, id(51)});
    ASSERT_TRUE(site && network);
    ASSERT_EQ(receipt(site.envelope()).outcome, OwnerOutcome::accepted);
    ASSERT_EQ(receipt(network.envelope()).outcome, OwnerOutcome::accepted);
    authority->confirm_allowed.store(true);
    const auto version = this->version();
    const auto binding = root / "bindings/local.json";
    const auto old = file_test::get(binding);
    faults->fault = [](auto method, auto, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "check") { return platform::FileError::unsafe; }
        return {};
    };
    auto confirm = request(OwnerAction::confirm, 135); confirm.expected = &version; confirm.apply_id = began.apply_id;
    const auto result = call(confirm);
    EXPECT_EQ(result.outcome, OwnerOutcome::unavailable);
    EXPECT_EQ(result.store_outcome, storage::StoreOutcome::recovery_required);
    EXPECT_EQ(result.file_error, platform::FileError::unsafe);
    auto acquired = view(); ASSERT_TRUE(acquired.lease);
    EXPECT_EQ(acquired.lease.view().status().readiness, ConfigReadiness::recovery_required);
    EXPECT_FALSE(acquired.lease.view().authoritative());
    EXPECT_EQ(file_test::get(binding), old);
}
}
