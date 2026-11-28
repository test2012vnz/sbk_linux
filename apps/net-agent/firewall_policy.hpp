#pragma once

#include <sbk_edge/ipc/manager_config/types.hpp>
#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace sbk::edge::net_agent {

inline constexpr std::size_t firewall_policy_max_bytes = 16U * 1024U;

enum class FirewallPolicyError {
    too_large, too_complex, malformed_json, duplicate_key, invalid_format, unsupported_version,
    entry_limit, invalid_cidr, protected_overlap, conflicting_nat, invalid_topology, invalid_binding,
    lan_subnet_mismatch, uplink_unready, internal_error
};

enum class FirewallProtocol { tcp, udp, icmp_echo };
enum class FirewallDirection { input, output };

struct FirewallCidr {
    // Numeric IPv4 network in network-byte significance, independent of host endianness.
    std::uint32_t network{};
    std::uint8_t prefix_length{};
    auto operator<=>(const FirewallCidr&) const = default;
};

[[nodiscard]] std::optional<std::vector<FirewallCidr>> protected_prefix_union(
    std::span<const FirewallCidr> previous, std::span<const config::Ipv4Cidr> candidate);

struct FirewallEndpoint {
    FirewallCidr peer;
    FirewallProtocol protocol{};
    std::uint16_t destination_port{};
    auto operator<=>(const FirewallEndpoint&) const = default;
};

struct FirewallLocalIntent {
    std::string port_id;
    FirewallDirection direction{};
    FirewallEndpoint endpoint;
    auto operator<=>(const FirewallLocalIntent&) const = default;
};

struct FirewallForwardIntent {
    std::string lan_port_id, wan_port_id;
    FirewallCidr source;
    FirewallEndpoint destination;
    bool masquerade{};
    auto operator<=>(const FirewallForwardIntent&) const = default;
};

class FirewallPolicy {
public:
    [[nodiscard]] static std::variant<FirewallPolicy, FirewallPolicyError> parse(std::string_view);
    [[nodiscard]] static FirewallPolicy from_network_v2(const config::NetworkPolicyV2&);
    [[nodiscard]] const std::string& digest() const noexcept { return digest_; }
    [[nodiscard]] const std::vector<FirewallLocalIntent>& local() const noexcept { return local_; }
    [[nodiscard]] const std::vector<FirewallForwardIntent>& forwarding() const noexcept { return forwarding_; }
    [[nodiscard]] const std::vector<FirewallCidr>& protected_destinations() const noexcept { return protected_; }

private:
    FirewallPolicy() = default;
    std::string digest_;
    std::vector<FirewallLocalIntent> local_;
    std::vector<FirewallForwardIntent> forwarding_;
    std::vector<FirewallCidr> protected_;
};

using FirewallZone = ipc::manager_config::EthernetRole;

// Borrowed descriptions of links resolved and verified by the caller. Compiled policy owns its bindings.
struct FirewallPort {
    std::string_view port_id, ifname;
    int ifindex{};
    FirewallZone zone{FirewallZone::disabled};
    std::optional<platform::linux_net::Ipv4Prefix> address;
    bool dhcp{};
    bool wan_route_ready{};
};

struct FirewallZoneBinding {
    std::string port_id, ifname;
    int ifindex{};
    FirewallZone zone{FirewallZone::disabled};
    bool operator==(const FirewallZoneBinding&) const = default;
};

struct FirewallLocalRule {
    int ifindex{};
    FirewallDirection direction{};
    FirewallEndpoint endpoint;
    auto operator<=>(const FirewallLocalRule&) const = default;
};

struct FirewallForwardRule {
    int lan_ifindex{}, wan_ifindex{};
    FirewallCidr source;
    FirewallEndpoint destination;
    bool masquerade{};
    auto operator<=>(const FirewallForwardRule&) const = default;
};

struct IkeUnderlay {
    int wan_ifindex{};
    FirewallCidr local, peer;
    bool operator==(const IkeUnderlay&) const = default;
};

struct VpnFirewallPolicy {
    FirewallZoneBinding xfrm;
    int lan_ifindex{};
    std::vector<config::VpnAclRule> acl;
    bool operator==(const VpnFirewallPolicy&) const = default;
};

// Explicit allows and guard inputs. An empty allowlist grants no ordinary network flows.
struct CompiledFirewallPolicy {
    std::vector<FirewallZoneBinding> zones;
    std::vector<FirewallLocalRule> local;
    std::vector<FirewallForwardRule> forwarding;
    std::vector<FirewallCidr> protected_destinations;
    std::optional<int> dhcp_wan_ifindex;
    std::optional<IkeUnderlay> ike;
    std::optional<VpnFirewallPolicy> vpn;
    bool operator==(const CompiledFirewallPolicy&) const = default;
};

[[nodiscard]] std::variant<CompiledFirewallPolicy, FirewallPolicyError> compile_firewall_policy(
    const FirewallPolicy&, std::span<const FirewallPort>);

}  // namespace sbk::edge::net_agent
