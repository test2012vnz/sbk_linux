#include <sbk_edge/ipc/manager_config/consumer.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "manager/owner_fixture.hpp"
#include <iostream>
#include <sys/stat.h>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;
constexpr auto status_reader = static_cast<unsigned>(mc::Role::status_reader);
constexpr auto site_reader = static_cast<unsigned>(mc::Role::site_reader);
constexpr auto network_owner = static_cast<unsigned>(mc::Role::network_owner);
void emit(const Json& value) { std::cout << value.dump() << std::endl; }
ipc::ProfileHash hardware_digest(const Harness& h) {
    const auto digest = h.hardware->sha256();
    ipc::ProfileHash value{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        value[i] = static_cast<std::uint8_t>(std::stoul(digest.substr(i * 2, 2), nullptr, 16));
    }
    return value;
}
mc::ClientOptions options(const std::filesystem::path& directory, const std::filesystem::path& keys, std::string_view name) {
    return {directory, keys / (std::string(name) + ".secret"), keys / (std::string(name) + ".public"), keys / "server.public", {}, {}};
}
template<class T> T await(mc::Client& client, mc::Payload request) {
    const auto end = Clock::now() + 5s;
    do {
        auto response = client.call(request, Clock::now() + 500ms);
        if (response.value) {
            if (auto* result = std::get_if<T>(&response.value->payload)) { return std::move(*result); }
            if (const auto* e = std::get_if<mc::Error>(&response.value->payload);
                e && e->code != ipc::ErrorCode::busy && e->code != ipc::ErrorCode::server_changed) {
                throw std::runtime_error("manager_lab_rpc_rejected");
            }
        }
        std::this_thread::sleep_for(50ms);
    } while (Clock::now() < end);
    throw std::runtime_error("manager_lab_rpc_deadline");
}
void serve(const std::filesystem::path& directory, const std::filesystem::path& keys, const std::filesystem::path& root,
           const std::filesystem::path& network_fixture = {}, const std::filesystem::path& v2_fixtures = {}) {
    const bool v2 = !v2_fixtures.empty();
    auto h = v2 ? std::make_shared<Harness>(root, v2_fixtures) : std::make_shared<Harness>(root);
    if (!network_fixture.empty()) { h->network = Json::parse(file_test::get(network_fixture)); }
    if (v2) {
        h->network = Json::parse(file_test::get(v2_fixtures / "network-enabled.json"));
        h->allow_network_v2_lab = true;
        h->authority->network_v2_compatible.store(true);
        h->authority->network_recovery_allowed.store(true);
        h->authority->confirm_allowed.store(true);
    }
    h->real_identities = true; h->make_owner();
    auto adapter = make_config_ipc_adapter({[h] { return std::shared_ptr<ConfigOwner>(h, h->owner.get()); }, h->hardware,
        [](std::string_view principal, OwnerAction action) -> std::optional<AuthContext> {
            if (action == OwnerAction::read_view && (principal == "observer" || principal == "network")) { return admin(); }
            if (principal != "network") { return {}; }
            if (action == OwnerAction::register_session || action == OwnerAction::revoke_session) { return admin(); }
            if (action == OwnerAction::take_apply || action == OwnerAction::receive_receipt) { return peer(Participant::network); }
            return {};
        }});
    mc::Server server({directory, keys / "server.secret", {{keys / "observer.public", "observer", status_reader | site_reader},
        {keys / "network.public", "network", status_reader | network_owner}}, adapter, {}, "manager-lab"});
    {
        // Bind the private socket before the store worker can create directories.
        struct RestoreMask { mode_t original; ~RestoreMask() { ::umask(original); } } mask{::umask(0177)};
        server.start();
    }
    h->start();
    const auto startup_deadline = Clock::now() + 2s;
    auto initial = h->view();
    while (!initial.lease && Clock::now() < startup_deadline) {
        std::this_thread::sleep_for(1ms);
        initial = h->view();
    }
    if (!initial.lease) { throw std::runtime_error("manager_lab_owner_view"); }
    const auto readiness = initial.lease.view().status().readiness;
    initial = {};
    if (readiness == ConfigReadiness::uninitialized && h->provision().outcome != OwnerOutcome::saved) {
        throw std::runtime_error("manager_lab_provision");
    }
    const ParticipantSession local_site{Participant::site, id(700)};
    auto register_site = h->request(OwnerAction::register_session, 702); register_site.session = &local_site;
    if (h->call(register_site).outcome != OwnerOutcome::accepted) { throw std::runtime_error("manager_lab_site_session"); }
    emit({{"event", "listening"}});
    std::string command;
    unsigned next_operation = v2 ? 800U + static_cast<unsigned>(h->version().revision % 1000U) * 1000U : 800U;
    while (std::getline(std::cin, command)) {
        if (command == "quit") { break; }
        if (command == "apply") {
            const auto started = h->apply_start(next_operation++);
            if (started.outcome == OwnerOutcome::accepted) {
                const auto lease = h->owner->take_apply(peer(Participant::site), local_site);
                if (!lease || !lease.envelope().site() || h->receipt(lease.envelope()).outcome != OwnerOutcome::accepted) {
                    throw std::runtime_error("manager_lab_site_apply");
                }
            }
            Json event{{"event", "apply"}, {"accepted", started.outcome == OwnerOutcome::accepted}};
            if (v2) {
                event["outcome"] = static_cast<unsigned>(started.outcome);
                event["reason"] = static_cast<unsigned>(h->status().apply_reason);
                event["retryable"] = started.outcome == OwnerOutcome::unavailable || started.outcome == OwnerOutcome::busy;
            }
            emit(event);
        } else if (command == "status") {
            const auto status = h->view();
            if (!status.lease || !status.lease.view().version()) { throw std::runtime_error("manager_lab_status"); }
            const auto& view = status.lease.view();
            const auto* confirmed = view.confirmed_version();
            Json event{{"event", "status"}, {"applied", view.status().apply_phase == ApplyPhase::applied},
                {"failed", view.status().apply_phase == ApplyPhase::failed}, {"revision", view.version()->revision},
                {"confirmed", confirmed && *confirmed == *view.version()}};
            if (v2) {
                event["applying"] = view.status().apply_phase == ApplyPhase::applying;
                event["confirmed_revision"] = confirmed ? confirmed->revision : 0;
                if (const auto* site = view.site()) { event["site_name"] = site->display_name; }
            }
            emit(event);
        } else if (v2 && (command == "confirm" || command == "recover")) {
            const auto status = h->view();
            if (!status.lease || !status.lease.view().version()) { throw std::runtime_error("manager_lab_status"); }
            const auto& view = status.lease.view();
            auto request = h->request(command == "confirm" ? OwnerAction::confirm : OwnerAction::recover_network, next_operation++);
            request.expected = view.version();
            request.apply_id = view.status().apply_id;
            if (command == "recover") {
                request.recovery_source = view.confirmed_version();
                if (!request.recovery_source) { emit({{"event", "recover"}, {"saved", false}}); continue; }
            }
            const auto result = h->call(request);
            emit({{"event", command}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (v2 && (command == "save-disabled" || command == "save-candidate" || command == "save-expanded")) {
            const auto fixture = command == "save-candidate" ? "network-enabled.json" : "network-disabled.json";
            h->network = Json::parse(file_test::get(v2_fixtures / fixture));
            if (command == "save-candidate") { h->network["ipsec"]["trust_ref"] = "unprovisioned_ca"; }
            if (command == "save-expanded") { h->network["firewall"]["protected_destinations"].push_back("203.0.113.64/26"); }
            const auto result = h->wait(h->save_async("VP02 current site", h->version(), next_operation++));
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (command == "save-fixture" && !network_fixture.empty()) {
            const auto previous = h->network;
            h->network = Json::parse(file_test::get(network_fixture));
            const auto result = h->wait(h->save_async(h->site["display_name"].get<std::string>(), h->version(), next_operation++));
            if (result.outcome != OwnerOutcome::saved) { h->network = previous; }
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (command == "save-network") {
            const auto previous = h->network;
            for (auto& port : h->network["ethernet"]) {
                if (port["port_id"] == "eth_lan") { port["ipv4"]["address"] = "192.168.10.2"; }
            }
            const auto result = h->wait(h->save_async(h->site["display_name"].get<std::string>(), h->version(), 704));
            if (result.outcome != OwnerOutcome::saved) { h->network = previous; }
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}, {"revision", h->version().revision}});
        } else if (command.starts_with("save ")) {
            const auto result = h->wait(h->save_async(command.substr(5), h->version(), 703));
            emit({{"event", "save"}, {"saved", result.outcome == OwnerOutcome::saved}});
        }
    }
    server.stop();
}
void observe(const std::filesystem::path& directory, const std::filesystem::path& keys) {
    Harness fixture;
    mc::ConfigConsumer observer({options(directory, keys, "observer"), mc::ProjectionKind::site, hardware_digest(fixture), {}, {}});
    bool stale = false;
    std::optional<ipc::Uuid> instance;
    const auto end = Clock::now() + 12s;
    do {
        auto view = observer.view();
        if (view.lease) {
            const auto& owner = view.lease.view().owner;
            if (!instance) { emit({{"event", "site"}, {"revision", owner.current->revision}}); instance = owner.instance; }
            else if (stale && owner.instance != instance) {
                emit({{"event", "reconnected"}, {"revision", owner.current->revision}}); return;
            }
        } else if (instance && !stale) { emit({{"event", "stale"}}); stale = true; }
        std::this_thread::sleep_for(25ms);
    } while (Clock::now() < end);
    throw std::runtime_error("manager_lab_observer_deadline");
}
void network(const std::filesystem::path& directory, const std::filesystem::path& keys) {
    Harness fixture;
    std::vector<std::string> ports;
    for (const auto& port : fixture.hardware->inventory().ethernet_ports) { ports.push_back(port.id); }
    mc::Client client(options(directory, keys, "network"));
    const auto session = await<mc::ParticipantSession>(client, mc::OpenParticipant{});
    if (await<mc::ParticipantSession>(client, mc::OpenParticipant{}) != session) { throw std::runtime_error("manager_lab_session_retry"); }
    emit({{"event", "registered"}});
    std::optional<mc::Delivery> delivery;
    const auto end = Clock::now() + 5s;
    do {
        auto response = await<mc::ApplyDelivery>(client, mc::GetApply{session});
        delivery = std::move(response.delivery);
        if (!delivery) { std::this_thread::sleep_for(50ms); }
    } while (!delivery && Clock::now() < end);
    if (!delivery || !mc::matches_inventory(delivery->projection, hardware_digest(fixture), ports)) {
        throw std::runtime_error("manager_lab_delivery");
    }
    const auto again = await<mc::ApplyDelivery>(client, mc::GetApply{session});
    if (!again.delivery || again.delivery->key != delivery->key) { throw std::runtime_error("manager_lab_delivery_retry"); }
    const mc::SubmitReceipt accepted{delivery->key, 1, mc::Outcome::accepted};
    if (await<mc::ReceiptAck>(client, accepted).receipt != accepted) { throw std::runtime_error("manager_lab_accept"); }
    auto altered = accepted; altered.outcome = mc::Outcome::failed;
    const auto denied = await<mc::Error>(client, altered);
    if (denied.reason != mc::Reason::receipt_conflict) { throw std::runtime_error("manager_lab_receipt_conflict"); }
    const mc::SubmitReceipt applied{delivery->key, 2, mc::Outcome::applied};
    if (await<mc::ReceiptAck>(client, applied).receipt != applied ||
        await<mc::ReceiptAck>(client, applied).receipt != applied) { throw std::runtime_error("manager_lab_receipt_retry"); }
    emit({{"event", "receipt"}, {"registered", true}});
    std::string command;
    if (!std::getline(std::cin, command) || command != "close") { throw std::runtime_error("manager_lab_close_command"); }
    if (await<mc::CloseAck>(client, mc::CloseParticipant{session}).session != session) { throw std::runtime_error("manager_lab_close"); }
    emit({{"event", "closed"}});
}
}
int main(int argc, char** argv) {
    ::umask(0077);
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (argc == 3 && mode == "keys") {
            for (const auto name : {"server", "observer", "network", "unknown"}) { ipc::create_lab_keypair(argv[2], name); }
            return 0;
        }
        if (argc == 5 && mode == "serve") { serve(argv[2], argv[3], argv[4]); return 0; }
        if (argc == 6 && mode == "serve") { serve(argv[2], argv[3], argv[4], argv[5]); return 0; }
        if (argc == 6 && mode == "serve-v2") { serve(argv[2], argv[3], argv[4], {}, argv[5]); return 0; }
        if (argc == 4 && mode == "observe") { observe(argv[2], argv[3]); return 0; }
        if (argc == 4 && mode == "network") { network(argv[2], argv[3]); return 0; }
        if (argc == 4 && mode == "unknown") {
            mc::Client client(options(argv[2], argv[3], "unknown"));
            const auto reply = client.call(mc::GetOwnerStatus{}, Clock::now() + 500ms);
            if (reply.value || reply.error != ipc::CodecError::deadline_expired) { return 4; }
            emit({{"event", "auth_timeout"}});
            return 0;
        }
        if (argc == 4 && mode == "denied") {
            mc::Client client(options(argv[2], argv[3], "observer"));
            const auto reply = await<mc::Error>(client, mc::GetDesired{mc::ProjectionKind::network, {}});
            if (reply.code != ipc::ErrorCode::forbidden) { return 4; }
            emit({{"event", "forbidden"}});
            return 0;
        }
        return 2;
    } catch (const std::exception& e) {
        emit({{"event", "lab_failure"}, {"reason", e.what()}});
        return 3;
    }
}
