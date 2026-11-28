#include "firewall_policy.hpp"
#include "nftables_lab.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>

namespace {
namespace na = sbk::edge::net_agent;
using sbk::edge::platform::linux_net::Ipv4Prefix;
using Error = na::FirewallPolicyError;
using Zone = na::FirewallZone;
using Json = nlohmann::json;

std::string fixture(std::string_view filename) {
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/tests/fixtures/config/net-agent/" + std::string(filename),
                        std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

Json rules() { return Json::parse(fixture("nt03-firewall-v1.json")); }

na::FirewallPolicy parsed(const Json& document) { return std::get<na::FirewallPolicy>(na::FirewallPolicy::parse(document.dump())); }

std::array<na::FirewallPort, 2> topology() {
    return {{{"eth_wan", "labeth0", 13, Zone::wan, Ipv4Prefix{{192, 0, 2, 2}, 24}, false, true},
             {"eth_lan", "labeth1", 17, Zone::lan, Ipv4Prefix{{198, 51, 100, 2}, 24}, false, false}}};
}

TEST(NetAgentFirewallPolicy, ProtectedGuardBoundsCanonicalUnionAcrossRevisions) {
    using sbk::edge::config::Ipv4Cidr;
    std::vector<Ipv4Cidr> narrow;
    std::vector<Ipv4Cidr> wider;
    for (std::uint32_t index = 0; index < 16; ++index) {
        const auto start = 0x0a000000U + index * 8;
        narrow.push_back({start, 32});
        wider.push_back({start, 31});
    }
    auto guard = na::protected_prefix_union({}, narrow);
    ASSERT_TRUE(guard);
    for (const auto length : {std::uint8_t{31}, std::uint8_t{30}, std::uint8_t{29}}) {
        for (auto& range : wider) { range.prefix_length = length; }
        const auto next = na::protected_prefix_union(*guard, wider);
        ASSERT_TRUE(next);
        ASSERT_EQ(next->size(), 16U);
        EXPECT_EQ(next->front(), (na::FirewallCidr{0x0a000000U, length}));
        EXPECT_EQ(next->back(), (na::FirewallCidr{0x0a000078U, length}));
        guard = next;
    }

    for (auto& range : narrow) { range.network += 0x100U; }
    const auto full = na::protected_prefix_union(*guard, narrow);
    ASSERT_TRUE(full);
    ASSERT_EQ(full->size(), 32U);
    const std::array extra{Ipv4Cidr{0x0a001000U, 32}};
    EXPECT_FALSE(na::protected_prefix_union(*full, extra));
    EXPECT_EQ(na::protected_prefix_union(*full, wider), full);
}

TEST(NetAgentFirewallPolicy, GateWriteBudgetFitsTheSampledAuthorization) {
    using namespace std::chrono_literals;
    EXPECT_FALSE(na::firewall_gate_timing(1449ms));
    const auto near = na::firewall_gate_timing(1450ms);
    ASSERT_TRUE(near);
    EXPECT_EQ(near->ttl, 1s);
    EXPECT_EQ(near->write_budget, 250ms);
    const auto two_seconds = na::firewall_gate_timing(2450ms);
    ASSERT_TRUE(two_seconds);
    EXPECT_EQ(two_seconds->ttl, 2s);
    EXPECT_EQ(two_seconds->write_budget, 250ms);
    const auto normal = na::firewall_gate_timing(2950ms);
    ASSERT_TRUE(normal);
    EXPECT_EQ(normal->ttl, 2s);
    EXPECT_EQ(normal->write_budget, 750ms);
}

TEST(NetAgentFirewallPolicy, EmptyAllowListsRequireNoWanAndExposeNoOrdinaryFlows) {
    const auto input = fixture("nt03-firewall-deny-v1.json");
    const auto policy = std::get<na::FirewallPolicy>(na::FirewallPolicy::parse(input));
    EXPECT_EQ(policy.digest().size(), 64U);
    const auto changed_bytes = std::get<na::FirewallPolicy>(na::FirewallPolicy::parse(input + " "));
    EXPECT_NE(changed_bytes.digest(), policy.digest());
    EXPECT_EQ(std::get<na::CompiledFirewallPolicy>(na::compile_firewall_policy(policy, {})), na::CompiledFirewallPolicy{});

    auto ports = topology();
    ports.front() = {"eth_wan", {}, 0, Zone::disabled, {}, false, false};
    const auto compiled = std::get<na::CompiledFirewallPolicy>(na::compile_firewall_policy(policy, ports));
    ASSERT_EQ(compiled.zones.size(), 1U);
    EXPECT_EQ(compiled.zones.front().ifindex, 17);
    EXPECT_TRUE(compiled.forwarding.empty());
    EXPECT_TRUE(compiled.local.empty());
    EXPECT_FALSE(compiled.dhcp_wan_ifindex);
}

TEST(NetAgentFirewallPolicy, BindsLocalForwardingNatAndProtectedDestinationsByStableIds) {
    const auto policy = std::get<na::FirewallPolicy>(na::FirewallPolicy::parse(fixture("nt03-firewall-v1.json")));
    const auto compiled = std::get<na::CompiledFirewallPolicy>(na::compile_firewall_policy(policy, topology()));
    ASSERT_EQ(compiled.zones.size(), 2U);
    EXPECT_EQ(compiled.zones.front().port_id, "eth_lan");
    EXPECT_EQ(compiled.zones.front().ifname, "labeth1");
    EXPECT_EQ(compiled.protected_destinations, (std::vector<na::FirewallCidr>{{0xcb007180, 25}}));
    ASSERT_EQ(compiled.local.size(), 2U);
    EXPECT_EQ(compiled.local[0], (na::FirewallLocalRule{13, na::FirewallDirection::output,
        {{0xc0000235, 32}, na::FirewallProtocol::udp, 53}}));
    EXPECT_EQ(compiled.local[1], (na::FirewallLocalRule{17, na::FirewallDirection::input,
        {{0xc6336400, 24}, na::FirewallProtocol::tcp, 8443}}));
    ASSERT_EQ(compiled.forwarding.size(), 1U);
    EXPECT_EQ(compiled.forwarding.front(), (na::FirewallForwardRule{17, 13, {0xc6336400, 24},
        {{0xcb00710a, 32}, na::FirewallProtocol::tcp, 443}, true}));
}

TEST(NetAgentFirewallPolicy, MultipleLansKeepDistinctBindingsAndCompileDeterministically) {
    const auto base = topology();
    std::array ports{base[0], base[1], na::FirewallPort{"other_lan", "extra.3", 19, Zone::lan,
        Ipv4Prefix{{198, 51, 101, 2}, 24}, false, false}};
    auto document = rules();
    auto extra = document["forwarding"].front();
    extra["lan_port_id"] = "other_lan";
    extra["source"] = "198.51.101.128/25";
    extra["masquerade"] = false;
    document["forwarding"].push_back(extra);
    const auto first = std::get<na::CompiledFirewallPolicy>(na::compile_firewall_policy(parsed(document), ports));
    ASSERT_EQ(first.forwarding.size(), 2U);
    EXPECT_EQ(first.forwarding.back().lan_ifindex, 19);
    EXPECT_FALSE(first.forwarding.back().masquerade);
    std::ranges::reverse(ports);
    std::ranges::reverse(document["forwarding"]);
    std::ranges::reverse(document["local"]);
    document["forwarding"].push_back(extra);
    const auto second = std::get<na::CompiledFirewallPolicy>(na::compile_firewall_policy(parsed(document), ports));
    EXPECT_EQ(first, second);
}

TEST(NetAgentFirewallPolicy, DhcpBootstrapIsBoundBeforeAddressButOrdinaryFlowsNeedReadiness) {
    auto ports = topology();
    ports.front().dhcp = true;
    ports.front().address.reset();
    ports.front().wan_route_ready = false;
    auto document = rules();
    document["local"].erase(1);
    auto result = na::compile_firewall_policy(parsed(document), ports);
    EXPECT_EQ(std::get<Error>(result), Error::uplink_unready);
    auto invalid = rules();
    invalid["forwarding"][0]["lan_port_id"] = "unknown";
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(parsed(invalid), ports)), Error::invalid_binding);
    document["forwarding"].clear();
    result = na::compile_firewall_policy(parsed(document), ports);
    EXPECT_EQ(std::get<na::CompiledFirewallPolicy>(result).dhcp_wan_ifindex, 13);

    ports.front().address = Ipv4Prefix{{192, 0, 2, 42}, 24};
    ports.front().wan_route_ready = true;
    result = na::compile_firewall_policy(parsed(rules()), ports);
    ASSERT_TRUE(std::holds_alternative<na::CompiledFirewallPolicy>(result));
    EXPECT_EQ(std::get<na::CompiledFirewallPolicy>(result).forwarding.size(), 1U);
}

TEST(NetAgentFirewallPolicy, RejectsWrongZoneUnknownDisabledAndUnusableLanSubnet) {
    auto document = rules();
    auto ports = topology();
    document["local"][0]["port_id"] = "unknown";
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(parsed(document), ports)), Error::invalid_binding);
    document["local"][0]["port_id"] = "eth_wan";
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(parsed(document), ports)), Error::invalid_binding);
    ports.front() = {"eth_wan", "labeth0", 13, Zone::disabled, {}, false, false};
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(parsed(rules()), ports)), Error::invalid_binding);

    ports = topology();
    document = rules();
    document["forwarding"][0]["source"] = "198.51.100.0/23";
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(parsed(document), ports)), Error::lan_subnet_mismatch);
    ports.back().dhcp = true;
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(parsed(rules()), ports)), Error::lan_subnet_mismatch);
}

TEST(NetAgentFirewallPolicy, RejectsAliasedBindingsAndOverlappingEffectiveAddresses) {
    auto ports = topology();
    const auto policy = parsed(rules());
    ports.back().ifindex = ports.front().ifindex;
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(policy, ports)), Error::invalid_topology);
    ports = topology();
    ports.back().ifname = ports.front().ifname;
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(policy, ports)), Error::invalid_topology);
    ports = topology();
    ports.back().ifname = "lo";
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(policy, ports)), Error::invalid_topology);
    ports = topology();
    ports.back().zone = Zone::wan;
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(policy, ports)), Error::invalid_topology);
    ports = topology();
    ports.front().address = Ipv4Prefix{{198, 51, 100, 42}, 24};
    EXPECT_EQ(std::get<Error>(na::compile_firewall_policy(policy, ports)), Error::invalid_topology);
}

TEST(NetAgentFirewallPolicy, ProtectedCidrsRejectOverlappingDirectBothInAndOutOfNat) {
    auto document = rules();
    document["forwarding"][0]["destination"] = "203.0.113.0/24";
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::protected_overlap);
    document["forwarding"][0]["masquerade"] = false;
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::protected_overlap);
    document = rules();
    document["local"][1]["peer"] = "203.0.113.128/32";
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::protected_overlap);
    document["local"][1]["peer"] = "203.0.113.127/32";
    EXPECT_TRUE(std::holds_alternative<na::FirewallPolicy>(na::FirewallPolicy::parse(document.dump())));
}

TEST(NetAgentFirewallPolicy, ConflictingNatCannotDependOnRuleOrder) {
    auto document = rules();
    auto conflicting = document["forwarding"][0];
    conflicting["source"] = "198.51.100.128/25";
    conflicting["masquerade"] = false;
    document["forwarding"].push_back(conflicting);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::conflicting_nat);
    std::ranges::reverse(document["forwarding"]);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::conflicting_nat);
    document["forwarding"][0]["destination_port"] = 444;
    EXPECT_TRUE(std::holds_alternative<na::FirewallPolicy>(na::FirewallPolicy::parse(document.dump())));
}

TEST(NetAgentFirewallPolicy, RejectsDuplicateDecodedKeyBadJsonAndWrongVersion) {
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(R"({"schema_version":1,"schema_versio\u006e":1})")), Error::duplicate_key);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse("{\"local\":")), Error::malformed_json);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(std::string("{}\0{}", 5))), Error::malformed_json);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(R"({"schema_version":2})")), Error::unsupported_version);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(R"({"schema_version":1.0})")), Error::invalid_format);
    auto document = rules();
    document["forwarding"][0]["masquerade"] = 1;
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::invalid_format);
    document = rules();
    document["local"][0]["unexpected"] = false;
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::invalid_format);
}

TEST(NetAgentFirewallPolicy, EnforcesCanonicalIpv4AndPortNumberBoundaries) {
    auto document = rules();
    for (const auto* cidr : {"203.0.113.9/24", "203.0.113.001/32", "203.0.113.9/032", "203.0.113.9/33", "300.0.0.0/8", "::/0", "0.0.0.1/0"}) {
        SCOPED_TRACE(cidr);
        document["forwarding"][0]["destination"] = cidr;
        EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::invalid_cidr);
    }
    document["forwarding"][0]["destination"] = std::string("203.0.113.9\0/32", 15);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::invalid_cidr);
    document = rules();
    for (const auto& port : {Json(0), Json(-1), Json(65536), Json(53.0), Json(std::numeric_limits<std::uint64_t>::max())}) {
        document["local"][1]["destination_port"] = port;
        EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(document.dump())), Error::invalid_format);
    }
    document["local"][1]["destination_port"] = 65535;
    EXPECT_TRUE(std::holds_alternative<na::FirewallPolicy>(na::FirewallPolicy::parse(document.dump())));
}

TEST(NetAgentFirewallPolicy, EnforcesExactFileEntryAndNestingBudgets) {
    auto input = fixture("nt03-firewall-deny-v1.json");
    input.resize(na::firewall_policy_max_bytes, ' ');
    EXPECT_TRUE(std::holds_alternative<na::FirewallPolicy>(na::FirewallPolicy::parse(input)));
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(input + " ")), Error::too_large);
    EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse("[[[[[[[0]]]]]]]")), Error::too_complex);

    auto document = rules();
    document["local"] = std::vector(32, Json(document["local"][0]));
    document["forwarding"] = std::vector(32, Json(document["forwarding"][0]));
    document["protected_destinations"] = std::vector(16, Json("203.0.113.128/25"));
    EXPECT_TRUE(std::holds_alternative<na::FirewallPolicy>(na::FirewallPolicy::parse(document.dump())));
    for (const auto* key : {"local", "forwarding", "protected_destinations"}) {
        auto oversized = document;
        oversized[key].push_back(Json(oversized[key].front()));
        EXPECT_EQ(std::get<Error>(na::FirewallPolicy::parse(oversized.dump())), Error::entry_limit);
    }
}
}  // namespace
