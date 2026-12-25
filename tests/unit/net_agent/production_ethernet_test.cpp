#include "production_ethernet.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>

namespace {
using namespace sbk::edge;
using net_agent::production::PhysicalEthernet;
using Json = nlohmann::json;
namespace ln = platform::linux_net;

class PhysicalEthernetProbe : public testing::Test {
protected:
    std::vector<domain::EthernetPort> ports{
        {"eth_wan", domain::SelectorKind::interface_name, "eth0", true},
        {"eth_lan", domain::SelectorKind::mac_address, "02:00:00:00:00:02", true}};
    Json evidence = Json::array({
        {{"id", "eth_wan"}, {"ifindex", 101}, {"name", "eth0"}, {"mac", "02:00:00:00:00:01"},
            {"bus", "platform"}, {"device", "ff000000.ethernet"}},
        {{"id", "eth_lan"}, {"ifindex", 102}, {"name", "eth1"}, {"mac", "02:00:00:00:00:02"},
            {"bus", "platform"}, {"device", "ff010000.ethernet"}}});
    ln::NetworkState snapshot;

    void SetUp() override {
        for (const auto& row : evidence) {
            auto& id = snapshot.links.emplace_back().identity;
            id.index = row.at("ifindex").get<int>();
            id.name = row.at("name").get<std::string>();
            id.parent_bus = row.at("bus").get<std::string>();
            id.parent_device = row.at("device").get<std::string>();
            id.ethernet = true;
            ether_addr mac{};
            ASSERT_NE(ether_aton_r(row.at("mac").get_ref<const std::string&>().c_str(), &mac), nullptr);
            std::ranges::copy(mac.ether_addr_octet, id.mac.begin());
        }
    }
};

TEST_F(PhysicalEthernetProbe, RechecksPinnedPortsWithoutRequiringCarrier) {
    const PhysicalEthernet proof(evidence, ports);
    EXPECT_TRUE(proof.verified(snapshot));
    snapshot.links[0].up = true;
    EXPECT_TRUE(proof.verified(snapshot));
    ++snapshot.links[0].identity.index;
    EXPECT_FALSE(proof.verified(snapshot));
    --snapshot.links[0].identity.index;
    snapshot.links.erase(snapshot.links.begin());
    EXPECT_FALSE(proof.verified(snapshot));
}

TEST_F(PhysicalEthernetProbe, RejectsVirtualEnslavedAndDuplicateLinks) {
    const PhysicalEthernet proof(evidence, ports);
    auto& wan = snapshot.links[0].identity;
    wan.kind = "veth";
    EXPECT_FALSE(proof.verified(snapshot));
    wan.kind.clear();
    wan.master_index = 3;
    EXPECT_FALSE(proof.verified(snapshot));
    wan.master_index = 0;
    wan.peer_namespace = 7;
    EXPECT_FALSE(proof.verified(snapshot));
    wan.peer_namespace.reset();
    wan.parent_device = "another.device";
    EXPECT_FALSE(proof.verified(snapshot));
    wan.parent_device = evidence[0]["device"].get<std::string>();
    auto duplicate = snapshot.links[0];
    duplicate.identity.index = 103;
    duplicate.identity.name = "imposter";
    snapshot.links.push_back(std::move(duplicate));
    EXPECT_FALSE(proof.verified(snapshot));
}

TEST_F(PhysicalEthernetProbe, RejectsMalformedOrAmbiguousHandoff) {
    auto invalid = evidence;
    invalid[0]["ifindex"] = -1;
    EXPECT_THROW(PhysicalEthernet(invalid, ports), std::runtime_error);
    invalid = evidence;
    invalid[1]["device"] = invalid[0]["device"];
    EXPECT_THROW(PhysicalEthernet(invalid, ports), std::runtime_error);
    invalid = evidence;
    invalid[0]["name"] = "different";
    EXPECT_THROW(PhysicalEthernet(invalid, ports), std::runtime_error);
    invalid = evidence;
    invalid.push_back(invalid[0]);
    EXPECT_THROW(PhysicalEthernet(invalid, ports), std::runtime_error);
}

TEST_F(PhysicalEthernetProbe, WriteRequiresExactRolesAndIpv4OnlyPorts) {
    namespace mc = ipc::manager_config;
    const Json roles{{"wan", "eth_wan"}, {"lan", "eth_lan"}};
    const PhysicalEthernet probe(evidence, ports);
    const PhysicalEthernet writer(evidence, ports, roles);
    net_agent::NetworkPlan plan{{ports[0], {mc::EthernetRole::wan, {}}}, {ports[1], {mc::EthernetRole::lan, {}}}};
    EXPECT_FALSE(probe.admits(plan));
    EXPECT_TRUE(writer.admits(plan));
    EXPECT_FALSE(writer.ready(snapshot));
    for (auto& link : snapshot.links) { link.identity.ipv6_disabled = true; }
    ASSERT_TRUE(writer.ready(snapshot));
    ASSERT_NE(writer.resolve(snapshot, ports[0]), nullptr);
    auto changed = ports[0];
    changed.selector = "eth1";
    EXPECT_EQ(writer.resolve(snapshot, changed), nullptr);
    std::swap(plan[0].desired.role, plan[1].desired.role);
    EXPECT_FALSE(writer.admits(plan));
    snapshot.links[1].identity.name = "other";
    EXPECT_EQ(writer.resolve(snapshot, ports[0]), nullptr);
    auto invalid = roles;
    invalid["lan"] = "eth_wan";
    EXPECT_THROW(PhysicalEthernet(evidence, ports, invalid), std::runtime_error);
}

TEST_F(PhysicalEthernetProbe, ChecksLivePciNicAgainstLauncherSysfsEvidence) {
    const auto* path = std::getenv("SBK_TEST_PHYSICAL_ETHERNET_EVIDENCE");
    if (!path) { GTEST_SKIP() << "requires launcher evidence from a disposable host with a PCI NIC"; }
    std::ifstream input(path);
    ASSERT_TRUE(input);
    const auto actual = Json::parse(input);
    ASSERT_EQ(actual.at("bus"), "pci");
    evidence[0] = actual;
    ports[0].selector = actual.at("name").get<std::string>();
    const auto ns = ln::current_namespace();
    ASSERT_TRUE(ns);
    auto state = ln::NetlinkIpv4(*ns).read([] { return true; });
    ASSERT_TRUE(state);
    // The host exposes one PCI NIC. Supply the other port from the fixture.
    state->links.push_back(snapshot.links[1]);
    EXPECT_TRUE(PhysicalEthernet(evidence, ports).verified(*state));
    evidence[0]["ifindex"] = actual.at("ifindex").get<int>() + 1;
    EXPECT_FALSE(PhysicalEthernet(evidence, ports).verified(*state));
}
} // namespace
