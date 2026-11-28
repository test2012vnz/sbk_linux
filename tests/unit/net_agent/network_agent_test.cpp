#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>
#include <sbk_edge/net_agent/network_participant.hpp>
#include "network_backend_fixture.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <functional>
#include <span>
#include <string_view>
#include <utility>

namespace {
using namespace sbk::edge;
using namespace net_agent_test;
namespace mc = ipc::manager_config;
using Json = nlohmann::json;

std::shared_ptr<const domain::HardwareProfile> profile(std::size_t count) {
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/tests/fixtures/config/site/lab-2eth.hardware.json");
    auto source = Json::parse(input);
    auto ports = Json::array();
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = std::to_string(i);
        ports.push_back({{"id", "port" + index}, {"match", {{"name", "lab" + index}}}, {"required", true}});
    }
    source["ethernet_ports"] = std::move(ports);
    auto loaded = config::HardwareConfigLoader{}.load_profile_text(source.dump());
    if (!loaded.valid()) { throw std::runtime_error("invalid hardware test fixture"); }
    return std::move(loaded.profile);
}

mc::Projection network(const domain::HardwareProfile& hardware) {
    ipc::ProfileHash hash{};
    for (std::size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<std::uint8_t>(std::stoul(hardware.sha256().substr(2 * i, 2), nullptr, 16));
    }
    mc::Network cfg;
    auto role = mc::EthernetRole::wan;
    for (const auto& binding : hardware.inventory().ethernet_ports) {
        cfg.ports.push_back({binding.id, role, mc::Dhcp{}});
        role = mc::EthernetRole::lan;
    }
    mc::Projection result{hash, {}, std::move(cfg)};
    result.digest = mc::projection_digest(result).value.value();
    return result;
}

na::OperationWindow window() { return {{}, na::Clock::now() + 1s, nullptr, {}}; }

TEST(NetAgentPlan, MatchesStableIdsForEmptySingleDualAndLargeInventories) {
    for (auto count : {0U, 1U, 2U, 64U}) {
        auto hw = profile(count);
        auto cfg = network(*hw);
        auto& ports = std::get<mc::Network>(cfg.payload).ports;
        std::reverse(ports.begin(), ports.end());
        const auto plan = na::build_network_plan(*hw, cfg);
        ASSERT_TRUE(plan);
        ASSERT_EQ(plan->size(), count);
        for (const auto& port : *plan) {
            EXPECT_EQ(port.binding.selector, "lab" + port.binding.id.substr(4));
            EXPECT_EQ(port.desired.role, port.binding.id == "port0" ? mc::EthernetRole::wan : mc::EthernetRole::lan);
        }
    }
}

TEST(NetAgentPlan, RejectsMismatchDuplicateUnknownAndInvalidTopology) {
    const auto hw = profile(2);
    auto cfg = network(*hw);
    EXPECT_FALSE(na::build_network_plan(*profile(3), cfg));
    cfg.hardware.back() ^= 1;
    cfg.digest = mc::projection_digest(cfg).value.value();
    EXPECT_FALSE(na::build_network_plan(*hw, cfg));
    cfg = network(*hw);
    cfg.digest.back() ^= 1;
    EXPECT_FALSE(na::build_network_plan(*hw, cfg));
    cfg = network(*hw);
    auto& ports = std::get<mc::Network>(cfg.payload).ports;
    ports.back().port_id = "unknown";
    cfg.digest = mc::projection_digest(cfg).value.value();
    EXPECT_FALSE(na::build_network_plan(*hw, cfg));
    ports.back().port_id = ports.front().port_id;
    EXPECT_FALSE(na::build_network_plan(*hw, cfg));
    ports.pop_back();
    cfg.digest = mc::projection_digest(cfg).value.value();
    EXPECT_FALSE(na::build_network_plan(*hw, cfg));
    cfg = network(*hw);
    std::get<mc::Network>(cfg.payload).ports.back().role = mc::EthernetRole::wan;
    EXPECT_FALSE(na::build_network_plan(*hw, cfg));
}

TEST(NetAgentApply, PreflightFailureDoesNotWrite) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    backend.missing = "port1";
    const auto plan = na::build_network_plan(*hw, network(*hw)).value();
    const auto result = na::apply_network(plan, backend, window());
    EXPECT_EQ(result.status, na::ApplyStatus::preflight_failed);
    EXPECT_EQ(backend.writes.load(), 0U);
}

TEST(NetAgentApply, ReadbackMismatchRestoresBothPorts) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    backend.bad_readback = true;
    const auto plan = na::build_network_plan(*hw, network(*hw)).value();
    const auto baseline = backend.ports;
    const auto result = na::apply_network(plan, backend, window());
    EXPECT_EQ(result.status, na::ApplyStatus::readback_failed);
    EXPECT_EQ(result.restore, na::RestoreStatus::restored);
    EXPECT_EQ(backend.ports, baseline);
    EXPECT_EQ(backend.restores, 2U);
}

TEST(NetAgentApply, FailedWriteMayMutateAndReportsFailedRestore) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    backend.bad_write = true;
    backend.bad_restore = true;
    const auto plan = na::build_network_plan(*hw, network(*hw)).value();
    const auto result = na::apply_network(plan, backend, window());
    EXPECT_EQ(result.status, na::ApplyStatus::write_failed);
    EXPECT_EQ(result.restore, na::RestoreStatus::failed);
    EXPECT_EQ(backend.writes.load(), 1U);
    EXPECT_EQ(backend.restores, 1U);
}

struct DeliveryFixture {
    explicit DeliveryFixture(const domain::HardwareProfile& hardware, std::chrono::milliseconds duration = 2s) {
        session.owner.front() = 1;
        session.epoch.front() = 2;
        mc::Version version;
        version.revision = 5;
        version.binding = "test";
        version.store.front() = 1;
        version.epoch.front() = 1;
        version.generation.front() = 1;
        const auto projection = network(hardware);
        delivery = {{session, {3}, version, projection.digest,
                     std::chrono::duration_cast<std::chrono::nanoseconds>((na::Clock::now() + duration).time_since_epoch()).count()}, projection};
        owner = {session.owner, 1, mc::Lifecycle::running, mc::Readiness::ready,
                 version, mc::ApplyPhase::applying, mc::ResetPhase::idle};
    }
    mc::ParticipantSession session;
    mc::OwnerStatus owner;
    mc::Delivery delivery;
};

struct IpsecDelivery : DeliveryFixture {
    explicit IpsecDelivery(const domain::HardwareProfile& hardware, std::optional<bool> enabled = true,
                           std::chrono::milliseconds duration = 2s)
        : DeliveryFixture(hardware, duration) {
        auto& projection = delivery.projection;
        auto ethernet = std::get<mc::Network>(std::move(projection.payload));
        ethernet.ports[0].ipv4 = mc::StaticIpv4{"192.0.2.2", 24, "192.0.2.1", {}};
        ethernet.ports[1].ipv4 = mc::StaticIpv4{"198.51.100.2", 24, {}, {}};
        config::NetworkPolicyV2 policy;
        policy.protected_destinations.push_back({0xcb007100U, 24});
        if (enabled) {
            policy.ipsec = config::IpsecConfig{*enabled, "site_to_hub", "port0", "port1", "192.0.2.1",
                "gateway.vp02.test", "hub.vp02.test", "lab_gateway", "lab_ca"};
        }
        projection.payload = mc::NetworkV2{std::move(ethernet), std::move(policy)};
        projection.digest = mc::projection_digest(projection).value.value();
        delivery.key.digest = projection.digest;
    }
};

class FakeIpsec final : public na::IpsecBackend {
public:
    bool close_guard(const na::NetworkV2Plan& plan, const na::OperationWindow& window) override {
        calls.push_back("guard");
        if (!window.live() || (fail_cleanup && state.guard_closed)) { return false; }
        for (const auto prefix : plan.policy.protected_destinations) {
            if (std::ranges::find(guarded, prefix) == guarded.end()) { guarded.push_back(prefix); }
        }
        state.guard_closed = true;
        return true;
    }

    std::optional<na::IpsecObservation> observe(const na::NetworkV2Plan&, const na::OperationWindow& window) override {
        calls.push_back("observe");
        if (!window.live()) { return {}; }
        state.stamp = current_stamp();
        if (stale_epoch) { --state.stamp.socket_epoch; }
        return state;
    }

    na::IpsecCommandResult reconcile(const na::IpsecObservation& seen, const na::OperationWindow& window) override {
        calls.push_back("reconcile");
        EXPECT_TRUE(seen.guard_closed);
        if (!window.live() || seen.stamp != current_stamp()) { return na::IpsecCommandResult::indeterminate; }
        reconciled_child = seen.child;
        reconciled_epoch = seen.stamp.socket_epoch;
        state = {};
        state.guard_closed = true;
        state.ownership_verified = true;
        return na::IpsecCommandResult::acknowledged;
    }

    na::IpsecCommandResult configure(const na::NetworkV2Plan& plan, std::uint64_t epoch,
                                    const na::OperationWindow& window) override {
        calls.push_back("configure");
        for (const auto prefix : plan.policy.protected_destinations) {
            EXPECT_NE(std::ranges::find(guarded, prefix), guarded.end());
        }
        if (!window.live() || epoch != current_stamp().socket_epoch) { return na::IpsecCommandResult::indeterminate; }
        if (reject_load) { return na::IpsecCommandResult::rejected; }
        if (plan.policy.ipsec && plan.policy.ipsec->enabled) {
            state.connection_present = true;
            state.loaded = plan.key;
            if (wrong_revision) { --state.loaded->version.revision; }
        }
        state.policy_and_routes_verified = !wrong_route;
        return na::IpsecCommandResult::acknowledged;
    }

    na::IpsecCommandResult initiate(std::uint64_t epoch, const na::OperationWindow& window) override {
        calls.push_back("initiate");
        if (!window.live() || epoch != current_stamp().socket_epoch) { return na::IpsecCommandResult::indeterminate; }
        state.negotiating = true;
        if (lose_response) { return na::IpsecCommandResult::indeterminate; }
        if (!peer_offline) { install_child(100); }
        if (wrong_spi && state.kernel_path) { ++state.kernel_path->outbound_spi; }
        return na::IpsecCommandResult::acknowledged;
    }

    void install_child(std::uint32_t spi) {
        state.negotiating = false;
        state.peer_and_selectors_verified = true;
        state.child = na::IpsecChild{1, 1, {12, spi, spi + 1}};
        state.kernel_path = state.child->path;
        invalidate();
    }

    void cancel_wait() noexcept override {
        // Closing the client socket leaves charon-side state untouched.
        ++cancelled;
        stamp.fetch_add(epoch_step);
    }

    void restore_lan(const na::OperationWindow& window) override {
        calls.push_back("restore_lan");
        EXPECT_TRUE(window.live());
        EXPECT_TRUE(state.guard_closed);
        EXPECT_GE(cancelled, 1U);
        if (on_restore_lan) { on_restore_lan(); }
    }

    void invalidate() noexcept { stamp.fetch_add(1); }
    na::IpsecObservationStamp current_stamp() const noexcept override {
        const auto encoded = stamp.load();
        return {encoded >> 32U, static_cast<std::uint32_t>(encoded)};
    }
    na::Clock::time_point report_deadline(na::IpsecObservationStamp expected) const noexcept override {
        return !gate_expired && current_stamp() == expected ? gate_cutoff : na::Clock::time_point{};
    }

    std::vector<std::string_view> calls;
    std::vector<config::Ipv4Cidr> guarded;
    na::IpsecObservation state{{}, false, true, false, false, {}, {}, {}, false, false};
    std::optional<na::IpsecChild> reconciled_child;
    std::uint64_t reconciled_epoch{};
    na::Clock::time_point gate_cutoff{na::Clock::time_point::max()};
    std::function<void()> on_restore_lan;
    unsigned cancelled{};
    bool reject_load{}, lose_response{}, stale_epoch{}, wrong_spi{}, wrong_route{}, wrong_revision{},
        fail_cleanup{}, peer_offline{}, gate_expired{};

private:
    static constexpr std::uint64_t epoch_step = std::uint64_t{1} << 32U;
    std::atomic<std::uint64_t> stamp{epoch_step};
};

class V2Backend final : public na::NetworkBackend {
public:
    explicit V2Backend(const domain::HardwareProfile& hardware) : ethernet(hardware) {}

    std::optional<na::NetworkChanges> prepare(const na::NetworkPlan& plan, const na::OperationWindow& window) override {
        return ethernet.prepare(plan, window);
    }
    na::IpsecLifecycle* ipsec_lifecycle() noexcept override { return &lifecycle; }
    bool may_report_applied(const na::OperationWindow& window) override {
        if (wait_through_proof_deadline) {
            proof_started = true;
            std::this_thread::sleep_until(window.deadline);
            return false;
        }
        if (drift_at_admission) { vpn.state.policy_and_routes_verified = false; }
        return ethernet.may_report_applied(window);
    }
    bool report_is_current() const noexcept override {
        if (drift_after_admission) { vpn.invalidate(); }
        if (expire_gate_after_admission) { vpn.gate_expired = true; }
        if (bind_gate_cutoff) { vpn.gate_cutoff = na::Clock::now() + 200ms; }
        return true;
    }
    void commit(const mc::Version& version) noexcept override { ethernet.commit(version); }

    MemoryBackend ethernet;
    mutable FakeIpsec vpn;
    na::IpsecLifecycle lifecycle{vpn};
    bool drift_at_admission{}, drift_after_admission{}, expire_gate_after_admission{}, bind_gate_cutoff{};
    bool wait_through_proof_deadline{}, proof_started{};
};

TEST(NetAgentIpsec, V2RequiresOptInAndExactDigest) {
    const auto hw = profile(2);
    IpsecDelivery fixture(*hw);
    const auto plan = na::build_network_v2_plan(*hw, fixture.delivery);
    ASSERT_TRUE(plan);
    EXPECT_EQ(plan->key, fixture.delivery.key);
    EXPECT_EQ(plan->policy, std::get<mc::NetworkV2>(fixture.delivery.projection.payload).policy);
    MemoryBackend old_backend(*hw);
    EXPECT_EQ(na::apply_network(*plan, old_backend, window()).status, na::ApplyStatus::preflight_failed);
    EXPECT_EQ(old_backend.writes.load(), 0U);
    EXPECT_FALSE(na::build_network_plan(*hw, fixture.delivery.projection));
    fixture.delivery.key.digest.front() ^= 1;
    EXPECT_FALSE(na::build_network_v2_plan(*hw, fixture.delivery));
}

TEST(NetAgentIpsec, FailedLoadContainsBeforeAllowingAnotherPlan) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw);
    const auto plan = na::build_network_v2_plan(*hw, fixture.delivery).value();
    V2Backend backend(*hw);
    backend.vpn.reject_load = true;
    const auto baseline = backend.ethernet.ports;
    backend.vpn.on_restore_lan = [&] {
        EXPECT_EQ(backend.ethernet.restores, 2U);
        EXPECT_EQ(backend.ethernet.ports, baseline);
    };
    const auto result = na::apply_network(plan, backend, window());
    EXPECT_EQ(result.status, na::ApplyStatus::write_failed);
    EXPECT_EQ(result.restore, na::RestoreStatus::contained);
    EXPECT_TRUE(backend.vpn.state.guard_closed);
    EXPECT_EQ(backend.vpn.calls, (std::vector<std::string_view>{"guard", "observe", "reconcile", "observe",
                                                          "configure", "guard", "restore_lan"}));
    EXPECT_EQ(backend.vpn.cancelled, 1U);
    EXPECT_EQ(backend.ethernet.restores, 2U);
    const auto legacy = na::build_network_plan(*hw, network(*hw)).value();
    EXPECT_EQ(na::apply_network(legacy, backend, window()).status, na::ApplyStatus::preflight_failed);
    EXPECT_EQ(backend.ethernet.writes, 2U);
}

TEST(NetAgentIpsec, LateChildAndReusedIdsRequireFreshSocketObservation) {
    const auto hw = profile(2);
    IpsecDelivery fixture(*hw);
    auto plan = na::build_network_v2_plan(*hw, fixture.delivery).value();
    V2Backend backend(*hw);
    backend.vpn.lose_response = true;
    const auto first = na::apply_network(plan, backend, window());
    ASSERT_EQ(first.restore, na::RestoreStatus::contained);
    EXPECT_EQ(backend.vpn.cancelled, 1U);
    ASSERT_TRUE(backend.vpn.state.negotiating);
    backend.vpn.install_child(300);
    ++plan.key.version.revision;
    ++plan.key.session.epoch.front();
    backend.vpn.lose_response = false;
    backend.vpn.stale_epoch = true;
    backend.vpn.calls.clear();
    const auto stale = na::apply_network(plan, backend, window());
    EXPECT_EQ(stale.restore, na::RestoreStatus::contained);
    EXPECT_EQ(backend.vpn.calls, (std::vector<std::string_view>{"guard", "observe", "guard", "restore_lan"}));
    EXPECT_EQ(backend.ethernet.writes, 2U);
    backend.vpn.stale_epoch = false;
    auto fresh = na::apply_network(plan, backend, window());
    ASSERT_EQ(fresh.status, na::ApplyStatus::applied);
    ASSERT_TRUE(backend.vpn.reconciled_child);
    ASSERT_TRUE(backend.vpn.state.child);
    EXPECT_EQ(backend.vpn.reconciled_child->ike_id, backend.vpn.state.child->ike_id);
    EXPECT_NE(backend.vpn.reconciled_child->path, backend.vpn.state.child->path);
    EXPECT_EQ(backend.vpn.reconciled_epoch, backend.vpn.current_stamp().socket_epoch);
    EXPECT_EQ(backend.vpn.state.loaded, plan.key);
    EXPECT_TRUE(backend.vpn.state.guard_closed);
    EXPECT_EQ(na::restore_apply(fresh), na::RestoreStatus::contained);
}

TEST(NetAgentIpsec, RejectsWrongSpiRouteOrRevisionAndPreservesProtection) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw);
    const auto plan = na::build_network_v2_plan(*hw, fixture.delivery).value();
    for (const auto fault : {&FakeIpsec::wrong_spi, &FakeIpsec::wrong_route, &FakeIpsec::wrong_revision}) {
        V2Backend backend(*hw);
        backend.vpn.*fault = true;
        const auto result = na::apply_network(plan, backend, window());
        EXPECT_EQ(result.status, na::ApplyStatus::readback_failed);
        EXPECT_EQ(result.restore, na::RestoreStatus::contained);
        EXPECT_TRUE(backend.vpn.state.guard_closed);
        EXPECT_EQ(backend.vpn.guarded, plan.policy.protected_destinations);
    }
}

TEST(NetAgentIpsec, AppliesDisabledAndDenyOnlyPolicyWithNoInstalledChild) {
    const auto hw = profile(2);
    for (const auto enabled : {std::optional<bool>{false}, std::optional<bool>{}}) {
        const IpsecDelivery fixture(*hw, enabled);
        const auto plan = na::build_network_v2_plan(*hw, fixture.delivery).value();
        V2Backend backend(*hw);
        backend.vpn.state.connection_present = true;
        backend.vpn.install_child(300);
        auto result = na::apply_network(plan, backend, window());
        EXPECT_EQ(result.status, na::ApplyStatus::applied);
        EXPECT_FALSE(backend.vpn.state.connection_present);
        EXPECT_FALSE(backend.vpn.state.child);
        EXPECT_FALSE(backend.vpn.state.kernel_path);
        EXPECT_EQ(std::count(backend.vpn.calls.begin(), backend.vpn.calls.end(), "initiate"), 0);
        EXPECT_EQ(backend.vpn.guarded, plan.policy.protected_destinations);
        EXPECT_EQ(na::restore_apply(result), na::RestoreStatus::contained);
    }
}

TEST(NetAgentIpsec, FailedContainmentDoesNotUndoEthernet) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw);
    const auto plan = na::build_network_v2_plan(*hw, fixture.delivery).value();
    V2Backend backend(*hw);
    backend.vpn.reject_load = true;
    backend.vpn.fail_cleanup = true;
    const auto result = na::apply_network(plan, backend, window());
    EXPECT_EQ(result.restore, na::RestoreStatus::failed);
    EXPECT_EQ(backend.ethernet.restores, 0U);
    EXPECT_EQ(backend.vpn.cancelled, 1U);
    EXPECT_EQ(std::ranges::count(backend.vpn.calls, "restore_lan"), 0);
}

TEST(NetAgentIpsec, FailedPortReadbackDuringRollbackKeepsLanClosed) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw);
    const auto plan = na::build_network_v2_plan(*hw, fixture.delivery).value();
    V2Backend backend(*hw);
    backend.vpn.reject_load = true;
    backend.ethernet.bad_restore = true;
    const auto result = na::apply_network(plan, backend, window());
    EXPECT_EQ(result.restore, na::RestoreStatus::failed);
    EXPECT_TRUE(backend.vpn.state.guard_closed);
    EXPECT_EQ(backend.ethernet.restores, 2U);
    EXPECT_EQ(std::ranges::count(backend.vpn.calls, "restore_lan"), 0);
}

ipc::Result<mc::Message> response(mc::Payload payload) {
    return {mc::Message{{}, std::move(payload)}, {}};
}

TEST(NetAgentIpsecParticipant, SeparatesLocalAppliedFromPeerAvailability) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw);
    V2Backend backend(*hw);
    backend.vpn.peer_offline = true;
    std::stop_source stop;
    std::vector<mc::SubmitReceipt> receipts;
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool) {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) { return response(mc::ApplyDelivery{fixture.owner, fixture.delivery}); }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
            receipts.push_back(*receipt);
            return response(mc::ReceiptAck{*receipt});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token(), [&](const auto& event) {
        if (event.kind == na::ParticipantEventKind::applied || event.kind == na::ParticipantEventKind::fenced) { stop.request_stop(); }
    });
    ASSERT_EQ(receipts.size(), 2U);
    EXPECT_EQ(receipts[0], (mc::SubmitReceipt{fixture.delivery.key, 1, mc::Outcome::accepted}));
    EXPECT_EQ(receipts[1], (mc::SubmitReceipt{fixture.delivery.key, 2, mc::Outcome::applied}));
    EXPECT_EQ(backend.ethernet.commits, 1U);
    EXPECT_FALSE(backend.vpn.state.child);
    EXPECT_TRUE(backend.vpn.state.guard_closed);
}

TEST(NetAgentIpsecParticipant, ReportsFailedProofAfterContainmentAndFencesUncertainReceipt) {
    const auto hw = profile(2);
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        const IpsecDelivery fixture(*hw);
        V2Backend backend(*hw);
        backend.drift_at_admission = scenario == 0;
        backend.drift_after_admission = scenario == 1;
        backend.expire_gate_after_admission = scenario == 4;
        std::stop_source stop;
        std::vector<mc::Outcome> terminal;
        auto restored = na::RestoreStatus::not_needed;
        na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool) {
            if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
            if (std::holds_alternative<mc::GetApply>(payload)) { return response(mc::ApplyDelivery{fixture.owner, fixture.delivery}); }
            if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
                if (receipt->sequence == 1) { return response(mc::ReceiptAck{*receipt}); }
                terminal.push_back(receipt->outcome);
                if (receipt->outcome == mc::Outcome::failed) {
                    EXPECT_TRUE(backend.vpn.state.guard_closed);
                    EXPECT_EQ(backend.ethernet.restores, 2U);
                    return response(mc::ReceiptAck{*receipt});
                }
                if (scenario == 2) { stop.request_stop(); }
                else { backend.drift_at_admission = true; }
                return ipc::Result<mc::Message>{{}, ipc::CodecError::deadline_expired};
            }
            return response(mc::CloseAck{fixture.session});
        }, stop.get_token(), [&](const auto& event) {
            if (event.kind == na::ParticipantEventKind::failed ||
                (event.kind == na::ParticipantEventKind::fenced && event.key)) {
                restored = event.restore;
                stop.request_stop();
            }
        });
        EXPECT_EQ(terminal, (std::vector{scenario < 2 || scenario == 4 ? mc::Outcome::failed : mc::Outcome::applied}));
        EXPECT_EQ(restored, na::RestoreStatus::contained);
        EXPECT_EQ(backend.ethernet.commits, 0U);
        EXPECT_EQ(backend.ethernet.restores, 2U);
        EXPECT_EQ(backend.vpn.cancelled, 1U);
        EXPECT_TRUE(backend.vpn.state.guard_closed);
    }
}

TEST(NetAgentIpsecParticipant, DeadlineDuringFinalProofFencesWithoutTerminalReceipt) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw, true, 500ms);
    V2Backend backend(*hw);
    backend.wait_through_proof_deadline = true;
    std::stop_source stop;
    std::vector<mc::Outcome> receipts;
    auto restored = na::RestoreStatus::not_needed;
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool) {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) { return response(mc::ApplyDelivery{fixture.owner, fixture.delivery}); }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
            receipts.push_back(receipt->outcome);
            return response(mc::ReceiptAck{*receipt});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token(), [&](const auto& event) {
        if (event.kind == na::ParticipantEventKind::fenced && event.key) {
            restored = event.restore;
            stop.request_stop();
        }
    });
    EXPECT_TRUE(backend.proof_started);
    EXPECT_EQ(receipts, (std::vector{mc::Outcome::accepted}));
    EXPECT_EQ(restored, na::RestoreStatus::contained);
    EXPECT_EQ(backend.ethernet.commits, 0U);
}

TEST(NetAgentIpsecParticipant, AppliedRpcCannotExtendVerifiedGateDeadline) {
    const auto hw = profile(2);
    const IpsecDelivery fixture(*hw);
    V2Backend backend(*hw);
    backend.bind_gate_cutoff = true;
    std::stop_source stop;
    std::optional<na::Clock::time_point> applied_deadline;
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point deadline, bool) {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) { return response(mc::ApplyDelivery{fixture.owner, fixture.delivery}); }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
            if (receipt->outcome == mc::Outcome::applied) { applied_deadline = deadline; }
            return response(mc::ReceiptAck{*receipt});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token(), [&](const auto& event) {
        if (event.kind == na::ParticipantEventKind::applied || event.kind == na::ParticipantEventKind::failed ||
            event.kind == na::ParticipantEventKind::fenced) { stop.request_stop(); }
    });
    ASSERT_TRUE(applied_deadline);
    EXPECT_EQ(*applied_deadline, backend.vpn.gate_cutoff);
    EXPECT_EQ(backend.ethernet.commits, 1U);
}

TEST(NetAgentParticipant, RetriesExactReceiptsAndDoesNotReplayLatestDelivery) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    const DeliveryFixture fixture(*hw);
    std::stop_source stop;
    std::jthread guard([&](std::stop_token token) {
        const auto end = na::Clock::now() + 2500ms;
        while (!token.stop_requested() && na::Clock::now() < end) { std::this_thread::sleep_for(5ms); }
        if (!token.stop_requested()) { stop.request_stop(); }
    });
    std::vector<mc::SubmitReceipt> receipts;
    bool accepted_ack{}, saw_no_pending{}, applied{};
    unsigned duplicate_polls{};
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool liveness)
        -> ipc::Result<mc::Message> {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) {
            EXPECT_TRUE(liveness);
            if (applied) {
                if (++duplicate_polls == 2) { stop.request_stop(); }
                return response(mc::ApplyDelivery{fixture.owner, fixture.delivery});
            }
            if (std::count_if(receipts.begin(), receipts.end(), [](const auto& r) { return r.sequence == 2; }) != 0) {
                auto owner = fixture.owner;
                owner.apply = mc::ApplyPhase::applied;
                saw_no_pending = true;
                return response(mc::ApplyDelivery{owner, {}});
            }
            return response(mc::ApplyDelivery{fixture.owner, fixture.delivery});
        }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
            receipts.push_back(*receipt);
            if (receipt->sequence == 1) {
                EXPECT_EQ(backend.writes.load(), 0U);
                if (!std::exchange(accepted_ack, true)) { return {{}, ipc::CodecError::deadline_expired}; }
            } else if (!saw_no_pending) { return {{}, ipc::CodecError::deadline_expired}; }
            return response(mc::ReceiptAck{*receipt});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token(), [&](const auto& event) { if (event.kind == na::ParticipantEventKind::applied) { applied = true; } });
    EXPECT_TRUE(applied);
    EXPECT_TRUE(saw_no_pending);
    EXPECT_EQ(duplicate_polls, 2U);
    ASSERT_GE(receipts.size(), 4U);
    EXPECT_EQ(receipts[0], receipts[1]);
    for (const auto& receipt : std::span(receipts).subspan(2)) { EXPECT_EQ(receipt, receipts[2]); }
    EXPECT_EQ(backend.writes.load(), 2U);
    EXPECT_EQ(backend.restores, 0U);
    EXPECT_EQ(backend.receipt_checks, receipts.size() - 2);
}

TEST(NetAgentParticipant, ExpiredApplyRestoresInFlightWritesAndSendsNoLateReceipt) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    backend.block_second = true;
    const DeliveryFixture fixture(*hw, 400ms);
    std::stop_source stop;
    std::jthread guard([&](std::stop_token token) {
        const auto end = na::Clock::now() + 2s;
        while (!token.stop_requested() && na::Clock::now() < end) { std::this_thread::sleep_for(5ms); }
        if (!token.stop_requested()) { stop.request_stop(); }
    });
    const auto baseline = backend.ports;
    unsigned received{};
    na::RestoreStatus restored{};
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool) -> ipc::Result<mc::Message> {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) { return response(mc::ApplyDelivery{fixture.owner, fixture.delivery}); }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
            ++received;
            return response(mc::ReceiptAck{*receipt});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token(), [&](const auto& event) {
        if (event.kind == na::ParticipantEventKind::fenced) { restored = event.restore; stop.request_stop(); }
    });
    EXPECT_EQ(received, 1U);
    EXPECT_EQ(backend.writes.load(), 1U);
    EXPECT_EQ(restored, na::RestoreStatus::restored);
    EXPECT_EQ(backend.ports, baseline);
}

TEST(NetAgentParticipant, OnlyExactTerminalAckCommitsAtLocalExpiry) {
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        const auto hw = profile(2);
        MemoryBackend backend(*hw);
        const DeliveryFixture fixture(*hw, 300ms);
        std::stop_source stop;
        bool sent_terminal{};
        na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool)
            -> ipc::Result<mc::Message> {
            if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
            if (std::holds_alternative<mc::GetApply>(payload)) { return response(mc::ApplyDelivery{fixture.owner, fixture.delivery}); }
            if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) {
                if (receipt->sequence == 1) { return response(mc::ReceiptAck{*receipt}); }
                sent_terminal = true;
                auto ack = mc::ReceiptAck{*receipt};
                std::this_thread::sleep_until(na::Clock::time_point(std::chrono::nanoseconds(fixture.delivery.key.deadline_ns)));
                if (scenario == 1) { ++ack.receipt.sequence; }
                if (scenario == 2) { return {{}, ipc::CodecError::deadline_expired}; }
                return response(ack);
            }
            return response(mc::CloseAck{fixture.session});
        }, stop.get_token(), [&](const auto& event) {
            if (event.kind == na::ParticipantEventKind::fenced) { stop.request_stop(); }
        });
        ASSERT_TRUE(sent_terminal);
        EXPECT_EQ(backend.commits, scenario == 0 ? 1U : 0U);
        EXPECT_EQ(backend.restores, scenario == 0 ? 0U : 2U);
    }
}

TEST(NetAgentParticipant, ParksExecutorWhenBackendHasNoMaintenance) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    const DeliveryFixture fixture(*hw);
    std::stop_source stop;
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool)
        -> ipc::Result<mc::Message> {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) {
            std::this_thread::sleep_for(100ms);
            stop.request_stop();
            return response(mc::ApplyDelivery{fixture.owner, {}});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token());
    EXPECT_EQ(backend.maintenance_calls, 0U);
}

TEST(NetAgentParticipant, MaintenanceWaitsUntilScheduledDeadline) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    const DeliveryFixture fixture(*hw);
    const auto due = na::Clock::now() + 250ms;
    backend.maintenance_due = due;
    std::stop_source stop;
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool)
        -> ipc::Result<mc::Message> {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) {
            std::this_thread::sleep_for(380ms);
            stop.request_stop();
            return response(mc::ApplyDelivery{fixture.owner, {}});
        }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token());
    EXPECT_EQ(backend.maintenance_calls, 1U);
    EXPECT_GE(backend.maintenance_called_at, due);
}

TEST(NetAgentParticipant, SlowPollsDoNotStarveReceiptProgress) {
    const auto hw = profile(2);
    MemoryBackend backend(*hw);
    const DeliveryFixture fixture(*hw);
    std::stop_source stop;
    unsigned polls{};
    bool applied{};
    na::run_network_participant(*hw, backend, [&](mc::Payload payload, na::Clock::time_point, bool) -> ipc::Result<mc::Message> {
        if (std::holds_alternative<mc::OpenParticipant>(payload)) { return response(fixture.session); }
        if (std::holds_alternative<mc::GetApply>(payload)) {
            std::this_thread::sleep_for(270ms);
            if (++polls >= 5) { stop.request_stop(); }
            return response(mc::ApplyDelivery{fixture.owner, fixture.delivery});
        }
        if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&payload)) { return response(mc::ReceiptAck{*receipt}); }
        return response(mc::CloseAck{fixture.session});
    }, stop.get_token(), [&](const auto& event) {
        if (event.kind == na::ParticipantEventKind::applied) { applied = true; stop.request_stop(); }
    });
    EXPECT_TRUE(applied);
    EXPECT_EQ(backend.writes.load(), 2U);
    EXPECT_EQ(backend.restores, 0U);
}

}  // namespace
