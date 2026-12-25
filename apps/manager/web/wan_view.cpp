#include "wan_view.hpp"
#include "strict_json.hpp"

#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <algorithm>

namespace sbk::edge::manager::web {
namespace {
namespace mc = ipc::manager_config;
using Json = nlohmann::json;

mc::ClientOptions options(const Json& value) {
    if (!value.is_object() || value.size() != 4) { throw detail::WebJsonError{}; }
    const auto path = [&](const char* name) {
        const auto text = value.at(name).get<std::string>();
        const std::filesystem::path result(text);
        if (!result.is_absolute() || text.find('\0') != std::string::npos) { throw detail::WebJsonError{}; }
        return result;
    };
    mc::ClientOptions result{path("endpoint_directory"), path("secret_key_file"), path("public_key_file"),
        path("server_key_file"), {}, {std::string(mc::wan_operation_v1)}};
    result.offer_network_v2 = true;
    result.offer_wan_operation = true;
    return result;
}

template<class Bytes> Bytes unhex(std::string_view value) {
    constexpr std::string_view alphabet = "0123456789abcdef";
    Bytes bytes{};
    if (value.size() != bytes.size() * 2) { throw detail::WebJsonError{}; }
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto first = alphabet.find(value[2 * i]), second = alphabet.find(value[2 * i + 1]);
        if (first == alphabet.npos || second == alphabet.npos) { throw detail::WebJsonError{}; }
        bytes[i] = static_cast<std::uint8_t>(16 * first + second);
    }
    if (std::ranges::all_of(bytes, [](auto byte) { return byte == 0; })) { throw detail::WebJsonError{}; }
    return bytes;
}

mc::Ethernet change(std::string_view bytes) {
    const auto root = detail::parse_web_json(bytes);
    if (!root.is_object() || root.size() != 2) { throw detail::WebJsonError{}; }
    mc::Ethernet port{root.at("port_id").get<std::string>(), mc::EthernetRole::wan, {}};
    if (port.port_id.empty() || port.port_id.size() > 64 || !std::ranges::all_of(port.port_id, [](char c) {
        return ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') || ('0' <= c && c <= '9') || c == '-' || c == '_' || c == '.';
    })) { throw detail::WebJsonError{}; }
    const auto& ip = root.at("ipv4");
    if (!ip.is_object()) { throw detail::WebJsonError{}; }
    if (ip.at("mode") == "dhcp" && ip.size() == 1) { port.ipv4 = mc::Dhcp{}; return port; }
    if (ip.at("mode") != "static" || ip.size() != 3U + ip.count("gateway") + ip.count("dns") ||
        !ip.at("prefix").is_number_unsigned()) { throw detail::WebJsonError{}; }
    const auto prefix = ip.at("prefix").get<std::uint64_t>();
    const auto text = [](const Json& field) {
        auto value = field.get<std::string>();
        if (value.empty() || value.size() > 15 || !std::ranges::all_of(value, [](char c) { return ('0' <= c && c <= '9') || c == '.'; })) {
            throw detail::WebJsonError{};
        }
        return value;
    };
    if (prefix < 1 || prefix > 32) { throw detail::WebJsonError{}; }
    mc::StaticIpv4 address{text(ip.at("address")), static_cast<std::uint32_t>(prefix), {}, {}};
    if (ip.contains("gateway")) { address.gateway = text(ip.at("gateway")); }
    if (ip.contains("dns")) {
        const auto& dns = ip.at("dns");
        if (!dns.is_array() || dns.size() > 4) { throw detail::WebJsonError{}; }
        if (!dns.empty()) {
            address.dns.emplace();
            for (const auto& server : dns) { address.dns->push_back(text(server)); }
        }
    }
    port.ipv4 = std::move(address);
    return port;
}

const char* state_name(mc::WanOperationState state) {
    switch (state) {
        using enum mc::WanOperationState;
        case pending: return "pending";
        case saved: return "saved";
        case applying: return "applying";
        case verifying: return "verifying";
        case confirmed: return "confirmed";
        case rolling_back: return "rolling_back";
        case rolled_back: return "rolled_back";
        case recovery_required: return "recovery_required";
        case no_change: return "no_change";
        case rejected: return "rejected";
        case precondition_failed: return "precondition_failed";
        case conflict: return "conflict";
        case unavailable: return "unavailable";
        case missing: return "missing";
    }
    return "unavailable";
}

WanResponse failure(const ipc::Result<mc::Message>& result) {
    if (result.error == ipc::CodecError::deadline_expired) { return wan_error(504, "request_deadline"); }
    if (result.error == ipc::CodecError::resource_limit) { return wan_error(429, "rate_limited"); }
    return wan_error(503, "manager_unavailable");
}
}

WanResponse wan_error(int status, const char* reason) {
    return {status, Json{{"error", reason}}.dump()};
}

WanView::WanView(const Json& settings) : client_(options(settings)) {}

WanResponse WanView::read(std::chrono::steady_clock::time_point deadline) {
    const auto result = client_.call(mc::GetDesired{mc::ProjectionKind::network, {}}, deadline);
    const auto* desired = result.successful() ? std::get_if<mc::Desired>(&result.value->payload) : nullptr;
    if (!desired || !desired->owner.current || desired->owner.lifecycle != mc::Lifecycle::running ||
        desired->owner.readiness != mc::Readiness::ready) { return failure(result); }
    const auto* network = mc::ethernet(desired->projection);
    const auto hash = mc::projection_digest(desired->projection);
    const auto& version = *desired->owner.current;
    const auto tag = mc::wan_etag(version, desired->projection.hardware);
    if (!network || !hash.successful() || *hash.value != desired->projection.digest || !tag.successful()) {
        return wan_error(503, "manager_unavailable");
    }
    const auto port = std::ranges::find(network->ports, mc::EthernetRole::wan, &mc::Ethernet::role);
    if (port == network->ports.end()) { return wan_error(404, "wan_not_configured"); }
    Json ip{{"mode", "dhcp"}};
    if (const auto* address = std::get_if<mc::StaticIpv4>(&port->ipv4)) {
        ip = {{"mode", "static"}, {"address", address->address}, {"prefix", address->prefix}};
        if (address->gateway) { ip["gateway"] = *address->gateway; }
        if (address->dns) { ip["dns"] = *address->dns; }
    }
    return {200, Json{{"port_id", port->port_id}, {"revision", std::to_string(version.revision)},
        {"ipv4", std::move(ip)}}.dump(), "\"" + ipc::development::health_identity(*tag.value) + "\""};
}

WanResponse WanView::operation(std::string account, std::string_view id, std::string_view etag,
    std::string_view json, bool submit, std::chrono::steady_clock::time_point deadline) {
    mc::WanOperationRequest request{};
    try {
        request.operation = unhex<ipc::Uuid>(id);
        request.account = std::move(account);
        if (submit) {
            if (etag.empty()) { return wan_error(428, "if_match_required"); }
            if (etag.size() != 66 || etag.front() != '"' || etag.back() != '"') { throw detail::WebJsonError{}; }
            request.expected_etag = unhex<ipc::ProfileHash>(etag.substr(1, 64));
            request.change = change(json);
        }
    } catch (const detail::WebJsonError&) { return wan_error(400, "bad_request"); }
      catch (const Json::exception&) { return wan_error(400, "bad_request"); }
    const auto result = client_.call(std::move(request), deadline);
    const auto* operation = result.successful() ? std::get_if<mc::WanOperationReply>(&result.value->payload) : nullptr;
    if (!operation) { return failure(result); }
    using enum mc::WanOperationState;
    const auto phase = operation->state;
    if (phase == missing) { return wan_error(404, "operation_missing"); }
    if (phase == unavailable) { return wan_error(503, "wan_unavailable"); }
    if (submit) {
        if (phase == precondition_failed) { return wan_error(412, "revision_mismatch"); }
        if (phase == conflict) { return wan_error(409, "conflict"); }
        if (phase == rejected) { return wan_error(422, "wan_rejected"); }
    }
    const auto key = ipc::development::health_identity(operation->operation);
    const bool in_progress = phase == pending || phase == saved || phase == applying || phase == verifying || phase == rolling_back;
    return {submit && in_progress ? 202 : 200,
        Json{{"operation_id", key}, {"state", state_name(phase)},
            {"candidate_revision", operation->candidate_revision ? Json(std::to_string(*operation->candidate_revision)) : Json(nullptr)},
            {"restored_revision", operation->restored_revision ? Json(std::to_string(*operation->restored_revision)) : Json(nullptr)}}.dump(),
        {}, submit ? std::string(wan_operations) + key : std::string{}};
}

}
