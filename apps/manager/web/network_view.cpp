#include "network_view.hpp"
#include "strict_json.hpp"

#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <algorithm>
#include <arpa/inet.h>
#include <stdexcept>
#include <string_view>

namespace sbk::edge::manager::web {
namespace {
namespace mc = ipc::manager_config;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

mc::ClientOptions client_options(const Json& settings) {
    if (!settings.is_object() || settings.size() != 4) { throw detail::WebJsonError{}; }
    const auto path = [&](const char* key) {
        const auto value = settings.at(key).get<std::string>();
        const std::filesystem::path result(value);
        if (!result.is_absolute() || value.find('\0') != std::string::npos) { throw detail::WebJsonError{}; }
        return result;
    };
    mc::ClientOptions options{path("endpoint_directory"), path("secret_key_file"), path("public_key_file"),
        path("server_key_file"), {}, {std::string(mc::features[2])}};
    options.offer_network_v2 = true;
    options.offer_network_observation = true;
    return options;
}

const char* name(mc::ApplyPhase phase) {
    switch (phase) {
        case mc::ApplyPhase::pending: return "pending";
        case mc::ApplyPhase::applying: return "applying";
        case mc::ApplyPhase::applied: return "applied";
        case mc::ApplyPhase::failed: return "failed";
        case mc::ApplyPhase::unavailable: return "unavailable";
        default: return "unknown";
    }
}

const char* name(mc::EthernetRole role) {
    switch (role) {
        case mc::EthernetRole::wan: return "wan";
        case mc::EthernetRole::lan: return "lan";
        default: return "disabled";
    }
}

Json desired_ipv4(const mc::Ethernet& port) {
    if (std::holds_alternative<mc::Dhcp>(port.ipv4)) { return {{"mode", "dhcp"}}; }
    if (const auto* ip = std::get_if<mc::StaticIpv4>(&port.ipv4)) {
        return {{"mode", "static"}, {"address", ip->address}, {"prefix", ip->prefix},
            {"gateway", ip->gateway ? Json(*ip->gateway) : Json(nullptr)},
            {"dns", ip->dns ? Json(*ip->dns) : Json(nullptr)}};
    }
    return {{"mode", "disabled"}};
}

Json runtime_ports(const CapabilitiesResponse& response, const std::string& hardware_hash) {
    if (response.status != 200) { return Json::array(); }
    const auto body = Json::parse(response.body);
    if (body.at("schema_version") != 4 && body.at("schema_version") != 3) { return Json::array(); }
    const auto& snapshot = body.at("snapshot");
    if (snapshot.at("identity").at("profile_hash") != hardware_hash ||
        snapshot.at("provenance").at("simulated") != false) { return Json::array(); }
    return snapshot.at("ports");
}

Json observed_link(const Json& ports, std::string_view id) {
    const auto port = std::find_if(ports.begin(), ports.end(), [&](const Json& item) {
        return item.at("kind") == "ethernet" && item.at("id").get_ref<const std::string&>() == id;
    });
    if (port == ports.end() || port->at("identity_verified") != true || port->at("status_usable") != true) {
        return {{"state", "unavailable"}, {"age_ns", nullptr}, {"admin_up", nullptr}, {"carrier", nullptr}};
    }
    return {{"state", "snapshot"}, {"age_ns", port->at("observation_age_ns")},
        {"admin_up", port->at("admin_up")}, {"carrier", port->at("carrier")}};
}

std::string ipv4_text(const mc::ObservedIpv4Address& address) {
    std::array<char, INET_ADDRSTRLEN> text{};
    if (!::inet_ntop(AF_INET, address.data(), text.data(), text.size())) { throw std::runtime_error("network_ipv4_format"); }
    return text.data();
}

Json render_observation(mc::NetworkObservationView view, const mc::Network& desired,
    const mc::Version& version, const ipc::ProfileHash& profile) {
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    const auto age = [&](std::int64_t sampled) -> Json {
        return sampled >= 0 && sampled <= now ? Json(std::to_string(now - sampled)) : Json(nullptr);
    };
    if (view.snapshot && (view.snapshot->version != version || view.snapshot->hardware != profile ||
        view.snapshot->sampled_ns > now)) { view.snapshot.reset(); }
    if (view.snapshot && now - view.snapshot->sampled_ns >= mc::network_observation_max_age_ns) {
        view.stale_sampled_ns = view.snapshot->sampled_ns;
        view.snapshot.reset();
    }
    if (view.snapshot) {
        mc::expire_network_leases(*view.snapshot);
        if (view.snapshot->ports.empty() && !view.snapshot->dns) { view.snapshot.reset(); }
    }
    auto ports = Json::array();
    Json dns{{"state", "unavailable"}, {"age_ns", nullptr}, {"source_port_id", nullptr}, {"servers", nullptr}};
    if (view.snapshot && view.snapshot->dns) {
        const auto& entry = *view.snapshot->dns;
        if (entry.sampled_ns <= now && now - entry.sampled_ns < mc::network_observation_max_age_ns) {
            auto servers = Json::array();
            for (const auto& server : entry.servers) { servers.push_back(ipv4_text(server)); }
            dns = {{"state", "current"}, {"age_ns", age(entry.sampled_ns)}, {"servers", std::move(servers)},
                {"source_port_id", entry.source_port_id ? Json(*entry.source_port_id) : Json(nullptr)}};
        }
    }
    for (const auto& entry : desired.ports) {
        const mc::ObservedIpv4Port* port = nullptr;
        if (view.snapshot) {
            const auto& rows = view.snapshot->ports;
            const auto match = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == entry.port_id; });
            if (match != rows.end()) { port = &*match; }
        }
        ports.push_back({{"id", entry.port_id}, {"state", port ? "current" : "unavailable"},
            {"address", port && port->address ? Json(ipv4_text(*port->address)) : Json(nullptr)},
            {"prefix", port && port->prefix ? Json(*port->prefix) : Json(nullptr)},
            {"gateway", port && port->gateway ? Json(ipv4_text(*port->gateway)) : Json(nullptr)}});
    }
    return {{"state", view.snapshot ? "current" : view.stale_sampled_ns ? "stale" : "unavailable"},
        {"age_ns", view.snapshot ? age(view.snapshot->sampled_ns) :
            view.stale_sampled_ns ? age(*view.stale_sampled_ns) : Json(nullptr)},
        {"ports", std::move(ports)}, {"dns", std::move(dns)}};
}

CapabilitiesResponse ipc_failure(const ipc::Result<mc::Message>& reply, unsigned version) {
    if (reply.error == ipc::CodecError::deadline_expired) { return network_error(504, "request_deadline", version); }
    if (reply.error == ipc::CodecError::resource_limit) { return network_error(429, "rate_limited", version); }
    if (reply.value) {
        if (const auto* error = std::get_if<mc::Error>(&reply.value->payload)) {
            if (error->code == ipc::ErrorCode::deadline_expired) { return network_error(504, "request_deadline", version); }
            if (error->code == ipc::ErrorCode::busy || error->code == ipc::ErrorCode::resource_limit) {
                return network_error(429, "rate_limited", version);
            }
        }
    }
    return network_error(503, "manager_unavailable", version);
}
}

CapabilitiesResponse network_error(int status, const char* reason, unsigned version) {
    return {status, Json{{"schema_version", version}, {"state", "unavailable"},
        {"snapshot", nullptr}, {"error", reason}}.dump()};
}

NetworkView::NetworkView(const Json& settings) : client_(client_options(settings)) {}

CapabilitiesResponse NetworkView::read(HardwareCapabilities& hardware,
    Clock::time_point deadline, unsigned version) {
    const auto reply = client_.call(mc::GetDesired{mc::ProjectionKind::network, {}}, deadline);
    const auto* desired = reply.successful() ? std::get_if<mc::Desired>(&reply.value->payload) : nullptr;
    if (!desired) { return ipc_failure(reply, version); }
    const auto& owner = desired->owner;
    if (owner.lifecycle != mc::Lifecycle::running || owner.readiness != mc::Readiness::ready || !owner.current) {
        return network_error(503, "manager_unavailable", version);
    }
    const auto& projection = desired->projection;
    const auto digest = mc::projection_digest(projection);
    const auto* v2 = std::get_if<mc::NetworkV2>(&projection.payload);
    const auto* network = v2 ? &v2->ethernet : std::get_if<mc::Network>(&projection.payload);
    if (!network || !digest.successful() || *digest.value != projection.digest) {
        return network_error(503, "projection_unavailable", version);
    }
    const auto profile_hash = ipc::development::health_identity(projection.hardware);
    const auto observed = runtime_ports(hardware.read(), profile_hash);
    auto ports = Json::array();
    for (const auto& port : network->ports) {
        ports.push_back({{"id", port.port_id}, {"role", name(port.role)}, {"desired_ipv4", desired_ipv4(port)},
            {"link", observed_link(observed, port.port_id)}});
    }
    Json observed_ipv4{{"state", "unavailable"}, {"age_ns", nullptr}};
    if (version == 2) {
        mc::NetworkObservationView view;
        const auto now = Clock::now();
        const auto observation_deadline = std::min(now + 120ms, deadline - 25ms);
        if (owner.apply == mc::ApplyPhase::applied && observation_deadline > now) {
            auto actual = client_.call(mc::GetNetworkObservation{*owner.current}, observation_deadline);
            if (actual.successful()) {
                if (auto* update = std::get_if<mc::NetworkObservationView>(&actual.value->payload)) { view = std::move(*update); }
            }
        }
        observed_ipv4 = render_observation(std::move(view), *network, *owner.current, projection.hardware);
    }
    Json snapshot{{"revision", std::to_string(owner.current->revision)},
        {"generation", ipc::development::health_identity(owner.current->generation)},
        {"hardware_profile_hash", profile_hash}, {"apply_phase", name(owner.apply)},
        {"observed_ipv4", std::move(observed_ipv4)}, {"ports", std::move(ports)}};
    return {200, Json{{"schema_version", version}, {"state", "snapshot"},
        {"snapshot", std::move(snapshot)}, {"error", nullptr}}.dump()};
}

}
