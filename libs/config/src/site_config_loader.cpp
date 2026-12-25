#include <sbk_edge/config/site_config_loader.hpp>

#include "site_config_schemas.hpp"

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <exception>
#include <new>
#include <numeric>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;
using Code = SiteConfigDiagnosticCode;
using Outcome = SiteConfigOutcome;

const char* message(Code code) {
    switch (code) {
    case Code::invalid_bundle: return "Supply site.json, network.json and optionally storage.json once each.";
    case Code::invalid_profile: return "A validated hardware profile is required.";
    case Code::unsupported_group: return "This build supports site.json, network.json and storage.json.";
    case Code::unsupported_version: return "This schema version is not enabled for the document.";
    case Code::input_too_large: return "Input or normalized output exceeds the document byte budget.";
    case Code::input_too_complex: return "JSON exceeds the depth, event or decoded string budget.";
    case Code::duplicate_key: return "Duplicate JSON object members are not allowed.";
    case Code::malformed_json: return "Input must be a single valid UTF-8 JSON document.";
    case Code::schema_violation: return "Check the schema types, required fields, exact keys and bounds.";
    case Code::invalid_site_text: return "Site text violates the ID, UTF-8 byte or control-character policy.";
    case Code::invalid_port_binding: return "List every hardware Ethernet port ID exactly once.";
    case Code::invalid_ipv4: return "IPv4 host, prefix, gateway or DNS violates the supported address policy.";
    case Code::invalid_network_topology: return "Multiple WAN ports or overlapping static networks are unsupported.";
    case Code::invalid_cidr: return "Use a canonical IPv4 CIDR with network bits only.";
    case Code::protected_overlap: return "Protected destinations must be disjoint from each other and ordinary network traffic.";
    case Code::invalid_policy_binding: return "The policy requires enabled port IDs with compatible roles and source subnets.";
    case Code::invalid_ipsec: return "Check the tunnel bindings, protected destinations, identities and peer reachability.";
    case Code::invalid_vpn_acl: return "VPN rules require a tunnel and must stay within the bound gateway, LAN and remote selectors.";
    case Code::conflicting_nat: return "Overlapping ordinary forwarding rules must agree on masquerade.";
    }
    return "Invalid configuration.";
}
void add(SiteConfigLoadResult& result, Code code, std::string location) {
    if (result.diagnostics.size() < site_config_max_diagnostics) {
        result.diagnostics.push_back({code, std::move(location), message(code)});
    }
}
SiteConfigLoadResult failure(Outcome outcome, Code code, std::string location) {
    SiteConfigLoadResult result{outcome, {}, nullptr};
    add(result, code, std::move(location));
    return result;
}
struct ParseRejection { Code code; };

Json parse(std::string_view bytes, std::size_t& events) {
    if (bytes.find('\0') != bytes.npos) { throw ParseRejection{Code::malformed_json}; }
    std::vector<std::unordered_set<std::string>> keys;
    const auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > site_config_max_depth || ++events > site_config_max_events) {
            throw ParseRejection{Code::input_too_complex};
        }
        if (event == Json::parse_event_t::object_start) {
            keys.emplace_back();
        } else if (event == Json::parse_event_t::key) {
            const auto& key = value.get_ref<const std::string&>();
            if (key.size() > site_config_max_string_bytes) { throw ParseRejection{Code::input_too_complex}; }
            if (!keys.back().insert(key).second) { throw ParseRejection{Code::duplicate_key}; }
        } else if (event == Json::parse_event_t::object_end) {
            keys.pop_back();
        } else if (event == Json::parse_event_t::value && value.is_string() &&
                   value.get_ref<const std::string&>().size() > site_config_max_string_bytes) {
            throw ParseRejection{Code::input_too_complex};
        }
        return true;
    };
    return Json::parse(bytes.begin(), bytes.end(), callback);
}

class SchemaErrors final : public nlohmann::json_schema::error_handler {
public:
    SchemaErrors(SiteConfigLoadResult& result, std::string location)
        : result_(result), location_(std::move(location)) {}
    void error(const Json::json_pointer&, const Json&, const std::string&) override {
        // Upstream pointers/messages can contain unknown keys and values.
        // Deliberately retain only an allowlisted document name.
        add(result_, Code::schema_violation, location_);
    }
private:
    SiteConfigLoadResult& result_;
    std::string location_;
};

bool ascii_alphanumeric(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}
bool site_text(const std::string& text, std::size_t limit, bool nonblank) {
    if (text.size() > limit || std::any_of(text.begin(), text.end(), [](unsigned char ch) {
        return ch < 32 || ch == 127;
    })) { return false; }
    return !nonblank || std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch != ' '; });
}
std::optional<SiteConfig> site_config(Json& document, SiteConfigLoadResult& result) {
    SiteConfig site;
    if (!document.at("site_id").is_null()) {
        site.site_id = document.at("site_id").get<std::string>();
        const auto& id = *site.site_id;
        if (id.empty() || id.size() > 64 || !ascii_alphanumeric(static_cast<unsigned char>(id.front())) ||
            !std::all_of(id.begin(), id.end(), [](unsigned char ch) {
                return ascii_alphanumeric(ch) || ch == '_' || ch == '-';
            })) {
            add(result, Code::invalid_site_text, "site.json/site_id");
            return std::nullopt;
        }
    }
    site.display_name = document.at("display_name").get<std::string>();
    if (!site_text(site.display_name, 128, true)) {
        add(result, Code::invalid_site_text, "site.json/display_name");
        return std::nullopt;
    }
    if (document.contains("description")) {
        auto description = document.at("description").get<std::string>();
        if (!site_text(description, 512, false)) {
            add(result, Code::invalid_site_text, "site.json/description");
            return std::nullopt;
        }
        if (description.empty()) { document.erase("description"); }
        else { site.description = std::move(description); }
    }
    return site;
}

std::optional<std::uint32_t> ipv4_number(std::string_view text) {
    std::uint32_t address = 0;
    std::size_t start = 0;
    for (unsigned octet = 0; octet < 4; ++octet) {
        const auto dot = text.find('.', start);
        if ((octet == 3) != (dot == std::string_view::npos)) { return std::nullopt; }
        const auto end = dot == std::string_view::npos ? text.size() : dot;
        const auto size = end - start;
        if (size == 0 || size > 3 || (size > 1 && text[start] == '0')) { return std::nullopt; }
        std::uint32_t value = 0;
        for (auto index = start; index < end; ++index) {
            if (text[index] < '0' || text[index] > '9') { return std::nullopt; }
            value = value * 10U + static_cast<std::uint32_t>(text[index] - '0');
        }
        if (value > 255) { return std::nullopt; }
        address = (address << 8U) | value;
        start = end + 1;
    }
    return address;
}
std::optional<std::uint32_t> ipv4(std::string_view text) {
    auto address = ipv4_number(text);
    if (!address) { return std::nullopt; }
    const auto first = *address >> 24U;
    if (first == 0 || first == 127 || first >= 224) { return std::nullopt; }
    return address;
}
bool subnet_host(std::uint32_t address, std::uint32_t mask) {
    const auto host = address & ~mask;
    return host != 0 && host != ~mask;
}
struct Subnet { std::uint32_t first; std::uint32_t last; };

std::optional<NetworkConfig> network_config(Json& document, const domain::HardwareProfile* profile,
                                           SiteConfigLoadResult& result) {
    auto& entries = document.at("ethernet");
    if (profile && entries.size() != profile->inventory().ethernet_ports.size()) {
        add(result, Code::invalid_port_binding, "network.json/ethernet");
        return std::nullopt;
    }
    NetworkConfig network;
    network.ethernet.reserve(entries.size());
    std::unordered_set<std::string_view> seen;
    seen.reserve(entries.size());
    std::vector<Subnet> subnets;
    bool has_wan = false;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];
        const auto location = "network.json/ethernet/" + std::to_string(index);
        const auto& id = entry.at("port_id").get_ref<const std::string&>();
        if (!seen.insert(id).second || (profile && std::ranges::none_of(profile->inventory().ethernet_ports, [&](const auto& port) {
                return port.id == id;
            }))) {
            add(result, Code::invalid_port_binding, location + "/port_id");
            return std::nullopt;
        }
        const auto role = entry.at("role").get<std::string>();
        EthernetConfig port{id, EthernetRole::disabled, std::nullopt};
        if (role == "disabled") { network.ethernet.push_back(std::move(port)); continue; }
        port.role = role == "wan" ? EthernetRole::wan : EthernetRole::lan;
        if (port.role == EthernetRole::wan) {
            if (has_wan) {
                add(result, Code::invalid_network_topology, location + "/role");
                return std::nullopt;
            }
            has_wan = true;
        }
        const auto& ip = entry.at("ipv4");
        port.ipv4 = Ipv4Config{};
        if (ip.at("mode") == "static") {
            const auto address = ipv4(ip.at("address").get_ref<const std::string&>());
            if (!ip.at("prefix_length").is_number_integer() || ip.at("prefix_length") < 1 || ip.at("prefix_length") > 30) {
                add(result, Code::schema_violation, location + "/ipv4/prefix_length");
                return std::nullopt;
            }
            const auto prefix = ip.at("prefix_length").get<unsigned>();
            const std::uint32_t mask = UINT32_MAX << (32U - prefix);
            if (!address || !subnet_host(*address, mask)) {
                add(result, Code::invalid_ipv4, location + "/ipv4/address");
                return std::nullopt;
            }
            StaticIpv4Config config{ip.at("address").get<std::string>(), static_cast<std::uint8_t>(prefix), {}, {}};
            if (ip.contains("gateway")) {
                config.gateway = ip.at("gateway").get<std::string>();
                const auto gateway = ipv4(*config.gateway);
                if (port.role != EthernetRole::wan || !gateway || !subnet_host(*gateway, mask) ||
                    *gateway == *address || (*gateway & mask) != (*address & mask)) {
                    add(result, Code::invalid_ipv4, location + "/ipv4/gateway");
                    return std::nullopt;
                }
            }
            if (ip.contains("dns")) {
                config.dns.emplace();
                for (const auto& resolver : ip.at("dns")) {
                    const auto& text = resolver.get_ref<const std::string&>();
                    if (!ipv4(text)) {
                        add(result, Code::invalid_ipv4, location + "/ipv4/dns");
                        return std::nullopt;
                    }
                    config.dns->push_back(text);
                }
            }
            const Subnet subnet{*address & mask, *address | ~mask};
            if (std::any_of(subnets.begin(), subnets.end(), [&](const auto& prior) {
                    return subnet.first <= prior.last && prior.first <= subnet.last;
                })) {
                add(result, Code::invalid_network_topology, location + "/ipv4");
                return std::nullopt;
            }
            subnets.push_back(subnet);
            port.ipv4->mode = Ipv4Mode::static_address;
            port.ipv4->static_config = std::move(config);
        }
        network.ethernet.push_back(std::move(port));
    }
    seen.clear();
    std::vector<std::size_t> order(entries.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](auto a, auto b) { return network.ethernet[a].port_id < network.ethernet[b].port_id; });
    Json sorted = Json::array();
    sorted.get_ref<Json::array_t&>().reserve(order.size());
    std::vector<EthernetConfig> typed;
    typed.reserve(order.size());
    for (const auto index : order) {
        sorted.push_back(std::move(entries[index]));
        typed.push_back(std::move(network.ethernet[index]));
    }
    entries = std::move(sorted);
    network.ethernet = std::move(typed);
    return network;
}

struct PolicyRejection { Code code; const char* location; };
constexpr char protected_path[] = "network.json/firewall/protected_destinations";
constexpr char local_path[] = "network.json/firewall/local";
constexpr char forward_path[] = "network.json/firewall/forwarding";
constexpr char vpn_acl_path[] = "network.json/firewall/vpn_acl";
constexpr char ipsec_path[] = "network.json/ipsec";

std::uint32_t cidr_mask(unsigned prefix) {
    return prefix == 0 ? 0U : UINT32_MAX << (32U - prefix);
}
bool contains(Ipv4Cidr outer, Ipv4Cidr inner) {
    return outer.prefix_length <= inner.prefix_length && (inner.network & cidr_mask(outer.prefix_length)) == outer.network;
}
bool overlaps(Ipv4Cidr left, Ipv4Cidr right) {
    return contains(left, right) || contains(right, left);
}
bool overlaps_any(Ipv4Cidr prefix, std::span<const Ipv4Cidr> ranges) {
    return std::ranges::any_of(ranges, [&](auto range) { return overlaps(prefix, range); });
}
Ipv4Cidr read_cidr(const Json& value, const char* location) {
    const std::string_view text = value.get_ref<const std::string&>();
    const auto slash = text.find('/');
    if (slash == text.npos) { throw PolicyRejection{Code::invalid_cidr, location}; }
    const auto address = ipv4_number(text.substr(0, slash));
    const auto digits = text.substr(slash + 1);
    unsigned prefix{};
    const auto end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, prefix);
    if (!address || parsed.ec != std::errc{} || parsed.ptr != end || prefix > 32 ||
        (digits.size() > 1 && digits.front() == '0') || (*address & cidr_mask(prefix)) != *address) {
        throw PolicyRejection{Code::invalid_cidr, location};
    }
    return {*address, static_cast<std::uint8_t>(prefix)};
}
const StaticIpv4Config* static_ipv4(const EthernetConfig& port) {
    return port.ipv4 && port.ipv4->static_config ? &*port.ipv4->static_config : nullptr;
}
Ipv4Cidr subnet(const StaticIpv4Config& config) {
    // The v1/v2 Ethernet validator has already checked the address and prefix.
    return {*ipv4(config.address) & cidr_mask(config.prefix_length), config.prefix_length};
}
const EthernetConfig& policy_port(const NetworkConfig& network, const std::string& id, const char* location,
                                  std::optional<EthernetRole> role = std::nullopt) {
    const auto port = std::ranges::lower_bound(network.ethernet, id, {}, &EthernetConfig::port_id);
    if (port == network.ethernet.end() || port->port_id != id || port->role == EthernetRole::disabled ||
        (role && port->role != *role)) {
        throw PolicyRejection{Code::invalid_policy_binding, location};
    }
    return *port;
}
NetworkProtocol protocol(const Json& value) {
    if (value == "tcp") { return NetworkProtocol::tcp; }
    if (value == "udp") { return NetworkProtocol::udp; }
    return NetworkProtocol::icmp_echo;
}
std::uint16_t service_port(const Json& value, const char* location) {
    // Draft 7 also accepts integral floating-point numbers as integer.
    if (!value.is_number_integer()) { throw PolicyRejection{Code::schema_violation, location}; }
    return value.get<std::uint16_t>();
}
VpnDirection vpn_direction(const Json& value) {
    if (value == "gateway_input") { return VpnDirection::gateway_input; }
    if (value == "gateway_output") { return VpnDirection::gateway_output; }
    if (value == "lan_to_peer") { return VpnDirection::lan_to_peer; }
    return VpnDirection::peer_to_lan;
}
auto optional_string(const Json& object, const char* key) -> std::optional<std::string> {
    const auto field = object.find(key);
    if (field == object.end()) { return std::nullopt; }
    return field->get<std::string>();
}

template <typename Decode>
auto normalize_policy_set(Json& array, Decode decode) {
    using Item = decltype(decode(std::declval<const Json&>()));
    using Entry = std::pair<Item, Json>;
    std::vector<Entry> entries;
    entries.reserve(array.size());
    for (auto& value : array) {
        auto item = decode(value);
        entries.emplace_back(std::move(item), std::move(value));
    }
    std::ranges::sort(entries, {}, &Entry::first);
    std::vector<Item> result;
    result.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        array[i] = std::move(entries[i].second);
        result.push_back(std::move(entries[i].first));
    }
    return result;
}

IpsecConfig read_ipsec(const Json& value, const NetworkConfig& network, std::span<const Ipv4Cidr> protected_ranges) {
    IpsecConfig tunnel{
        value.at("enabled").get<bool>(), value.at("tunnel_id").get<std::string>(),
        value.at("wan_port_id").get<std::string>(), value.at("lan_port_id").get<std::string>(),
        value.at("peer_ipv4").get<std::string>(), value.at("local_identity").get<std::string>(),
        value.at("remote_identity").get<std::string>(), optional_string(value, "credential_ref"),
        optional_string(value, "trust_ref"), IpsecProposalProfile::ikev2_aes256gcm_sha256_ecp256};
    const auto& wan = policy_port(network, tunnel.wan_port_id, ipsec_path, EthernetRole::wan);
    const auto& lan = policy_port(network, tunnel.lan_port_id, ipsec_path, EthernetRole::lan);
    const auto peer = ipv4(tunnel.peer_ipv4);
    if (protected_ranges.empty() || !static_ipv4(lan) || !peer || tunnel.local_identity == tunnel.remote_identity) {
        throw PolicyRejection{Code::invalid_ipsec, ipsec_path};
    }
    const Ipv4Cidr peer_host{*peer, 32};
    if (overlaps_any(peer_host, protected_ranges) || std::ranges::any_of(network.ethernet, [&](const auto& port) {
            const auto* address = static_ipv4(port);
            return port.role == EthernetRole::lan && address && contains(subnet(*address), peer_host);
        })) {
        throw PolicyRejection{Code::invalid_ipsec, ipsec_path};
    }
    if (const auto* address = static_ipv4(wan)) {
        const auto wan_subnet = subnet(*address);
        const bool on_link = contains(wan_subnet, peer_host);
        if (*peer == *ipv4(address->address) || (on_link && !subnet_host(*peer, cidr_mask(wan_subnet.prefix_length))) ||
            (!on_link && !address->gateway)) {
            throw PolicyRejection{Code::invalid_ipsec, ipsec_path};
        }
    }
    return tunnel;
}

NetworkPolicyV2 policy_v2(Json& document, const NetworkConfig& network) {
    constexpr std::array reserved{Ipv4Cidr{0x00000000U, 8}, Ipv4Cidr{0x7f000000U, 8}, Ipv4Cidr{0xe0000000U, 3}};
    auto& firewall = document.at("firewall");
    NetworkPolicyV2 policy;
    std::vector<Ipv4Cidr> prohibited(reserved.begin(), reserved.end());
    for (const auto& port : network.ethernet) {
        if (const auto* address = static_ipv4(port)) { prohibited.push_back(subnet(*address)); }
    }
    policy.protected_destinations = normalize_policy_set(firewall.at("protected_destinations"), [&](const Json& value) {
        const auto range = read_cidr(value, protected_path);
        if (overlaps_any(range, prohibited)) { throw PolicyRejection{Code::protected_overlap, protected_path}; }
        prohibited.push_back(range);
        return range;
    });
    if (const auto& ipsec = document.at("ipsec"); !ipsec.is_null()) {
        policy.ipsec = read_ipsec(ipsec, network, policy.protected_destinations);
    }
    policy.local = normalize_policy_set(firewall.at("local"), [&](const Json& value) {
        const auto& port = policy_port(network, value.at("port_id").get_ref<const std::string&>(), local_path);
        const auto peer = read_cidr(value.at("peer"), local_path);
        if (overlaps_any(peer, policy.protected_destinations)) { throw PolicyRejection{Code::protected_overlap, local_path}; }
        return LocalFirewallRule{port.port_id, value.at("direction") == "input" ? LocalFirewallDirection::input :
            LocalFirewallDirection::output, peer, protocol(value.at("protocol")),
            service_port(value.at("destination_port"), local_path)};
    });
    policy.forwarding = normalize_policy_set(firewall.at("forwarding"), [&](const Json& value) {
        const auto& wan = policy_port(network, value.at("wan_port_id").get_ref<const std::string&>(), forward_path, EthernetRole::wan);
        const auto& lan = policy_port(network, value.at("lan_port_id").get_ref<const std::string&>(), forward_path, EthernetRole::lan);
        const auto source = read_cidr(value.at("source"), forward_path);
        const auto destination = read_cidr(value.at("destination"), forward_path);
        const auto* address = static_ipv4(lan);
        if (!address || !contains(subnet(*address), source)) {
            throw PolicyRejection{Code::invalid_policy_binding, forward_path};
        }
        if (overlaps_any(destination, policy.protected_destinations)) {
            throw PolicyRejection{Code::protected_overlap, forward_path};
        }
        return ForwardFirewallRule{lan.port_id, wan.port_id, source, destination, protocol(value.at("protocol")),
            service_port(value.at("destination_port"), forward_path), value.at("masquerade").get<bool>()};
    });
    for (auto first = policy.forwarding.begin(); first != policy.forwarding.end(); ++first) {
        if (std::ranges::any_of(first + 1, policy.forwarding.end(), [&](const auto& other) {
                return first->lan_port_id == other.lan_port_id && first->wan_port_id == other.wan_port_id &&
                    first->protocol == other.protocol && first->destination_port == other.destination_port &&
                    first->masquerade != other.masquerade && overlaps(first->source, other.source) &&
                    overlaps(first->destination, other.destination);
            })) {
            throw PolicyRejection{Code::conflicting_nat, forward_path};
        }
    }
    policy.vpn_acl = normalize_policy_set(firewall.at("vpn_acl"), [&](const Json& value) {
        if (!policy.ipsec) { throw PolicyRejection{Code::invalid_vpn_acl, vpn_acl_path}; }
        const auto& lan = policy_port(network, policy.ipsec->lan_port_id, vpn_acl_path, EthernetRole::lan);
        const auto& address = *static_ipv4(lan);
        const auto direction = vpn_direction(value.at("direction"));
        const auto source = read_cidr(value.at("source"), vpn_acl_path);
        const auto destination = read_cidr(value.at("destination"), vpn_acl_path);
        const bool incoming = direction == VpnDirection::gateway_input || direction == VpnDirection::peer_to_lan;
        const bool gateway = direction == VpnDirection::gateway_input || direction == VpnDirection::gateway_output;
        const auto local = gateway ? Ipv4Cidr{*ipv4(address.address), 32} : subnet(address);
        const auto remote = incoming ? source : destination;
        if (!contains(local, incoming ? destination : source) ||
            !std::ranges::any_of(policy.protected_destinations, [&](auto prefix) { return contains(prefix, remote); })) {
            throw PolicyRejection{Code::invalid_vpn_acl, vpn_acl_path};
        }
        VpnAclRule rule{direction, source, destination, protocol(value.at("protocol")), std::nullopt};
        if (value.contains("destination_port")) {
            rule.destination_port = service_port(value.at("destination_port"), vpn_acl_path);
        }
        return rule;
    });
    return policy;
}
}  // namespace

bool valid_network_v2_projection(std::string_view bytes) {
    if (bytes.size() > network_document_max_bytes) { return false; }
    static const auto validator = [] {
        nlohmann::json_schema::json_validator result;
        result.set_root_schema(Json::parse(detail::network_v2_schema));
        return result;
    }();
    try {
        std::size_t events{};
        auto document = parse(bytes, events);
        SiteConfigLoadResult result{Outcome::invalid, {}, nullptr};
        SchemaErrors errors(result, "network.json");
        validator.validate(document, errors);
        if (!result.diagnostics.empty() || !document.at("schema_version").is_number_integer()) { return false; }
        const auto network = network_config(document, nullptr, result);
        if (!network) { return false; }
        (void)policy_v2(document, *network);
        return true;
    } catch (const ParseRejection&) { return false; }
      catch (const PolicyRejection&) { return false; }
      catch (const Json::exception&) { return false; }
}

struct SiteConfigLoader::Impl {
    nlohmann::json_schema::json_validator site_validator;
    nlohmann::json_schema::json_validator network_validator;
    nlohmann::json_schema::json_validator storage_validator;
    std::optional<nlohmann::json_schema::json_validator> network_v2_validator;
    explicit Impl(NetworkSchemaSupport support) {
        site_validator.set_root_schema(Json::parse(detail::site_schema));
        network_validator.set_root_schema(Json::parse(detail::network_schema));
        storage_validator.set_root_schema(Json::parse(detail::storage_schema));
        if (support == NetworkSchemaSupport::v1_and_v2) {
            network_v2_validator.emplace();
            network_v2_validator->set_root_schema(Json::parse(detail::network_v2_schema));
        }
    }
};
ValidatedSiteBundle::ValidatedSiteBundle(SiteConfig site, NetworkConfig network, StorageConfig storage,
    std::vector<SiteConfigDocument> documents, std::string hardware_profile_digest)
    : site_(std::move(site)), network_(std::move(network)), storage_(storage), documents_(std::move(documents)),
      hardware_profile_digest_(std::move(hardware_profile_digest)) {}
SiteConfigLoader::SiteConfigLoader() : SiteConfigLoader(NetworkSchemaSupport::v1_only) {}
SiteConfigLoader::SiteConfigLoader(NetworkSchemaSupport support) : impl_(std::make_unique<Impl>(support)) {}
SiteConfigLoader::~SiteConfigLoader() = default;

SiteConfigLoadResult SiteConfigLoader::load(std::span<const SiteConfigInput> documents,
    std::shared_ptr<const domain::HardwareProfile> hardware_profile) const {
    try {
        if (!hardware_profile) { return failure(Outcome::invalid, Code::invalid_profile, "<bundle>"); }
        // Reject unbounded caller lists before scanning them; no input names are copied.
        if (documents.size() > 8) { return failure(Outcome::capacity, Code::input_too_complex, "<bundle>"); }
        std::optional<std::string_view> site_bytes;
        std::optional<std::string_view> network_bytes;
        std::optional<std::string_view> storage_bytes;
        for (const auto& input : documents) {
            if (input.name != "site.json" && input.name != "network.json" && input.name != "storage.json") {
                return failure(Outcome::unsupported, Code::unsupported_group, "<bundle>");
            }
            auto& target = input.name == "site.json" ? site_bytes : input.name == "network.json" ? network_bytes : storage_bytes;
            if (target) { return failure(Outcome::invalid, Code::invalid_bundle, "<bundle>"); }
            target = input.bytes;
            const auto limit = input.name == "site.json" ? site_document_max_bytes :
                input.name == "network.json" ? network_document_max_bytes : storage_document_max_bytes;
            if (input.bytes.size() > limit) {
                return failure(Outcome::capacity, Code::input_too_large, std::string(input.name));
            }
        }
        if (!site_bytes || !network_bytes) { return failure(Outcome::invalid, Code::invalid_bundle, "<bundle>"); }
        std::size_t events = 0;
        Json site_document;
        Json network_document;
        Json storage_document;
        std::string_view parsing_name = "site.json";
        try {
            site_document = parse(*site_bytes, events);
            parsing_name = "network.json";
            network_document = parse(*network_bytes, events);
            if (storage_bytes) {
                parsing_name = "storage.json";
                storage_document = parse(*storage_bytes, events);
            }
        } catch (const ParseRejection& rejection) {
            const auto outcome = rejection.code == Code::input_too_complex ? Outcome::capacity : Outcome::invalid;
            return failure(outcome, rejection.code, std::string(parsing_name));
        } catch (const Json::exception&) {
            return failure(Outcome::invalid, Code::malformed_json, std::string(parsing_name));
        }
        bool network_v2 = false;
        for (const auto& item : {std::pair{"site.json", &site_document}, std::pair{"network.json", &network_document},
                std::pair{"storage.json", &storage_document}}) {
            const auto& document = *item.second;
            if (document.is_object() && document.contains("schema_version")) {
                if (!document.at("schema_version").is_number_integer()) {
                    return failure(Outcome::invalid, Code::schema_violation, item.first);
                }
                if (document.at("schema_version") == 1) { continue; }
                network_v2 = item.second == &network_document && document.at("schema_version") == 2 && impl_->network_v2_validator.has_value();
                if (!network_v2) {
                    return failure(Outcome::unsupported, Code::unsupported_version, item.first);
                }
            }
        }
        SiteConfigLoadResult result{Outcome::invalid, {}, nullptr};
        SchemaErrors site_errors(result, "site.json");
        SchemaErrors network_errors(result, "network.json");
        // Schemas are embedded and have only local refs. No remote resolver/default insertion.
        impl_->site_validator.validate(site_document, site_errors);
        const auto& network_validator = network_v2 ? *impl_->network_v2_validator : impl_->network_validator;
        network_validator.validate(network_document, network_errors);
        if (storage_bytes) {
            SchemaErrors storage_errors(result, "storage.json");
            impl_->storage_validator.validate(storage_document, storage_errors);
        }
        if (!result.diagnostics.empty()) { return result; }
        auto site = site_config(site_document, result);
        if (!site) { return result; }
        auto network = network_config(network_document, hardware_profile.get(), result);
        if (!network) { return result; }
        if (network_v2) {
            try {
                network->policy_v2 = policy_v2(network_document, *network);
            } catch (const PolicyRejection& rejection) {
                return failure(Outcome::invalid, rejection.code, rejection.location);
            }
        }
        std::vector<SiteConfigDocument> normalized{
            {"network.json", "sbk.config.network", network_v2 ? "2" : "1", network_document.dump(2) + '\n'},
            {"site.json", "sbk.config.site", "1", site_document.dump(2) + '\n'}
        };
        StorageConfig storage;
        if (storage_bytes) {
            const auto& stores = storage_document.at("stores");
            const auto volume = [&](const char* key, StorageVolume fallback) {
                if (!stores.contains(key)) { return fallback; }
                return stores.at(key).at("volume") == "sd_data" ? StorageVolume::sd_data : StorageVolume::emmc_userdata;
            };
            storage = {volume("history", storage.history), volume("outbox", storage.outbox), volume("journal", storage.journal)};
            normalized.push_back({"storage.json", "sbk.config.storage", "1", storage_document.dump(2) + '\n'});
        }
        if (normalized[0].bytes.size() > network_document_max_bytes || normalized[1].bytes.size() > site_document_max_bytes ||
            (storage_bytes && normalized.back().bytes.size() > storage_document_max_bytes)) {
            return failure(Outcome::capacity, Code::input_too_large, "<bundle>");
        }
        result.bundle = std::shared_ptr<const ValidatedSiteBundle>(new ValidatedSiteBundle(
            std::move(*site), std::move(*network), storage, std::move(normalized), hardware_profile->sha256()));
        result.outcome = Outcome::valid;
        return result;
    } catch (const std::bad_alloc&) {
        return {Outcome::internal_error, {}, nullptr};
    } catch (const std::exception&) {
        // Do not relay library exceptions or misclassify internal failures as no-change.
        return {Outcome::internal_error, {}, nullptr};
    }
}
}  // namespace sbk::edge::config
