#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/net_agent/network_participant.hpp>
#include "network_backend_fixture.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <span>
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

ipc::Result<mc::Message> response(mc::Payload payload) {
    return {mc::Message{{}, std::move(payload)}, {}};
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
