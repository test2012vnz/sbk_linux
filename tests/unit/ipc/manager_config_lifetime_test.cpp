#include <sbk_edge/ipc/manager_config/consumer.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include "manager/reset_fixture.hpp"
#include <gtest/gtest.h>
#include <charconv>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;

template<class Predicate>
bool until(Predicate ready, Clock::duration timeout = 3s) {
    const auto end = Clock::now() + timeout;
    do {
        if (ready()) { return true; }
        std::this_thread::sleep_for(10ms);
    } while (Clock::now() < end);
    return false;
}

class ManagerConfigLifetime : public ::testing::Test {
protected:
    file_test::TempRoot store_, endpoint_, keys_;
    std::mutex provider_mutex_;
    std::shared_ptr<ConfigOwner> active_;
    std::shared_ptr<Harness> original_ = std::make_shared<Harness>(store_.path);
    std::shared_ptr<mc::Handler> adapter_;
    std::unique_ptr<mc::Server> server_;
    std::atomic<bool> network_allowed_{true};

    void SetUp() override {
        for (const auto name : {"server", "observer", "network"}) { ipc::create_lab_keypair(keys_.path, name); }
    }
    void TearDown() override { server_.reset(); }
    void publish_owner(const std::shared_ptr<Harness>& harness) {
        std::lock_guard lock(provider_mutex_);
        active_ = harness ? std::shared_ptr<ConfigOwner>(harness, harness->owner.get()) : nullptr;
    }
    void start() {
        original_->ready();
        publish_owner(original_);
        adapter_ = make_config_ipc_adapter({[this] {
            std::lock_guard lock(provider_mutex_);
            return active_;
        }, original_->hardware, [this](std::string_view principal, OwnerAction action) -> std::optional<AuthContext> {
            if (action == OwnerAction::read_view && (principal == "observer" || principal == "network")) { return admin(); }
            if (principal == "network" && network_allowed_.load()) {
                if (action == OwnerAction::register_session || action == OwnerAction::revoke_session) { return admin(); }
                if (action == OwnerAction::take_apply || action == OwnerAction::receive_receipt) { return peer(Participant::network); }
            }
            return {};
        }});
        start_listener();
    }
    void start_listener() {
        constexpr auto status = static_cast<unsigned>(mc::Role::status_reader);
        server_ = std::make_unique<mc::Server>(mc::ServerOptions{endpoint_.path, keys_.path / "server.secret",
            {{keys_.path / "observer.public", "observer", status | static_cast<unsigned>(mc::Role::site_reader)},
             {keys_.path / "network.public", "network", status | static_cast<unsigned>(mc::Role::network_owner)}},
             adapter_, {}, "lifetime-test"});
        struct RestoreMask { mode_t old; ~RestoreMask() { ::umask(old); } } mask{::umask(0177)};
        server_->start();
    }
    mc::ClientOptions options(std::string name) const {
        return {endpoint_.path, keys_.path / (name + ".secret"), keys_.path / (name + ".public"), keys_.path / "server.public", {}, {}};
    }
    mc::ConsumerOptions observer_options() const {
        ipc::ProfileHash hardware{};
        const auto hex = original_->hardware->sha256();
        for (std::size_t i = 0; i < hardware.size(); ++i) {
            const auto* start = hex.data() + i * 2;
            if (std::from_chars(start, start + 2, hardware[i], 16).ec != std::errc{}) { throw std::runtime_error("invalid fixture hash"); }
        }
        return {options("observer"), mc::ProjectionKind::site, hardware, {}, {}};
    }
    template<class T> std::optional<mc::Message> get(mc::Client& client, const mc::Payload& payload) {
        std::optional<mc::Message> message;
        if (until([&] {
            auto result = client.call(payload, Clock::now() + 500ms);
            if (!result.value || !std::holds_alternative<T>(result.value->payload)) { return false; }
            message = std::move(result.value);
            return true;
        })) { return message; }
        return {};
    }
    template<class T> std::optional<T> body(mc::Client& client, const mc::Payload& payload) {
        auto message = get<T>(client, payload);
        if (!message) { return {}; }
        return std::get<T>(std::move(message->payload));
    }
    void expect_forbidden(mc::Client& client, const mc::Payload& payload) {
        const auto result = client.call(payload, Clock::now() + 500ms);
        ASSERT_TRUE(result.value);
        ASSERT_TRUE(std::holds_alternative<mc::Error>(result.value->payload));
        EXPECT_EQ(std::get<mc::Error>(result.value->payload).code, ipc::ErrorCode::forbidden);
    }
    std::optional<mc::SubmitReceipt> begin_apply(Harness& owner, mc::Client& participant, const mc::ParticipantSession& session,
                                                unsigned operation) {
        const ParticipantSession site{Participant::site, owner_test::id(700)};
        auto registration = owner.request(OwnerAction::register_session, operation);
        registration.session = &site;
        const auto registered = owner.call(registration).outcome;
        if (registered != OwnerOutcome::accepted && registered != OwnerOutcome::no_change) { return {}; }
        if (owner.apply_start(operation + 1).outcome != OwnerOutcome::accepted) { return {}; }
        const auto local = owner.owner->take_apply(peer(Participant::site), site);
        if (!local || owner.receipt(local.envelope()).outcome != OwnerOutcome::accepted) { return {}; }
        const auto remote = body<mc::ApplyDelivery>(participant, mc::GetApply{session});
        if (!remote || !remote->delivery) { return {}; }
        return mc::SubmitReceipt{remote->delivery->key, 1, mc::Outcome::applied};
    }
    void verify_new_apply(Harness& owner, mc::Client& participant, const mc::ParticipantSession& session,
                          const mc::SubmitReceipt& stale, unsigned operation) {
        const auto current = begin_apply(owner, participant, session, operation);
        ASSERT_TRUE(current);
        expect_forbidden(participant, stale);
        EXPECT_EQ(owner.status().apply_phase, ApplyPhase::applying);
        const auto ack = body<mc::ReceiptAck>(participant, *current);
        ASSERT_TRUE(ack);
        EXPECT_EQ(ack->receipt, *current);
        EXPECT_EQ(owner.status().apply_phase, ApplyPhase::applied);
    }
};

TEST_F(ManagerConfigLifetime, NetworkV2RequiresNegotiatedCapabilityAcrossLiveUpgradeAndReceipt) {
    original_->allow_network_v2_lab = true;
    original_->authority->network_v2_compatible.store(true);
    start();
    mc::Client old_client(options("network"));
    const auto old_slot = body<mc::ParticipantSession>(old_client, mc::OpenParticipant{});
    ASSERT_TRUE(old_slot);
    const auto v1 = body<mc::Desired>(old_client, mc::GetDesired{mc::ProjectionKind::network, {}});
    ASSERT_TRUE(v1 && std::holds_alternative<mc::Network>(v1->projection.payload));
    const auto stale_receipt = begin_apply(*original_, old_client, *old_slot, 820);
    ASSERT_TRUE(stale_receipt);
    ASSERT_TRUE(body<mc::ReceiptAck>(old_client, *stale_receipt));

    const auto fixtures = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/site";
    original_->network = Json::parse(file_test::get(fixtures / "network-v2-2eth.json"));
    ASSERT_EQ(original_->wait(original_->save_async("VP02 lab", original_->version(), 823)).outcome, OwnerOutcome::saved);
    EXPECT_EQ(original_->apply_start(824).outcome, OwnerOutcome::unavailable);
    for (const auto& payload : {mc::Payload{mc::GetDesired{mc::ProjectionKind::network, {}}},
                               mc::Payload{mc::GetApply{*old_slot}}, mc::Payload{mc::OpenParticipant{}}}) {
        const auto denied = body<mc::Error>(old_client, payload);
        ASSERT_TRUE(denied);
        EXPECT_EQ(denied->code, ipc::ErrorCode::unsupported_feature);
    }
    mc::Client observer(options("observer"));
    const auto site = body<mc::Desired>(observer, mc::GetDesired{mc::ProjectionKind::site, {}});
    ASSERT_TRUE(site && std::holds_alternative<mc::Site>(site->projection.payload));

    auto connection = options("network");
    connection.offer_network_v2 = true;
    connection.required_features = {std::string(mc::desired_network_v2), std::string(mc::apply_network_v2)};
    mc::Client v2_client(std::move(connection));
    const auto desired = body<mc::Desired>(v2_client, mc::GetDesired{mc::ProjectionKind::network, {}});
    ASSERT_TRUE(desired);
    const auto* payload = std::get_if<mc::NetworkV2>(&desired->projection.payload);
    ASSERT_NE(payload, nullptr);
    const auto pinned = original_->view();
    ASSERT_TRUE(pinned.lease);
    EXPECT_EQ(payload->policy, *pinned.lease.view().network()->policy_v2);
    EXPECT_TRUE(mc::matches_inventory(desired->projection, observer_options().hardware,
        std::array<std::string, 2>{"eth_wan", "eth_lan"}));
    std::string digest;
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : desired->projection.digest) {
        digest += hex[byte >> 4U];
        digest += hex[byte & 15U];
    }
    const auto wire_fixtures = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/ipc/manager_config/v1";
    EXPECT_EQ(digest + '\n', file_test::get(wire_fixtures / "network-v2.digest.sha256"));
    auto changed = desired->projection;
    auto& rules = std::get<mc::NetworkV2>(changed.payload).policy;
    std::reverse(rules.vpn_acl.begin(), rules.vpn_acl.end());
    EXPECT_EQ(mc::projection_digest(changed).value, desired->projection.digest);
    rules.forwarding.front().destination = {0xcb007180U, 25};
    EXPECT_FALSE(mc::projection_digest(changed).successful());
    auto fresh = body<mc::ParticipantSession>(v2_client, mc::OpenParticipant{});
    ASSERT_TRUE(fresh);
    EXPECT_NE(fresh->epoch, old_slot->epoch);
    const auto submitted = begin_apply(*original_, v2_client, *fresh, 826);
    ASSERT_TRUE(submitted);
    EXPECT_EQ(submitted->key.digest, desired->projection.digest);
    expect_forbidden(v2_client, *stale_receipt);
    auto wrong_digest = *submitted;
    wrong_digest.key.digest[0] ^= 1U;
    const auto stale = body<mc::Error>(v2_client, wrong_digest);
    ASSERT_TRUE(stale);
    EXPECT_EQ(stale->reason, mc::Reason::receipt_stale);
    const auto ack = body<mc::ReceiptAck>(v2_client, *submitted);
    ASSERT_TRUE(ack);
    EXPECT_EQ(ack->receipt, *submitted);
    EXPECT_EQ(original_->status().apply_phase, ApplyPhase::applied);
}

TEST_F(ManagerConfigLifetime, ListenerCloseInvalidatesAppliedProofWithOwnerCreditsExhausted) {
    start();
    mc::Client network(options("network"));
    const auto session = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(session);
    const auto applied = begin_apply(*original_, network, *session, 751);
    ASSERT_TRUE(applied);
    ASSERT_TRUE(body<mc::ReceiptAck>(network, *applied));
    ASSERT_EQ(original_->status().apply_phase, ApplyPhase::applied);
    const auto apply_id = original_->status().apply_id;
    const auto version = original_->version();
    original_->settle_completions(0);
    std::vector<OperationHandle> retained;
    for (unsigned n = 0; n < 16; ++n) {
        auto submitted = original_->owner->submit(original_->request(OwnerAction::query_operation, 3));
        ASSERT_EQ(submitted.outcome, OwnerOutcome::accepted);
        ASSERT_TRUE(submitted.handle.wait_until(Clock::now() + 1s));
        retained.push_back(std::move(submitted.handle));
    }
    ASSERT_EQ(original_->owner->diagnostics().completion_objects, 16U);
    server_.reset();
    retained.pop_back(); original_->settle_completions(15);
    original_->authority->confirm_allowed.store(true);
    auto confirm = original_->request(OwnerAction::confirm, 754);
    confirm.expected = &version; confirm.apply_id = apply_id;
    EXPECT_EQ(original_->call(confirm).outcome, OwnerOutcome::unavailable);
    EXPECT_FALSE(original_->view().lease.view().confirmed_version());

    retained.clear(); original_->settle_completions(0);
    start_listener();
    const auto fresh = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(fresh);
    EXPECT_NE(fresh->epoch, session->epoch);
    verify_new_apply(*original_, network, *fresh, *applied, 755);
}

TEST_F(ManagerConfigLifetime, RevokedNetworkMappingCannotKeepSlotOrOldProof) {
    start();
    mc::Client network(options("network"));
    const auto session = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(session);
    const auto stale = begin_apply(*original_, network, *session, 765);
    ASSERT_TRUE(stale);
    network_allowed_.store(false);
    expect_forbidden(network, *stale);
    EXPECT_EQ(original_->apply_start(770).outcome, OwnerOutcome::unavailable);
    network_allowed_.store(true);
    const auto fresh = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(fresh);
    EXPECT_NE(fresh->epoch, session->epoch);
    verify_new_apply(*original_, network, *fresh, *stale, 771);
}

TEST_F(ManagerConfigLifetime, ListenerCloseFencesQueuedSiteEnvelopeBeforeWorkerWakes) {
    start();
    mc::Client network(options("network"));
    const auto session = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(session);
    const ParticipantSession site{Participant::site, owner_test::id(700)};
    auto registration = original_->request(OwnerAction::register_session, 781); registration.session = &site;
    ASSERT_EQ(original_->call(registration).outcome, OwnerOutcome::accepted);
    ASSERT_EQ(original_->apply_start(782).outcome, OwnerOutcome::accepted);
    Gate worker;
    std::atomic<unsigned> calls{};
    struct Cleanup {
        Harness& harness;
        Gate& gate;
        std::unique_ptr<mc::Server>& server;
        ~Cleanup() { gate.release(); server.reset(); harness.stop(); }
    } cleanup{*original_, worker, server_};
    original_->authority->observe = [&](const AuthorizationScope& scope) {
        if (scope.action == OwnerAction::query_operation && ++calls == 2) { worker.block(); }
    };
    auto held = original_->owner->submit(original_->request(OwnerAction::query_operation, 3));
    ASSERT_EQ(held.outcome, OwnerOutcome::accepted);
    worker.wait();
    server_.reset();
    EXPECT_FALSE(original_->owner->take_apply(peer(Participant::site), site));
    worker.release();
    EXPECT_EQ(original_->wait(std::move(held)).outcome, OwnerOutcome::saved);
    start_listener();
    const auto fresh = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(fresh);
    EXPECT_NE(fresh->epoch, session->epoch);
    const auto receipt = begin_apply(*original_, network, *fresh, 783);
    ASSERT_TRUE(receipt);
    EXPECT_TRUE(body<mc::ReceiptAck>(network, *receipt));
}

TEST_F(ManagerConfigLifetime, OwnerReplacementRejectsOldReceiptWithoutRebindingListener) {
    start();
    mc::Client network(options("network"));
    mc::ConfigConsumer observer(observer_options());
    const auto initial = get<mc::OwnerStatus>(network, mc::GetOwnerStatus{});
    ASSERT_TRUE(initial && initial->header.server_instance);
    ASSERT_TRUE(until([&] { return static_cast<bool>(observer.view().lease); }));
    auto retained = observer.view().lease;
    ASSERT_TRUE(retained);
    const auto session = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(session);
    const auto stale = begin_apply(*original_, network, *session, 701);
    ASSERT_TRUE(stale);
    const auto stored = original_->version();

    publish_owner({});
    ASSERT_TRUE(until([&] { const auto v = observer.view(); return v.state == mc::ConsumerState::maintenance && !v.lease; }));
    const auto missing = get<mc::Unavailable>(network, mc::GetOwnerStatus{});
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->header.server_instance, initial->header.server_instance);
    EXPECT_EQ(std::get<mc::Unavailable>(missing->payload).reason, mc::UnavailableReason::owner_bootstrapping);

    original_->owner->request_stop();
    ASSERT_TRUE(original_->owner->wait_stopped(Clock::now() + 3s));
    auto replacement = std::make_shared<Harness>(store_.path);
    replacement->ids = original_->ids;
    replacement->start();
    ASSERT_EQ(replacement->version(), stored);
    publish_owner(replacement);

    const auto ready = get<mc::OwnerStatus>(network, mc::GetOwnerStatus{});
    ASSERT_TRUE(ready);
    EXPECT_EQ(ready->header.server_instance, initial->header.server_instance);
    const auto& stamp = std::get<mc::OwnerStatus>(ready->payload);
    EXPECT_NE(stamp.instance, retained.view().owner.instance);
    EXPECT_EQ(stamp.current, retained.view().owner.current);
    ASSERT_TRUE(until([&] { const auto v = observer.view(); return v.lease && v.lease.view().owner.instance == stamp.instance; }));
    const auto next = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(next);
    EXPECT_NE(*next, *session);
    verify_new_apply(*replacement, network, *next, *stale, 711);
}

TEST_F(ManagerConfigLifetime, ListenerRestartKeepsOwnerAndRequiresFreshParticipant) {
    start();
    mc::Client network(options("network"));
    mc::ConfigConsumer observer(observer_options());
    const auto initial = get<mc::OwnerStatus>(network, mc::GetOwnerStatus{});
    ASSERT_TRUE(initial && initial->header.server_instance);
    ASSERT_TRUE(until([&] { return static_cast<bool>(observer.view().lease); }));
    const auto session = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(session);
    const auto stale = begin_apply(*original_, network, *session, 721);
    ASSERT_TRUE(stale);

    server_.reset();
    ASSERT_TRUE(until([&] { const auto v = observer.view(); return v.state == mc::ConsumerState::desynced && !v.lease; }));
    start_listener();
    const auto ready = get<mc::OwnerStatus>(network, mc::GetOwnerStatus{});
    ASSERT_TRUE(ready && ready->header.server_instance);
    EXPECT_NE(ready->header.server_instance, initial->header.server_instance);
    const auto& stamp = std::get<mc::OwnerStatus>(ready->payload);
    const auto& original_stamp = std::get<mc::OwnerStatus>(initial->payload);
    EXPECT_EQ(stamp.instance, original_stamp.instance);
    EXPECT_EQ(stamp.current, original_stamp.current);
    ASSERT_TRUE(until([&] { const auto v = observer.view(); return v.lease && v.lease.view().owner.current == stamp.current; }));
    const auto next = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(next);
    EXPECT_EQ(next->owner, session->owner);
    EXPECT_NE(next->epoch, session->epoch);
    verify_new_apply(*original_, network, *next, *stale, 731);
}

TEST_F(ManagerConfigLifetime, LocalFactoryResetFencesIpcUntilNewEpochIsReady) {
    const auto environment = std::make_shared<reset_test::LabResetEnvironment>(*original_);
    original_->reset_environment = environment;
    start();
    ASSERT_EQ(original_->wait(original_->save_async("Commissioned lab", original_->version(), 740)).outcome, OwnerOutcome::saved);
    mc::Client network(options("network"));
    mc::Client site(options("observer"));
    mc::ConfigConsumer observer(observer_options());
    ASSERT_TRUE(until([&] { return static_cast<bool>(observer.view().lease); }));
    auto historical = observer.view().lease;
    ASSERT_TRUE(historical && historical.view().owner.current);
    EXPECT_EQ(std::get<mc::Site>(historical.view().projection.payload).display_name, "Commissioned lab");
    const auto session = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(session);
    const auto stale = begin_apply(*original_, network, *session, 741);
    ASSERT_TRUE(stale);
    ASSERT_TRUE(body<mc::ReceiptAck>(network, *stale));

    environment->site_state->stall_purge.store(true);
    const auto before = original_->version();
    auto reset = original_->owner->factory_reset(reset_test::request(before, 751, Clock::now() + 8s));
    ASSERT_EQ(reset.outcome, OwnerOutcome::accepted);
    const auto fence = body<mc::Unavailable>(site, mc::GetDesired{mc::ProjectionKind::site, historical.view().owner.current});
    ASSERT_TRUE(fence && fence->owner);
    EXPECT_EQ(fence->reason, mc::UnavailableReason::owner_not_ready);
    EXPECT_EQ(fence->owner->readiness, mc::Readiness::maintenance);
    EXPECT_FALSE(fence->owner->current);
    ASSERT_TRUE(until([&] { const auto v = observer.view(); return v.state == mc::ConsumerState::maintenance && !v.lease; }));
    EXPECT_TRUE(body<mc::Unavailable>(network, *stale));

    environment->site_state->stall_purge.store(false);
    ASSERT_EQ(original_->wait(std::move(reset)).outcome, OwnerOutcome::reset_completed);
    const auto current = body<mc::OwnerStatus>(site, mc::GetOwnerStatus{});
    ASSERT_TRUE(current && current->current);
    EXPECT_EQ(current->instance, historical.view().owner.instance);
    EXPECT_EQ(current->reset, mc::ResetPhase::completed);
    EXPECT_NE(current->current->epoch, historical.view().owner.current->epoch);
    EXPECT_EQ(current->apply, mc::ApplyPhase::unknown);
    const auto rejected = body<mc::Error>(site, mc::GetDesired{mc::ProjectionKind::site, historical.view().owner.current});
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected->code, ipc::ErrorCode::view_changed);
    const auto factory_name = original_->site.at("display_name").get<std::string>();
    ASSERT_TRUE(until([&] {
        const auto v = observer.view();
        return v.lease && v.lease.view().owner.current == current->current &&
            std::get<mc::Site>(v.lease.view().projection.payload).display_name == factory_name;
    }));
    const auto next = body<mc::ParticipantSession>(network, mc::OpenParticipant{});
    ASSERT_TRUE(next);
    EXPECT_NE(*next, *session);
    verify_new_apply(*original_, network, *next, *stale, 761);
}
}
