#include "firewall_policy.hpp"

#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/config/site_config.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <utility>

namespace sbk::edge::net_agent {
namespace {
using Json = nlohmann::json;
using Error = FirewallPolicyError;
using platform::linux_net::Ipv4Prefix;

constexpr auto max_local = 32U;
constexpr auto max_forwarding = 32U;
constexpr auto max_protected = 16U;
constexpr auto max_events = 2048U;
constexpr auto max_depth = 5;
constexpr auto max_port_id_bytes = 64U;
constexpr auto ipv4_bits = 32U;

bool lower_ascii(char ch) { return ch >= 'a' && ch <= 'z'; }
bool digit_ascii(char ch) { return ch >= '0' && ch <= '9'; }

bool port_id_valid(std::string_view id) {
    return !id.empty() && id.size() <= max_port_id_bytes && lower_ascii(id.front()) &&
        std::ranges::all_of(id, [](char ch) { return lower_ascii(ch) || digit_ascii(ch) || ch == '_' || ch == '-'; });
}

bool lab_ifname_valid(std::string_view name) {
    return !name.empty() && name.size() <= 15 && name != "lo" && name != "." && name != ".." &&
        std::ranges::all_of(name, [](char ch) {
            return lower_ascii(ch) || (ch >= 'A' && ch <= 'Z') || digit_ascii(ch) || ch == '_' || ch == '-' || ch == '.';
        });
}

std::uint32_t mask(std::uint8_t length) {
    return length == 0 ? 0U : std::numeric_limits<std::uint32_t>::max() << (ipv4_bits - length);
}

bool contains(const FirewallCidr& outer, const FirewallCidr& inner) {
    return outer.prefix_length <= inner.prefix_length && (inner.network & mask(outer.prefix_length)) == outer.network;
}

bool overlaps(const FirewallCidr& a, const FirewallCidr& b) { return contains(a, b) || contains(b, a); }

bool overlaps_any(const FirewallCidr& candidate, std::span<const FirewallCidr> ranges) {
    return std::ranges::any_of(ranges, [&](const auto& range) { return overlaps(candidate, range); });
}

unsigned decimal(std::string_view value, unsigned maximum) {
    if (value.empty() || (value.size() > 1 && value.front() == '0')) { throw Error::invalid_cidr; }
    unsigned number{};
    const auto* end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end || number > maximum) { throw Error::invalid_cidr; }
    return number;
}

FirewallCidr read_cidr(const Json& value) {
    if (!value.is_string()) { throw Error::invalid_format; }
    const std::string_view text = value.get_ref<const std::string&>();
    const auto slash = text.find('/');
    if (slash == text.npos) { throw Error::invalid_cidr; }
    const auto length = static_cast<std::uint8_t>(decimal(text.substr(slash + 1), ipv4_bits));
    auto octets = text.substr(0, slash);
    std::uint32_t address{};
    for (unsigned i = 0; i < 4; ++i) {
        const auto dot = octets.find('.');
        if ((dot == octets.npos) != (i == 3)) { throw Error::invalid_cidr; }
        address = (address << 8U) | decimal(octets.substr(0, dot), 255);
        if (dot != octets.npos) { octets.remove_prefix(dot + 1); }
    }
    if ((address & mask(length)) != address) { throw Error::invalid_cidr; }
    return {address, length};
}

std::optional<FirewallCidr> observed_subnet(const Ipv4Prefix& prefix) {
    if (prefix.length == 0 || prefix.length > 30 || prefix.address[0] == 0 || prefix.address[0] == 127 ||
        prefix.address[0] >= 224) { return {}; }
    std::uint32_t address{};
    for (const auto octet : prefix.address) { address = (address << 8U) | octet; }
    const auto netmask = mask(prefix.length);
    const auto host = address & ~netmask;
    if (host == 0 || host == ~netmask) { return {}; }
    return FirewallCidr{address & netmask, prefix.length};
}

Json read_json(std::string_view text) {
    if (text.find('\0') != text.npos) { throw Error::malformed_json; }
    std::size_t events{};
    std::vector<std::set<std::string>> keys;
    const auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > max_depth || ++events > max_events) { throw Error::too_complex; }
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        if (event == Json::parse_event_t::key || (event == Json::parse_event_t::value && value.is_string())) {
            const auto& string = value.get_ref<const std::string&>();
            if (string.size() > max_port_id_bytes) { throw Error::too_complex; }
            if (event == Json::parse_event_t::key && !keys.back().insert(string).second) { throw Error::duplicate_key; }
        }
        return true;
    };
    return Json::parse(text.begin(), text.end(), callback);
}

void require_members(const Json& object, std::initializer_list<const char*> names) {
    if (!object.is_object() || object.size() != names.size() ||
        !std::ranges::all_of(names, [&](const char* name) { return object.contains(name); })) {
        throw Error::invalid_format;
    }
}

const Json& read_array(const Json& object, const char* name, std::size_t max_entries) {
    const auto& array = object.at(name);
    if (!array.is_array()) { throw Error::invalid_format; }
    if (array.size() > max_entries) { throw Error::entry_limit; }
    return array;
}

std::string read_port_id(const Json& object, const char* field) {
    const auto& id = object.at(field).get_ref<const std::string&>();
    if (!port_id_valid(id)) { throw Error::invalid_binding; }
    return id;
}

FirewallEndpoint read_endpoint(const Json& rule, const char* peer_field) {
    const auto peer = read_cidr(rule.at(peer_field));
    const auto& protocol = rule.at("protocol").get_ref<const std::string&>();
    const auto& port = rule.at("destination_port");
    if ((protocol != "tcp" && protocol != "udp") || !port.is_number_integer() ||
        (!port.is_number_unsigned() && port.get<std::int64_t>() < 0)) { throw Error::invalid_format; }
    const auto number = port.get<std::uint64_t>();
    if (number == 0 || number > std::numeric_limits<std::uint16_t>::max()) { throw Error::invalid_format; }
    return {peer, protocol == "tcp" ? FirewallProtocol::tcp : FirewallProtocol::udp, static_cast<std::uint16_t>(number)};
}

bool conflicts(const FirewallForwardIntent& a, const FirewallForwardIntent& b) {
    return a.masquerade != b.masquerade && a.lan_port_id == b.lan_port_id && a.wan_port_id == b.wan_port_id &&
        a.destination.protocol == b.destination.protocol && a.destination.destination_port == b.destination.destination_port &&
        overlaps(a.source, b.source) && overlaps(a.destination.peer, b.destination.peer);
}

template<class Rule>
void sort_unique(std::vector<Rule>& rules) {
    std::ranges::sort(rules);
    rules.erase(std::unique(rules.begin(), rules.end()), rules.end());
}

struct BoundPort {
    const FirewallPort* port;
    std::optional<FirewallCidr> subnet;
};

using PortIndex = std::map<std::string_view, BoundPort, std::less<>>;

PortIndex index_ports(std::span<const FirewallPort> ports) {
    if (ports.size() > config::site_config_max_ethernet_ports) { throw Error::invalid_topology; }
    PortIndex index;
    std::set<int> indexes;
    std::set<std::string_view> names;
    std::vector<FirewallCidr> subnets;
    bool has_wan = false;
    for (const auto& port : ports) {
        const bool enabled = port.zone == FirewallZone::lan || port.zone == FirewallZone::wan;
        if ((!enabled && port.zone != FirewallZone::disabled) || !port_id_valid(port.port_id) ||
            (!enabled && (port.address || port.dhcp)) ||
            (port.wan_route_ready && (port.zone != FirewallZone::wan || !port.address))) { throw Error::invalid_topology; }
        if (port.zone == FirewallZone::wan && std::exchange(has_wan, true)) { throw Error::invalid_topology; }
        if (enabled || port.ifindex != 0 || !port.ifname.empty()) {
            if (port.ifindex <= 0 || !lab_ifname_valid(port.ifname) ||
                !indexes.insert(port.ifindex).second || !names.insert(port.ifname).second) { throw Error::invalid_topology; }
        }
        std::optional<FirewallCidr> subnet;
        if (port.address) {
            subnet = observed_subnet(*port.address);
            if (!subnet || overlaps_any(*subnet, subnets)) { throw Error::invalid_topology; }
            subnets.push_back(*subnet);
        }
        if (!index.emplace(port.port_id, BoundPort{&port, subnet}).second) { throw Error::invalid_topology; }
    }
    return index;
}

const BoundPort& require_bound_port(const PortIndex& index, std::string_view id) {
    const auto port = index.find(id);
    if (port == index.end() || port->second.port->zone == FirewallZone::disabled) { throw Error::invalid_binding; }
    return port->second;
}

void require_lan_subnet(const BoundPort& port, const FirewallCidr& candidate) {
    if (port.port->dhcp || !port.subnet || !contains(*port.subnet, candidate)) { throw Error::lan_subnet_mismatch; }
}
}  // namespace

std::variant<FirewallPolicy, FirewallPolicyError> FirewallPolicy::parse(std::string_view text) {
    if (text.size() > firewall_policy_max_bytes) { return Error::too_large; }
    try {
        const auto document = read_json(text);
        if (!document.is_object() || !document.contains("schema_version") || !document["schema_version"].is_number_integer()) {
            return Error::invalid_format;
        }
        if (document["schema_version"] != 1) { return Error::unsupported_version; }
        require_members(document, {"schema_version", "local", "forwarding", "protected_destinations"});
        const auto& protected_entries = read_array(document, "protected_destinations", max_protected);
        const auto& local_entries = read_array(document, "local", max_local);
        const auto& forwarding_entries = read_array(document, "forwarding", max_forwarding);

        FirewallPolicy policy;
        policy.protected_.reserve(protected_entries.size());
        for (const auto& range : protected_entries) { policy.protected_.push_back(read_cidr(range)); }
        sort_unique(policy.protected_);

        policy.local_.reserve(local_entries.size());
        for (const auto& rule : local_entries) {
            require_members(rule, {"port_id", "direction", "peer", "protocol", "destination_port"});
            const auto& direction = rule.at("direction").get_ref<const std::string&>();
            if (direction != "input" && direction != "output") { return Error::invalid_format; }
            const auto endpoint = read_endpoint(rule, "peer");
            if (direction == "output" && overlaps_any(endpoint.peer, policy.protected_)) { return Error::protected_overlap; }
            policy.local_.push_back({read_port_id(rule, "port_id"),
                direction == "input" ? FirewallDirection::input : FirewallDirection::output, endpoint});
        }

        policy.forwarding_.reserve(forwarding_entries.size());
        for (const auto& rule : forwarding_entries) {
            require_members(rule, {"lan_port_id", "wan_port_id", "source", "destination", "protocol", "destination_port", "masquerade"});
            const auto endpoint = read_endpoint(rule, "destination");
            if (!rule.at("masquerade").is_boolean()) { return Error::invalid_format; }
            if (overlaps_any(endpoint.peer, policy.protected_)) { return Error::protected_overlap; }
            FirewallForwardIntent intent{read_port_id(rule, "lan_port_id"), read_port_id(rule, "wan_port_id"),
                read_cidr(rule.at("source")), endpoint, rule.at("masquerade").get<bool>()};
            if (intent.lan_port_id == intent.wan_port_id) { return Error::invalid_binding; }
            if (std::ranges::any_of(policy.forwarding_, [&](const auto& prior) { return conflicts(prior, intent); })) {
                return Error::conflicting_nat;
            }
            policy.forwarding_.push_back(std::move(intent));
        }
        auto digest = config::OpenSslProfileHasher{}.digest(text);
        if (!digest) { return Error::internal_error; }
        policy.digest_ = std::move(*digest);
        return policy;
    } catch (Error error) {
        return error;
    } catch (const Json::parse_error&) {
        return Error::malformed_json;
    } catch (const Json::exception&) {
        return Error::invalid_format;
    } catch (const std::bad_alloc&) {
        return Error::internal_error;
    }
}

std::optional<std::vector<FirewallCidr>> protected_prefix_union(
    std::span<const FirewallCidr> previous, std::span<const config::Ipv4Cidr> candidate) {
    if (previous.size() > 2 * max_protected || candidate.size() > max_protected) { return {}; }
    std::vector<FirewallCidr> ranges(previous.begin(), previous.end());
    ranges.reserve(previous.size() + candidate.size());
    for (const auto range : candidate) {
        if (range.prefix_length == 0 || range.prefix_length > ipv4_bits ||
            (range.network & mask(range.prefix_length)) != range.network) { return {}; }
        ranges.push_back({range.network, range.prefix_length});
    }
    std::ranges::sort(ranges);
    std::vector<FirewallCidr> result;
    result.reserve(ranges.size());
    for (const auto range : ranges) {
        // A containing CIDR sorts before every CIDR inside it.
        if (std::ranges::any_of(result, [&](const auto& outer) { return contains(outer, range); })) { continue; }
        if (result.size() == 2 * max_protected) { return {}; }
        result.push_back(range);
    }
    return result;
}

std::variant<CompiledFirewallPolicy, FirewallPolicyError> compile_firewall_policy(
    const FirewallPolicy& policy, std::span<const FirewallPort> ports) {
    try {
        const auto index = index_ports(ports);
        CompiledFirewallPolicy compiled;
        compiled.zones.reserve(index.size());
        for (const auto& [id, binding] : index) {
            const auto& port = *binding.port;
            if (port.zone == FirewallZone::disabled) { continue; }
            compiled.zones.push_back({std::string(id), std::string(port.ifname), port.ifindex, port.zone});
            if (port.zone == FirewallZone::wan && port.dhcp) { compiled.dhcp_wan_ifindex = port.ifindex; }
        }
        compiled.protected_destinations = policy.protected_destinations();
        bool uplink_unready = false;
        compiled.local.reserve(policy.local().size());
        for (const auto& intent : policy.local()) {
            const auto& local = require_bound_port(index, intent.port_id);
            if (intent.direction == FirewallDirection::input && local.port->zone != FirewallZone::lan) { return Error::invalid_binding; }
            if (local.port->zone == FirewallZone::lan) { require_lan_subnet(local, intent.endpoint.peer); }
            uplink_unready |= local.port->zone == FirewallZone::wan && !local.subnet;
            compiled.local.push_back({local.port->ifindex, intent.direction, intent.endpoint});
        }
        compiled.forwarding.reserve(policy.forwarding().size());
        for (const auto& intent : policy.forwarding()) {
            const auto& lan = require_bound_port(index, intent.lan_port_id);
            const auto& wan = require_bound_port(index, intent.wan_port_id);
            if (lan.port->zone != FirewallZone::lan || wan.port->zone != FirewallZone::wan) { return Error::invalid_binding; }
            require_lan_subnet(lan, intent.source);
            uplink_unready |= !wan.port->wan_route_ready;
            compiled.forwarding.push_back({lan.port->ifindex, wan.port->ifindex, intent.source, intent.destination, intent.masquerade});
        }
        if (uplink_unready) { return Error::uplink_unready; }
        sort_unique(compiled.local);
        sort_unique(compiled.forwarding);
        return compiled;
    } catch (Error error) {
        return error;
    } catch (const std::bad_alloc&) {
        return Error::internal_error;
    }
}

FirewallPolicy FirewallPolicy::from_network_v2(const config::NetworkPolicyV2& policy) {
    const auto prefix = [](config::Ipv4Cidr value) { return FirewallCidr{value.network, value.prefix_length}; };
    const auto protocol = [](config::NetworkProtocol value) {
        if (value == config::NetworkProtocol::tcp) { return FirewallProtocol::tcp; }
        if (value == config::NetworkProtocol::udp) { return FirewallProtocol::udp; }
        return FirewallProtocol::icmp_echo;
    };
    FirewallPolicy result;
    for (const auto value : policy.protected_destinations) { result.protected_.push_back(prefix(value)); }
    for (const auto& rule : policy.local) {
        result.local_.push_back({rule.port_id,
            rule.direction == config::LocalFirewallDirection::input ? FirewallDirection::input : FirewallDirection::output,
            {prefix(rule.peer), protocol(rule.protocol), rule.destination_port}});
    }
    for (const auto& rule : policy.forwarding) {
        result.forwarding_.push_back({rule.lan_port_id, rule.wan_port_id, prefix(rule.source),
            {prefix(rule.destination), protocol(rule.protocol), rule.destination_port}, rule.masquerade});
    }
    return result;
}

}  // namespace sbk::edge::net_agent
