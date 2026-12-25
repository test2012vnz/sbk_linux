#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <limits>
#include <time.h>
#include <sbk_edge/config/site_config_loader.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <charconv>
#include <set>
#include <stdexcept>

namespace sbk::edge::ipc::manager_config {
Result<ProfileHash> wan_etag(const Version& version, const ProfileHash& hardware) noexcept {
    try {
        // JSON array gives fixed field order and disambiguates lengths.
        const auto bytes = nlohmann::json::array({"sbk.wan.etag.v1", version.store, version.binding,
            version.epoch, version.revision, version.generation, hardware}).dump();
        return polling_document_digest(bytes);
    } catch (...) { return {{}, CodecError::invalid_message}; }
}
Result<ProfileHash> polling_document_digest(std::string_view bytes) noexcept {
    ProfileHash hash{};
    unsigned length{};
    if (bytes.empty() || bytes.size() > 16U * 1024U ||
        EVP_Digest(bytes.data(), bytes.size(), hash.data(), &length, EVP_sha256(), nullptr) != 1 || length != hash.size()) {
        return {{}, CodecError::invalid_message};
    }
    return {hash, {}};
}
namespace {
using Json = nlohmann::json;
void check(bool condition) {
    if (!condition) { throw std::invalid_argument("invalid projection"); }
}
bool token(std::string_view s, bool upper) {
    const auto alnum = [upper](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (upper && c >= 'A' && c <= 'Z');
    };
    return !s.empty() && s.size() <= 64 && alnum(s.front()) &&
        std::all_of(s.begin(), s.end(), [&](char c) { return alnum(c) || c == '-' || c == '_'; });
}
bool safe_text(std::string_view text, std::size_t cap) {
    return text.size() <= cap && std::none_of(text.begin(), text.end(), [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 32U || byte == 127U;
    });
}
std::uint32_t ipv4(std::string_view s) {
    std::uint32_t value{};
    for (int i = 0; i < 4; ++i) {
        const auto dot = s.find('.');
        const auto part = s.substr(0, dot);
        unsigned n{};
        check(!part.empty() && part.size() <= 3 && (part.size() == 1 || part.front() != '0') && ((dot == s.npos) == (i == 3)));
        const auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), n);
        check(ec == std::errc{} && end == part.data() + part.size() && n <= 255);
        value = (value << 8U) | n;
        if (i < 3) { s.remove_prefix(dot + 1); }
    }
    const auto first = value >> 24U;
    check(first != 0 && first != 127 && first < 224);
    return value;
}
Json network_json(const Network& network) {
    check(network.ports.size() <= 64);
    std::vector<const Ethernet*> sorted;
    for (const auto& port : network.ports) { sorted.push_back(&port); }
    std::sort(sorted.begin(), sorted.end(), [](auto a, auto b) { return a->port_id < b->port_id; });
    auto ports = Json::array();
    unsigned wan = 0;
    std::string_view previous;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> subnets;
    for (const auto* port : sorted) {
        check(token(port->port_id, false) && port->port_id.front() >= 'a' &&
            port->port_id.front() <= 'z' && port->port_id != previous);
        previous = port->port_id;
        Json entry{{"port_id", port->port_id}};
        switch (port->role) {
        case EthernetRole::disabled:
            check(std::holds_alternative<std::monostate>(port->ipv4));
            entry["role"] = "disabled"; break;
        case EthernetRole::wan:
        case EthernetRole::lan:
            if (port->role == EthernetRole::wan) { check(++wan <= 1); }
            entry["role"] = port->role == EthernetRole::wan ? "wan" : "lan";
            if (std::holds_alternative<Dhcp>(port->ipv4)) {
                entry["ipv4"] = {{"mode", "dhcp"}};
            } else if (const auto* ip = std::get_if<StaticIpv4>(&port->ipv4)) {
                check(ip->prefix >= 1 && ip->prefix <= 30);
                const auto address = ipv4(ip->address);
                const auto mask = UINT32_MAX << (32U - ip->prefix);
                const auto first = address & mask, last = address | ~mask;
                check(address != first && address != last);
                for (const auto& [a, b] : subnets) { check(last < a || first > b); }
                subnets.emplace_back(first, last);
                Json cfg{{"mode", "static"}, {"address", ip->address}, {"prefix_length", ip->prefix}};
                if (ip->gateway) {
                    const auto gateway = ipv4(*ip->gateway);
                    check(port->role == EthernetRole::wan && gateway > first && gateway < last && gateway != address);
                    cfg["gateway"] = *ip->gateway;
                }
                if (ip->dns) {
                    check(ip->dns->size() <= 4);
                    std::set<std::uint32_t> seen;
                    for (const auto& dns : *ip->dns) { check(seen.insert(ipv4(dns)).second); }
                    cfg["dns"] = *ip->dns;
                }
                entry["ipv4"] = std::move(cfg);
            } else { check(false); }
            break;
        default: check(false);
        }
        ports.push_back(std::move(entry));
    }
    return {{"schema_version", 1}, {"ethernet", std::move(ports)}};
}
std::string cidr(config::Ipv4Cidr prefix) {
    return std::to_string(prefix.network >> 24U) + '.' + std::to_string((prefix.network >> 16U) & 255U) +
        '.' + std::to_string((prefix.network >> 8U) & 255U) + '.' + std::to_string(prefix.network & 255U) +
        '/' + std::to_string(prefix.prefix_length);
}
std::string_view protocol(config::NetworkProtocol value) {
    constexpr std::array names{"tcp", "udp", "icmp_echo"};
    return names.at(static_cast<std::size_t>(value));
}
template<class Rule, class Encode>
Json canonical_rules(const std::vector<Rule>& rules, std::size_t cap, Encode encode) {
    check(rules.size() <= cap);
    std::vector<const Rule*> sorted;
    sorted.reserve(rules.size());
    for (const auto& rule : rules) { sorted.push_back(&rule); }
    std::ranges::sort(sorted, [](const auto* a, const auto* b) { return *a < *b; });
    auto out = Json::array();
    for (const auto* rule : sorted) { out.push_back(encode(*rule)); }
    return out;
}
Json ipsec_json(const config::IpsecConfig& tunnel) {
    check(tunnel.proposal_profile == config::IpsecProposalProfile::ikev2_aes256gcm_sha256_ecp256);
    for (const auto* id : {&tunnel.tunnel_id, &tunnel.wan_port_id, &tunnel.lan_port_id}) { check(token(*id, false)); }
    if (tunnel.credential_ref) { check(token(*tunnel.credential_ref, false)); }
    if (tunnel.trust_ref) { check(token(*tunnel.trust_ref, false)); }
    check(tunnel.peer_ipv4.size() <= 15 && tunnel.local_identity.size() <= 253 && tunnel.remote_identity.size() <= 253);
    Json out{{"enabled", tunnel.enabled}, {"tunnel_id", tunnel.tunnel_id}, {"wan_port_id", tunnel.wan_port_id},
        {"lan_port_id", tunnel.lan_port_id}, {"peer_ipv4", tunnel.peer_ipv4}, {"local_identity", tunnel.local_identity},
        {"remote_identity", tunnel.remote_identity}, {"proposal_profile", "ikev2-aes256gcm-sha256-ecp256"}};
    if (tunnel.credential_ref) { out["credential_ref"] = *tunnel.credential_ref; }
    if (tunnel.trust_ref) { out["trust_ref"] = *tunnel.trust_ref; }
    return out;
}
Json network_json(const NetworkV2& value) {
    auto out = network_json(value.ethernet);
    out["schema_version"] = 2;
    const auto& policy = value.policy;
    out["firewall"] = {
        {"protected_destinations", canonical_rules(policy.protected_destinations, 16, cidr)},
        {"local", canonical_rules(policy.local, 32, [](const auto& rule) {
            constexpr std::array names{"input", "output"};
            check(token(rule.port_id, false));
            return Json{{"port_id", rule.port_id}, {"direction", names.at(static_cast<std::size_t>(rule.direction))},
                {"peer", cidr(rule.peer)}, {"protocol", protocol(rule.protocol)}, {"destination_port", rule.destination_port}};
        })},
        {"forwarding", canonical_rules(policy.forwarding, 32, [](const auto& rule) {
            check(token(rule.lan_port_id, false) && token(rule.wan_port_id, false));
            return Json{{"lan_port_id", rule.lan_port_id}, {"wan_port_id", rule.wan_port_id}, {"source", cidr(rule.source)},
                {"destination", cidr(rule.destination)}, {"protocol", protocol(rule.protocol)},
                {"destination_port", rule.destination_port}, {"masquerade", rule.masquerade}};
        })},
        {"vpn_acl", canonical_rules(policy.vpn_acl, 32, [](const auto& rule) {
            constexpr std::array names{"gateway_input", "gateway_output", "lan_to_peer", "peer_to_lan"};
            Json out{{"direction", names.at(static_cast<std::size_t>(rule.direction))}, {"source", cidr(rule.source)},
                {"destination", cidr(rule.destination)}, {"protocol", protocol(rule.protocol)}};
            if (rule.destination_port) { out["destination_port"] = *rule.destination_port; }
            return out;
        })}
    };
    out["ipsec"] = policy.ipsec ? ipsec_json(*policy.ipsec) : Json(nullptr);
    check(config::valid_network_v2_projection(out.dump(2) + '\n'));
    return out;
}
}
ProjectionKind kind(const Projection& p) noexcept {
    return std::holds_alternative<Site>(p.payload) ? ProjectionKind::site : ProjectionKind::network;
}
const Network* ethernet(const Projection& p) noexcept {
    if (const auto* v2 = std::get_if<NetworkV2>(&p.payload)) { return &v2->ethernet; }
    return std::get_if<Network>(&p.payload);
}
void expire_network_leases(NetworkObservation& observation) noexcept {
    constexpr auto ns_per_second = 1'000'000'000LL;
    timespec clock{};
    const bool usable = ::clock_gettime(CLOCK_BOOTTIME, &clock) == 0 && clock.tv_sec >= 0 &&
        clock.tv_sec < std::numeric_limits<std::int64_t>::max() / ns_per_second;
    const auto now = usable ? clock.tv_sec * ns_per_second + clock.tv_nsec : 0;
    std::erase_if(observation.ports, [&](const auto& port) {
        return port.lease_until_boot_ns && (!usable || *port.lease_until_boot_ns <= now);
    });
    if (observation.dns && observation.dns->source_port_id &&
        std::none_of(observation.ports.begin(), observation.ports.end(), [&](const auto& port) {
            return port.id == *observation.dns->source_port_id;
        })) { observation.dns.reset(); }
}
std::string_view required_reply_feature(const Payload& payload) noexcept {
    if (std::holds_alternative<WanOperationReply>(payload)) { return wan_operation_v1; }
    if (std::holds_alternative<NetworkPolicyProofAck>(payload)) { return network_policy_proof_v1; }
    if (std::holds_alternative<NetworkObservationView>(payload) ||
        std::holds_alternative<NetworkObservationAck>(payload)) { return network_observed_v1; }
    if (const auto* branch=std::get_if<BranchReply>(&payload)) { return source_maintenance_action(branch->action)?source_maintenance_v1:config_branches_v1; }
    if (std::holds_alternative<ArchiveCatalogReply>(payload)) { return archive_catalog_v1; }
    if (std::holds_alternative<AlarmView>(payload) || std::holds_alternative<AlarmAckReply>(payload)) { return mx05_alarms_v1; }
    if (const auto* catalog = std::get_if<ConfigCatalog>(&payload)) {
        if (catalog->inventory) { return storage_inventory_v1; }
        return catalog->owner == CatalogOwner::time_policy ? time_policy_catalog_v1 : config_catalog_read_v1;
    }
    if (std::holds_alternative<TimeStatus>(payload)) { return time_read_v1; }
    if (std::holds_alternative<PollingConfig>(payload) || std::holds_alternative<PollingReceiptAck>(payload)) { return polling_v1; }
    if (std::holds_alternative<CredentialBundleReply>(payload)) { return credential_delivery_v1; }
    if (std::holds_alternative<CredentialBundleAckReply>(payload)) { return credential_delivery_v1; }
    if (const auto* read = std::get_if<Desired>(&payload);
        read && std::holds_alternative<NetworkV2>(read->projection.payload)) { return desired_network_v2; }
    if (const auto* apply = std::get_if<ApplyDelivery>(&payload);
        apply && apply->delivery && std::holds_alternative<NetworkV2>(apply->delivery->projection.payload)) { return apply_network_v2; }
    return {};
}
Result<ProfileHash> projection_digest(const Projection& p) noexcept {
    try {
        check(std::any_of(p.hardware.begin(), p.hardware.end(), [](auto x) { return x != 0; }));
        std::string hardware;
        constexpr char digits[] = "0123456789abcdef";
        for (auto byte : p.hardware) { hardware.push_back(digits[byte >> 4U]); hardware.push_back(digits[byte & 15U]); }
        Json payload;
        std::string_view profile = "manager.site.v1";
        unsigned version = 1;
        if (const auto* site = std::get_if<Site>(&p.payload)) {
            check(site->display_name.find_first_not_of(' ') != std::string::npos && safe_text(site->display_name, 128));
            if (site->site_id) { check(token(*site->site_id, true)); }
            payload = {{"schema_version", 1}, {"site_id", site->site_id ? Json(*site->site_id) : Json(nullptr)}, {"display_name", site->display_name}};
            if (site->description) {
                check(safe_text(*site->description, 512));
                payload["description"] = *site->description;
            }
        } else if (const auto* network = std::get_if<Network>(&p.payload)) {
            profile = "manager.network.v1";
            payload = network_json(*network);
        } else {
            profile = "manager.network.v2";
            version = 2;
            payload = network_json(std::get<NetworkV2>(p.payload));
        }
        Json root{{"hardware_profile_sha256", hardware}, {"payload", std::move(payload)},
            {"projection_profile", profile}, {"schema_version", version}};
        const auto bytes = root.dump(2) + '\n';
        ProfileHash hash{};
        unsigned size{};
        check(EVP_Digest(bytes.data(), bytes.size(), hash.data(), &size, EVP_sha256(), nullptr) == 1 && size == hash.size());
        return {hash, {}};
    } catch (const std::bad_alloc&) { return {{}, CodecError::allocation_failed}; }
      catch (...) { return {{}, CodecError::invalid_message}; }
}
bool matches_inventory(const Projection& p, const ProfileHash& hash, std::span<const std::string> ports) noexcept {
    const auto digest = projection_digest(p);
    if (p.hardware != hash || !digest.successful() || *digest.value != p.digest) { return false; }
    const auto* network = ethernet(p);
    if (!network) { return true; }
    return network->ports.size() == ports.size() && std::all_of(network->ports.begin(), network->ports.end(), [&](const auto& port) {
        return std::count(ports.begin(), ports.end(), port.port_id) == 1;
    });
}
}
