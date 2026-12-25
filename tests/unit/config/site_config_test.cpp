#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/config/site_config_loader.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::config;
using Json = nlohmann::json;
using Outcome = SiteConfigOutcome;
using Code = SiteConfigDiagnosticCode;

std::string fixture(std::string_view name) {
    const auto path = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/site" / name;
    std::ifstream input(path, std::ios::binary);
    if (!input) { throw std::runtime_error("Cannot open site-config test fixture."); }
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
std::shared_ptr<const domain::HardwareProfile> profile(std::size_t count = 2) {
    auto bytes = fixture("lab-2eth.hardware.json");
    if (count != 2) {
        auto hardware = Json::parse(bytes);
        hardware["ethernet_ports"] = Json::array();
        for (std::size_t index = 0; index < count; ++index) {
            const auto id = index == 0 ? "eth_wan" : "eth_" + std::to_string(index);
            hardware["ethernet_ports"].push_back({{"id", id}, {"required", true},
                {"match", {{"name", "labeth" + std::to_string(index)}}}});
        }
        bytes = hardware.dump();
    }
    const auto loaded = HardwareConfigLoader{}.load_profile_text(bytes);
    if (!loaded.valid()) { throw std::runtime_error("Invalid lab hardware fixture."); }
    return loaded.profile;
}
class SiteConfigTest : public testing::Test {
protected:
    SiteConfigLoader loader;
    std::shared_ptr<const domain::HardwareProfile> hardware = profile();
    Json site = Json::parse(fixture("site.json"));
    Json network = Json::parse(fixture("network-2eth.json"));
    SiteConfigLoadResult load_text(std::string_view site_text, std::string_view network_text) {
        const std::array inputs{SiteConfigInput{"site.json", site_text}, SiteConfigInput{"network.json", network_text}};
        return loader.load(inputs, hardware);
    }
    SiteConfigLoadResult load() { return load_text(site.dump(), network.dump()); }
    Json& wan() { return network["ethernet"][0]; }
    Json& lan() { return network["ethernet"][1]; }
    Json& static_wan(std::string address = "192.0.2.10", unsigned prefix = 24) {
        wan()["ipv4"] = {{"mode", "static"}, {"address", std::move(address)}, {"prefix_length", prefix}};
        return wan()["ipv4"];
    }
    void expect_failure(const SiteConfigLoadResult& result, Outcome outcome) {
        EXPECT_EQ(result.outcome, outcome);
        EXPECT_FALSE(result.valid());
        EXPECT_FALSE(result.bundle);
        ASSERT_FALSE(result.diagnostics.empty());
        EXPECT_LE(result.diagnostics.size(), site_config_max_diagnostics);
        for (const auto& diagnostic : result.diagnostics) {
            EXPECT_LE(diagnostic.location.size(), 128);
            EXPECT_LE(diagnostic.message.size(), 160);
        }
    }
};

TEST_F(SiteConfigTest, GoldenBytesLabelsAndTypedView) {
    const auto result = load();
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.diagnostics.empty());
    const auto& bundle = *result.bundle;
    EXPECT_EQ(bundle.hardware_profile_digest(), hardware->sha256());
    EXPECT_FALSE(bundle.site().site_id);
    EXPECT_EQ(bundle.site().display_name, "Gateway lab");
    EXPECT_FALSE(bundle.site().description);
    ASSERT_EQ(bundle.network().ethernet.size(), 2);
    const auto& lan_port = bundle.network().ethernet.front();
    EXPECT_EQ(lan_port.port_id, "eth_lan");
    EXPECT_EQ(lan_port.role, EthernetRole::lan);
    ASSERT_TRUE(lan_port.ipv4);
    ASSERT_TRUE(lan_port.ipv4->static_config);
    EXPECT_EQ(lan_port.ipv4->static_config->prefix_length, 24);
    EXPECT_FALSE(lan_port.ipv4->static_config->gateway);
    EXPECT_FALSE(lan_port.ipv4->static_config->dns);
    EXPECT_EQ(bundle.documents()[0], (SiteConfigDocument{
        "network.json", "sbk.config.network", "1", fixture("network-2eth.normalized.json")}));
    EXPECT_EQ(bundle.documents()[1], (SiteConfigDocument{
        "site.json", "sbk.config.site", "1", fixture("site.normalized.json")}));
    EXPECT_EQ(bundle.storage().history, StorageVolume::sd_data);
    EXPECT_EQ(bundle.storage().outbox, StorageVolume::sd_data);
    EXPECT_EQ(bundle.storage().journal, StorageVolume::emmc_userdata);
    static_assert(!std::is_default_constructible_v<ValidatedSiteBundle>);
    static_assert(std::is_const_v<std::remove_reference_t<decltype(bundle.site())>>);
}
TEST_F(SiteConfigTest, TwoPortCapacityKeepsWanLanBindingsById) {
    const auto admitted = HardwareConfigLoader{HardwareCapacityProfile::low_memory_256_mib}
        .load_profile_text(fixture("lab-2eth.hardware.json"));
    ASSERT_TRUE(admitted.valid());
    hardware = admitted.profile;
    const auto result = load();
    ASSERT_TRUE(result.valid());
    const auto& ports = result.bundle->network().ethernet;
    ASSERT_EQ(ports.size(), 2U);
    EXPECT_EQ(ports[0].port_id, "eth_lan");
    EXPECT_EQ(ports[0].role, EthernetRole::lan);
    EXPECT_EQ(ports[1].port_id, "eth_wan");
    EXPECT_EQ(ports[1].role, EthernetRole::wan);

    network["ethernet"].push_back({{"port_id", "eth_extra"}, {"role", "disabled"}});
    const auto extra = load();
    expect_failure(extra, Outcome::invalid);
    EXPECT_EQ(extra.diagnostics.front().code, Code::invalid_port_binding);
}
TEST_F(SiteConfigTest, CanonicalizationIsIdempotentAndPortOrderIndependent) {
    const auto first = load();
    ASSERT_TRUE(first.valid());
    std::reverse(network["ethernet"].begin(), network["ethernet"].end());
    const auto site_bytes = site.dump(4);
    const auto network_bytes = network.dump(4);
    const std::array reversed{SiteConfigInput{"network.json", network_bytes}, SiteConfigInput{"site.json", site_bytes}};
    const auto reordered = loader.load(reversed, hardware);
    ASSERT_TRUE(reordered.valid());
    EXPECT_EQ(first.bundle->documents(), reordered.bundle->documents());
    const auto& files = first.bundle->documents();
    const auto repeated = load_text(files[1].bytes, files[0].bytes);
    ASSERT_TRUE(repeated.valid());
    EXPECT_EQ(first.bundle->documents(), repeated.bundle->documents());
}
TEST_F(SiteConfigTest, BundleOwnsInputAndTrustedProfileBinding) {
    auto site_bytes = site.dump();
    auto network_bytes = network.dump();
    const auto hash = hardware->sha256();
    const auto result = load_text(site_bytes, network_bytes);
    ASSERT_TRUE(result.valid());
    site_bytes.assign(site_bytes.size(), 'x');
    network_bytes.clear();
    hardware.reset();
    EXPECT_EQ(result.bundle->site().display_name, "Gateway lab");
    EXPECT_EQ(result.bundle->documents()[0].bytes, fixture("network-2eth.normalized.json"));
    EXPECT_EQ(result.bundle->hardware_profile_digest(), hash);
}
TEST_F(SiteConfigTest, ProfileDigestChangesWithoutChangingConfigBytes) {
    const auto first = load();
    hardware = HardwareConfigLoader{}.load_profile_text(" \n" + fixture("lab-2eth.hardware.json")).profile;
    const auto second = load();
    ASSERT_TRUE(first.valid()); ASSERT_TRUE(second.valid());
    EXPECT_EQ(first.bundle->documents(), second.bundle->documents());
    EXPECT_NE(first.bundle->hardware_profile_digest(), second.bundle->hardware_profile_digest());
}
TEST_F(SiteConfigTest, MissingDuplicateUnknownGroupsAndNoProfileFailClosed) {
    const auto bytes = site.dump();
    const auto net = network.dump();
    expect_failure(loader.load({}, hardware), Outcome::invalid);
    const std::array missing{SiteConfigInput{"site.json", bytes}};
    expect_failure(loader.load(missing, hardware), Outcome::invalid);
    const std::array duplicate{SiteConfigInput{"site.json", bytes}, SiteConfigInput{"site.json", bytes}};
    expect_failure(loader.load(duplicate, hardware), Outcome::invalid);
    for (const auto name : {"devices.json", "vpn.json", "schedules.json", "time.json", "access.json",
                            "../private-key", "/tmp/network.json", "SITE.JSON"}) {
        const std::array inputs{SiteConfigInput{"site.json", bytes}, SiteConfigInput{"network.json", net}, SiteConfigInput{name, "{}"}};
        const auto result = loader.load(inputs, hardware);
        expect_failure(result, Outcome::unsupported);
        EXPECT_EQ(result.diagnostics.front().location, "<bundle>");
    }
    const std::array inputs{SiteConfigInput{"site.json", bytes}, SiteConfigInput{"network.json", net}};
    expect_failure(loader.load(inputs, nullptr), Outcome::invalid);
    const std::array<SiteConfigInput, 9> too_many{};
    expect_failure(loader.load(too_many, hardware), Outcome::capacity);
}
TEST_F(SiteConfigTest, StoragePolicyOverridesInheritDefaultsAndRejectPaths) {
    const auto site_bytes = site.dump();
    const auto network_bytes = network.dump();
    const auto load_storage = [&](std::string_view bytes) {
        const std::array inputs{SiteConfigInput{"storage.json", bytes}, SiteConfigInput{"site.json", site_bytes},
            SiteConfigInput{"network.json", network_bytes}};
        return loader.load(inputs, hardware);
    };
    const auto valid = load_storage(R"({"schema_version":1,"stores":{"history":{"volume":"emmc_userdata"}}})");
    ASSERT_TRUE(valid.valid());
    EXPECT_EQ(valid.bundle->storage().history, StorageVolume::emmc_userdata);
    EXPECT_EQ(valid.bundle->storage().outbox, StorageVolume::sd_data);
    EXPECT_EQ(valid.bundle->storage().journal, StorageVolume::emmc_userdata);
    ASSERT_EQ(valid.bundle->documents().size(), 3U);
    EXPECT_EQ(valid.bundle->documents().back().schema_id, "sbk.config.storage");
    const auto repeated = load_storage(valid.bundle->documents().back().bytes);
    ASSERT_TRUE(repeated.valid());
    EXPECT_EQ(repeated.bundle->documents(), valid.bundle->documents());
    for (const auto bytes : {
        R"({"schema_version":1,"stores":{"outbox":{"volume":"/mnt/sd"}}})",
        R"({"schema_version":1,"stores":{"outbox":{"volume":"sd_data","path":"/data"}}})",
        R"({"schema_version":1,"stores":{"mqtt":{"volume":"sd_data"}}})",
        R"({"schema_version":1,"stores":{"history":{}}})",
        R"({"schema_version":1,"stores":{},"stores":{}})",
        R"({"schema_version":1.0,"stores":{}})",
        ""}) {
        expect_failure(load_storage(bytes), Outcome::invalid);
    }
    expect_failure(load_storage(R"({"schema_version":2,"stores":{}})"), Outcome::unsupported);
    expect_failure(load_storage(std::string(storage_document_max_bytes + 1, ' ')), Outcome::capacity);
}
TEST_F(SiteConfigTest, BothPayloadVersionsAreEnforced) {
    for (const bool change_site : {false, true}) {
        auto& document = change_site ? site : network;
        for (const auto& version : {Json(0), Json(2), Json(-1), Json(UINT64_MAX)}) {
            document["schema_version"] = version;
            expect_failure(load(), Outcome::unsupported);
        }
        for (const auto& version : {Json("1"), Json(1.0), Json(nullptr), Json(true)}) {
            document["schema_version"] = version;
            expect_failure(load(), Outcome::invalid);
        }
        document.erase("schema_version");
        expect_failure(load(), Outcome::invalid);
        document["schema_version"] = 1;
    }
}
TEST_F(SiteConfigTest, GenericStorageLabPayloadDoesNotBecomeSiteConfig) {
    site = {{"name", "lab"}};
    expect_failure(load(), Outcome::invalid);
    site = {{"schema_version", 1}, {"site_id", nullptr}, {"display_name", "Lab"}, {"schema_id", "lab.site"}};
    expect_failure(load(), Outcome::invalid);
}
TEST_F(SiteConfigTest, SiteIdCaseAndTextByteBoundaries) {
    site["site_id"] = "AbC_01-X";
    std::string unicode;
    for (unsigned index = 0; index < 64; ++index) { unicode += "é"; }
    site["display_name"] = unicode;
    site["description"] = std::string(512, 'x');
    auto result = load();
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.bundle->site().site_id, "AbC_01-X");
    EXPECT_EQ(result.bundle->site().display_name.size(), 128);
    site["display_name"] = unicode + "x";
    expect_failure(load(), Outcome::invalid);
    site["display_name"] = "Lab";
    site["description"] = std::string(513, 'x');
    expect_failure(load(), Outcome::capacity);
}
class SiteInvalidIdTest : public SiteConfigTest, public testing::WithParamInterface<const char*> {};
TEST_P(SiteInvalidIdTest, RejectsInvalidIdentity) {
    site["site_id"] = GetParam();
    expect_failure(load(), Outcome::invalid);
}
INSTANTIATE_TEST_SUITE_P(SiteIds, SiteInvalidIdTest,
    testing::Values("", "_abc", "-abc", "site/1", "site 1", "công_trình", "x\n"));
TEST_F(SiteConfigTest, SiteIdentityLengthAndType) {
    site["site_id"] = std::string(64, 'A');
    ASSERT_TRUE(load().valid());
    site["site_id"] = std::string(65, 'A');
    expect_failure(load(), Outcome::invalid);
    site["site_id"] = 123;
    expect_failure(load(), Outcome::invalid);
}
TEST_F(SiteConfigTest, RejectsBlankAndControlTextInBothFields) {
    site["display_name"] = "   ";
    expect_failure(load(), Outcome::invalid);
    site["display_name"] = "";
    expect_failure(load(), Outcome::invalid);
    for (const auto field : {"display_name", "description"}) {
        for (const char control : {'\0', '\x01', '\x1f', '\x7f'}) {
            site["display_name"] = "Lab";
            site["description"] = "Safe";
            site[field] = std::string("a") + control + "b";
            expect_failure(load(), Outcome::invalid);
        }
    }
}
TEST_F(SiteConfigTest, RejectsMalformedJsonUtf8TrailingInputAndWrongRootShapes) {
    const auto net = network.dump();
    for (const auto& text : {std::string{}, std::string("{"), site.dump() + " {}", std::string("{\"x\":1e9999}")}) {
        expect_failure(load_text(text, net), Outcome::invalid);
    }
    auto text = site.dump();
    text.insert(text.find("Gateway"), 1, static_cast<char>(0xff));
    const auto result = load_text(text, net);
    expect_failure(result, Outcome::invalid);
    EXPECT_EQ(result.diagnostics.front().code, Code::malformed_json);
    for (const auto root : {"[]", "true", "null", "42", "\"text\""}) {
        expect_failure(load_text(root, net), Outcome::invalid);
        expect_failure(load_text(site.dump(), root), Outcome::invalid);
    }
}
TEST_F(SiteConfigTest, RawNulCannotTerminateEitherDocumentEarly) {
    const auto a = site.dump();
    const auto b = network.dump();
    const auto malformed_site = load_text(a + '\0' + "ignored", b);
    const auto malformed_network = load_text(a, b + '\0');
    for (const auto* result : {&malformed_site, &malformed_network}) {
        expect_failure(*result, Outcome::invalid);
        ASSERT_FALSE(result->diagnostics.empty());
        EXPECT_EQ(result->diagnostics.front().code, Code::malformed_json);
    }
}
TEST_F(SiteConfigTest, DuplicateKeysIncludingEscapedAliasesAreRejected) {
    const auto site_bytes = site.dump();
    for (const auto text : {
        R"({"schema_version":1,"ethernet":[],"ethernet":[]})",
        R"({"schema_version":1,"ethernet":[{"ipv4":{"mode":"dhcp","\u006dode":"static"}}]})"}) {
        const auto result = load_text(site_bytes, text);
        expect_failure(result, Outcome::invalid);
        EXPECT_EQ(result.diagnostics.front().code, Code::duplicate_key);
    }
    const auto result = load_text(R"({"schema_version":1,"\u0073chema_version":1})", network.dump());
    expect_failure(result, Outcome::invalid);
    EXPECT_EQ(result.diagnostics.front().code, Code::duplicate_key);
}
TEST_F(SiteConfigTest, ByteCeilingsApplyBeforeParseAndAcceptExactPaddedInputs) {
    auto site_bytes = site.dump();
    auto net_bytes = network.dump();
    site_bytes.resize(site_document_max_bytes, ' ');
    net_bytes.resize(network_document_max_bytes, ' ');
    const auto result = load_text(site_bytes, net_bytes);
    ASSERT_TRUE(result.valid());
    EXPECT_LE(result.bundle->documents()[0].bytes.size(), network_document_max_bytes);
    EXPECT_LE(result.bundle->documents()[1].bytes.size(), site_document_max_bytes);
    expect_failure(load_text(site_bytes + ' ', net_bytes), Outcome::capacity);
    expect_failure(load_text(site_bytes, net_bytes + ' '), Outcome::capacity);
}
TEST_F(SiteConfigTest, DepthDecodedStringsAndKeysHaveIndependentWorkBounds) {
    std::string nested = "0";
    for (int index = 0; index < site_config_max_depth + 1; ++index) { nested = '[' + nested + ']'; }
    const auto deep = std::string("{\"unknown\":") + nested + '}';
    expect_failure(load_text(site.dump(), deep), Outcome::capacity);
    network["unknown"] = std::string(site_config_max_string_bytes + 1, 's');
    expect_failure(load(), Outcome::capacity);
    network.erase("unknown");
    network[std::string(site_config_max_string_bytes + 1, 'k')] = 1;
    expect_failure(load(), Outcome::capacity);
    // Escape-heavy input is short enough but must be bounded after decode.
    std::string escaped = "{\"unknown\":\"";
    for (std::size_t index = 0; index <= site_config_max_string_bytes; ++index) { escaped += "\\u0061"; }
    escaped += "\"}";
    expect_failure(load_text(site.dump(), escaped), Outcome::capacity);
}
TEST_F(SiteConfigTest, ParseEventBudgetIsSharedByBothDocuments) {
    network["unknown"] = Json::array();
    for (std::size_t index = 0; index < 16000; ++index) { network["unknown"].push_back(0); }
    expect_failure(load(), Outcome::invalid); // Unknown field, still within the event budget.
    site["unknown"] = Json::array();
    for (unsigned index = 0; index < 500; ++index) { site["unknown"].push_back(0); }
    const auto result = load();
    expect_failure(result, Outcome::capacity);
    EXPECT_EQ(result.diagnostics.front().code, Code::input_too_complex);
}
TEST_F(SiteConfigTest, DiagnosticCountAndContentAreBoundedWithoutEcho) {
    for (unsigned index = 0; index < 50; ++index) { site["SECRET_UNKNOWN_" + std::to_string(index)] = "PRIVATE_VALUE"; }
    const auto result = load();
    expect_failure(result, Outcome::invalid);
    EXPECT_EQ(result.diagnostics.size(), site_config_max_diagnostics);
    for (const auto& diagnostic : result.diagnostics) {
        EXPECT_EQ(diagnostic.location, "site.json");
        EXPECT_EQ(diagnostic.message.find("SECRET"), std::string::npos);
        EXPECT_EQ(diagnostic.message.find("PRIVATE"), std::string::npos);
    }
}

class SiteInventoryTest : public SiteConfigTest, public testing::WithParamInterface<std::size_t> {};
TEST_P(SiteInventoryTest, UsesInventoryForEveryPortRatherThanBoardModelOrIndex) {
    hardware = profile(GetParam());
    network["ethernet"] = Json::array();
    for (const auto& port : hardware->inventory().ethernet_ports) {
        network["ethernet"].push_back({{"port_id", port.id}, {"role", "disabled"}});
    }
    const auto result = load();
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.bundle->network().ethernet.size(), GetParam());
    EXPECT_LE(result.bundle->documents()[0].bytes.size(), network_document_max_bytes);
    for (const auto& port : result.bundle->network().ethernet) {
        EXPECT_EQ(port.role, EthernetRole::disabled);
        EXPECT_FALSE(port.ipv4);
    }
    if (GetParam() != 0) {
        network["ethernet"][0] = {{"port_id", "eth_wan"}, {"role", "lan"}, {"ipv4", {{"mode", "dhcp"}}}};
        ASSERT_TRUE(load().valid());
    }
}
INSTANTIATE_TEST_SUITE_P(MultiBoard, SiteInventoryTest, testing::Values(0U, 1U, 2U, 4U, 64U));
TEST_F(SiteConfigTest, FullStaticInventoryWithDnsStaysWithinNormalizedBudget) {
    hardware = profile(site_config_max_ethernet_ports);
    network["ethernet"] = Json::array();
    std::size_t index = 0;
    for (const auto& port : hardware->inventory().ethernet_ports) {
        network["ethernet"].push_back({{"port_id", port.id}, {"role", "lan"}, {"ipv4", {
            {"mode", "static"}, {"address", "172.16." + std::to_string(index++) + ".1"},
            {"prefix_length", 24}, {"dns", {"1.1.1.1", "9.9.9.9", "8.8.8.8", "8.8.4.4"}}}}});
    }
    const auto result = load();
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.bundle->network().ethernet.size(), site_config_max_ethernet_ports);
    EXPECT_LE(result.bundle->documents()[0].bytes.size(), network_document_max_bytes);
    const auto& files = result.bundle->documents();
    const auto repeated = load_text(files[1].bytes, files[0].bytes);
    ASSERT_TRUE(repeated.valid());
    EXPECT_EQ(files, repeated.bundle->documents());
}
TEST_F(SiteConfigTest, PortMembershipDuplicatesAndMissingPortsAreRejected) {
    for (const auto id : {"unknown", "rs485_1", "eth_wan", "ETH_LAN", "eth_lan\n"}) {
        lan()["port_id"] = id;
        expect_failure(load(), Outcome::invalid);
    }
    network["ethernet"].erase(1);
    expect_failure(load(), Outcome::invalid);
    network["ethernet"].push_back({{"port_id", "extra"}, {"role", "disabled"}});
    expect_failure(load(), Outcome::invalid);
}
TEST_F(SiteConfigTest, DisabledDhcpAndStaticBranchesRejectLatentSettings) {
    wan()["role"] = "disabled";
    expect_failure(load(), Outcome::invalid);
    wan().erase("ipv4");
    ASSERT_TRUE(load().valid());
    wan()["role"] = "wan";
    expect_failure(load(), Outcome::invalid);
    wan()["ipv4"] = {{"mode", "dhcp"}, {"address", "192.0.2.10"}};
    expect_failure(load(), Outcome::invalid);
    static_wan().erase("prefix_length");
    expect_failure(load(), Outcome::invalid);
    static_wan()["mode"] = "disabled";
    expect_failure(load(), Outcome::invalid);
}
TEST_F(SiteConfigTest, ExactKeysAreEnforcedAtEveryNetworkLevel) {
    network["hidden"] = true;
    expect_failure(load(), Outcome::invalid);
    network.erase("hidden");
    wan()["hidden"] = true;
    expect_failure(load(), Outcome::invalid);
    wan().erase("hidden");
    wan()["ipv4"]["hidden"] = true;
    expect_failure(load(), Outcome::invalid);
}
TEST_F(SiteConfigTest, MultipleWanIsRejectedButOfflineLanIsRepresentable) {
    lan()["role"] = "wan";
    expect_failure(load(), Outcome::invalid);
    wan()["role"] = "lan";
    lan()["role"] = "lan";
    ASSERT_TRUE(load().valid());
}
class SiteIpv4Test : public SiteConfigTest, public testing::WithParamInterface<const char*> {};
TEST_P(SiteIpv4Test, RejectsMalformedSpecialAndNonHostStaticAddresses) {
    static_wan(GetParam());
    expect_failure(load(), Outcome::invalid);
}
INSTANTIATE_TEST_SUITE_P(InvalidIPv4, SiteIpv4Test, testing::Values(
    "0.1.2.3", "127.0.0.1", "224.0.0.1", "240.0.0.1", "255.255.255.255",
    "192.0.2.0", "192.0.2.255", "192.0.2", "192.0.2.10.1", "192.0..1",
    "192.0.002.10", "192.0.2.256", "192.0.2.-1", "192.0.2.1/24", "host.example", " 192.0.2.10"));
TEST_F(SiteConfigTest, PrefixLimitsAreCheckedBeforeShiftAndAllowSupportedBoundaryHosts) {
    for (const auto& prefix : {Json(0), Json(31), Json(32), Json(-1), Json(24.0), Json("24"), Json(UINT64_MAX)}) {
        static_wan()["prefix_length"] = prefix;
        expect_failure(load(), Outcome::invalid);
    }
    static_wan("1.0.0.1", 1);
    ASSERT_TRUE(load().valid());
    static_wan("192.0.2.1", 30)["gateway"] = "192.0.2.2";
    ASSERT_TRUE(load().valid());
    static_wan("169.254.10.1", 16);
    ASSERT_TRUE(load().valid());
}
TEST_F(SiteConfigTest, GatewayMustBeSameSubnetDistinctHostAndOnlyOnWan) {
    for (const auto gateway : {"192.0.2.10", "192.0.2.0", "192.0.2.255", "192.0.3.1", "127.0.0.1", "192.00.2.1"}) {
        static_wan()["gateway"] = gateway;
        expect_failure(load(), Outcome::invalid);
    }
    static_wan()["gateway"] = "192.0.2.1";
    ASSERT_TRUE(load().valid());
    wan()["role"] = "lan";
    expect_failure(load(), Outcome::invalid);
}
TEST_F(SiteConfigTest, DnsAddressLimitUniquenessAndPriorityArePreserved) {
    auto& ip = static_wan();
    ip["dns"] = {"9.9.9.9", "1.1.1.1"};
    const auto first = load();
    ASSERT_TRUE(first.valid());
    const auto& config = first.bundle->network().ethernet.back().ipv4->static_config;
    ASSERT_TRUE(config->dns);
    EXPECT_EQ(*config->dns, (std::vector<std::string>{"9.9.9.9", "1.1.1.1"}));
    std::reverse(ip["dns"].begin(), ip["dns"].end());
    const auto reordered = load();
    ASSERT_TRUE(reordered.valid());
    EXPECT_NE(first.bundle->documents(), reordered.bundle->documents());
    ip["dns"] = {"1.1.1.1", "1.1.1.1"};
    expect_failure(load(), Outcome::invalid);
    ip["dns"] = {"1.1.1.1", "2.2.2.2", "3.3.3.3", "4.4.4.4", "5.5.5.5"};
    expect_failure(load(), Outcome::invalid);
    for (const auto resolver : {"127.0.0.53", "0.0.0.0", "224.0.0.1", "dns.example", "1.01.1.1"}) {
        ip["dns"] = Json::array({resolver});
        expect_failure(load(), Outcome::invalid);
    }
    ip["dns"] = Json::array();
    const auto empty = load();
    ASSERT_TRUE(empty.valid());
    ASSERT_TRUE(empty.bundle->network().ethernet.back().ipv4->static_config->dns);
    EXPECT_TRUE(empty.bundle->network().ethernet.back().ipv4->static_config->dns->empty());
}
TEST_F(SiteConfigTest, RejectsDuplicateAndOverlappingStaticNetworksInEitherOrder) {
    for (const auto address : {"192.168.10.1", "192.168.10.2"}) {
        static_wan(address);
        expect_failure(load(), Outcome::invalid);
    }
    static_wan("192.168.11.1", 16);
    expect_failure(load(), Outcome::invalid);
    std::reverse(network["ethernet"].begin(), network["ethernet"].end());
    expect_failure(load(), Outcome::invalid);
}

class NetworkV2Test : public SiteConfigTest {
protected:
    SiteConfigLoader v2_loader{NetworkSchemaSupport::v1_and_v2};
    const Json valid_v2 = Json::parse(fixture("network-v2-2eth.json"));
    SiteConfigLoadResult load_v2() {
        const auto site_text = site.dump();
        const auto network_text = network.dump();
        const std::array inputs{SiteConfigInput{"site.json", site_text}, SiteConfigInput{"network.json", network_text}};
        return v2_loader.load(inputs, hardware);
    }
    void expect_v2_error(Code expected) {
        const auto result = load_v2();
        expect_failure(result, Outcome::invalid);
        ASSERT_FALSE(result.diagnostics.empty());
        EXPECT_EQ(result.diagnostics.front().code, expected);
    }
};

TEST_F(NetworkV2Test, OptInLoaderPreservesV1GoldenAndDefaultLoaderFencesV2) {
    const auto v1 = load_v2();
    ASSERT_TRUE(v1.valid());
    EXPECT_FALSE(v1.bundle->network().policy_v2);
    EXPECT_EQ(v1.bundle->documents()[0].bytes, fixture("network-2eth.normalized.json"));
    network = valid_v2;
    expect_failure(load(), Outcome::unsupported);
    network["schema_version"] = 3;
    expect_failure(load_v2(), Outcome::unsupported);
    network = valid_v2;
    network["schema_version"] = 2.0;
    expect_v2_error(Code::schema_violation);
    network = valid_v2;
    site["schema_version"] = 2;
    expect_failure(load_v2(), Outcome::unsupported);
}

TEST_F(NetworkV2Test, NormalizesPolicyAsSetsAndPreservesTypedValues) {
    network = valid_v2;
    const auto first = load_v2();
    ASSERT_TRUE(first.valid());
    const auto& typed = first.bundle->network();
    ASSERT_TRUE(typed.policy_v2);
    const auto& policy = *typed.policy_v2;
    EXPECT_EQ(policy.protected_destinations, (std::vector<Ipv4Cidr>{{0xc6120000, 24}, {0xcb007180, 25}}));
    ASSERT_TRUE(policy.ipsec);
    EXPECT_EQ(policy.ipsec->credential_ref, "lab_gateway");
    EXPECT_EQ(policy.ipsec->proposal_profile, IpsecProposalProfile::ikev2_aes256gcm_sha256_ecp256);
    ASSERT_EQ(policy.vpn_acl.size(), 4);
    EXPECT_EQ(policy.vpn_acl[0].direction, VpnDirection::gateway_input);
    EXPECT_EQ(policy.vpn_acl[0].destination_port, 8443);
    EXPECT_EQ(policy.vpn_acl[1].protocol, NetworkProtocol::icmp_echo);
    EXPECT_FALSE(policy.vpn_acl[1].destination_port);
    EXPECT_EQ(first.bundle->documents()[0], (SiteConfigDocument{
        "network.json", "sbk.config.network", "2", fixture("network-v2-2eth.normalized.json")}));
    EXPECT_EQ(first.bundle->documents()[1].bytes, fixture("site.normalized.json"));
    network = Json::parse(first.bundle->documents()[0].bytes);
    const auto second = load_v2();
    ASSERT_TRUE(second.valid());
    EXPECT_EQ(second.bundle->documents(), first.bundle->documents());
    EXPECT_EQ(second.bundle->network().policy_v2, typed.policy_v2);
}

TEST_F(NetworkV2Test, DisabledAndUnprovisionedTunnelKeepProtectedDestinations) {
    network = valid_v2;
    network["ipsec"]["enabled"] = false;
    network["ipsec"].erase("credential_ref");
    network["ipsec"].erase("trust_ref");
    const auto disabled = load_v2();
    ASSERT_TRUE(disabled.valid());
    const auto& policy = *disabled.bundle->network().policy_v2;
    ASSERT_TRUE(policy.ipsec);
    EXPECT_FALSE(policy.ipsec->enabled);
    EXPECT_FALSE(policy.ipsec->credential_ref);
    EXPECT_EQ(policy.protected_destinations.size(), 2);
    network["ipsec"] = nullptr;
    expect_v2_error(Code::invalid_vpn_acl);
    network["firewall"]["vpn_acl"] = Json::array();
    const auto deny = load_v2();
    ASSERT_TRUE(deny.valid());
    EXPECT_FALSE(deny.bundle->network().policy_v2->ipsec);
    EXPECT_EQ(deny.bundle->network().policy_v2->protected_destinations, policy.protected_destinations);
    network["firewall"]["forwarding"][0]["destination"] = "203.0.113.145/32";
    expect_v2_error(Code::protected_overlap);
}

TEST_F(NetworkV2Test, EnforcesCanonicalDisjointProtectedPrefixes) {
    for (const auto* cidr : {"203.0.113.129/25", "203.0.113.128/025", "203.000.113.128/25", "203.0.113.128/33"}) {
        SCOPED_TRACE(cidr);
        network = valid_v2;
        network["firewall"]["protected_destinations"][0] = cidr;
        expect_failure(load_v2(), Outcome::invalid);
    }
    for (const auto* cidr : {"0.0.0.0/0", "203.0.113.145/32", "198.51.100.0/24", "192.0.2.0/24",
                             "127.0.0.0/8", "224.0.0.0/4"}) {
        SCOPED_TRACE(cidr);
        network = valid_v2;
        network["firewall"]["protected_destinations"].push_back(cidr);
        expect_v2_error(Code::protected_overlap);
    }
    network["firewall"]["protected_destinations"] = {"203.0.113.128/25", "203.0.113.128/25"};
    expect_v2_error(Code::schema_violation);
}

TEST_F(NetworkV2Test, OrdinaryRuleOverlapFailsRegardlessOfPortsOrMasquerade) {
    for (const auto* cidr : {"203.0.113.145/32", "203.0.113.0/24", "0.0.0.0/0"}) {
        SCOPED_TRACE(cidr);
        network = valid_v2;
        network["firewall"]["forwarding"][0]["destination"] = cidr;
        network["firewall"]["forwarding"][0]["masquerade"] = false;
        expect_v2_error(Code::protected_overlap);
        network = valid_v2;
        network["firewall"]["local"][0]["peer"] = cidr;
        expect_v2_error(Code::protected_overlap);
        network = valid_v2;
        network["firewall"]["local"][1]["peer"] = cidr;
        expect_v2_error(Code::protected_overlap);
    }
    network = valid_v2;
    auto overlap = network["firewall"]["forwarding"][0];
    overlap["source"] = "198.51.100.128/25";
    overlap["masquerade"] = false;
    network["firewall"]["forwarding"].push_back(std::move(overlap));
    expect_v2_error(Code::conflicting_nat);
}

TEST_F(NetworkV2Test, BindsRolesAndStaticLanWhileAllowingDhcpWan) {
    network = valid_v2;
    wan()["ipv4"] = {{"mode", "dhcp"}};
    ASSERT_TRUE(load_v2().valid());
    network["ipsec"]["wan_port_id"] = "eth_lan";
    expect_v2_error(Code::invalid_policy_binding);
    network = valid_v2;
    network["ipsec"]["lan_port_id"] = "missing_port";
    expect_v2_error(Code::invalid_policy_binding);
    network = valid_v2;
    lan()["ipv4"] = {{"mode", "dhcp"}};
    expect_v2_error(Code::invalid_ipsec);
    network = valid_v2;
    network["firewall"]["forwarding"][0]["source"] = "198.51.100.0/23";
    expect_v2_error(Code::invalid_policy_binding);
    network = valid_v2;
    network["firewall"]["local"][0]["port_id"] = "missing_port";
    expect_v2_error(Code::invalid_policy_binding);
}

TEST_F(NetworkV2Test, PeerCannotPointInsideTunnelLanOrInvalidWanEndpoints) {
    for (const auto* peer : {"203.0.113.145", "198.18.0.1", "198.51.100.10", "192.0.2.2",
                             "192.0.2.0", "192.0.2.255", "192.000.2.1", "127.0.0.1"}) {
        SCOPED_TRACE(peer);
        network = valid_v2;
        network["ipsec"]["peer_ipv4"] = peer;
        expect_v2_error(Code::invalid_ipsec);
    }
    network = valid_v2;
    network["ipsec"]["peer_ipv4"] = "192.0.3.1";
    ASSERT_TRUE(load_v2().valid());
    wan()["ipv4"].erase("gateway");
    expect_v2_error(Code::invalid_ipsec);
}

TEST_F(NetworkV2Test, EnforcesCredentialReferenceAndRedactsUnsupportedFields) {
    for (const auto* ref : {"credential_ref", "trust_ref"}) {
        network = valid_v2;
        network["ipsec"].erase(ref);
        expect_v2_error(Code::schema_violation);
    }
    network = valid_v2;
    network["ipsec"]["credential_ref"] = "../private.key";
    expect_v2_error(Code::schema_violation);
    network = valid_v2;
    network["ipsec"]["remote_identity"] = "192.0.2.1";
    expect_v2_error(Code::schema_violation);
    network = valid_v2;
    network["ipsec"]["remote_identity"] = network["ipsec"]["local_identity"];
    expect_v2_error(Code::invalid_ipsec);
    network = valid_v2;
    network["ipsec"]["proposal_profile"] = "downgraded";
    expect_v2_error(Code::schema_violation);
    network = valid_v2;
    network["ipsec"]["SECRET_FIELD"] = "SECRET_VALUE";
    const auto rejected = load_v2();
    expect_failure(rejected, Outcome::invalid);
    for (const auto& diagnostic : rejected.diagnostics) {
        EXPECT_EQ(diagnostic.location, "network.json");
        EXPECT_EQ(diagnostic.message.find("SECRET"), std::string::npos);
    }
}

TEST_F(NetworkV2Test, VpnAclUsesExactDirectionAndSelectorAndStrictPortTokens) {
    network = valid_v2;
    network["firewall"]["vpn_acl"][0]["source"] = "203.0.113.0/24";
    expect_v2_error(Code::invalid_vpn_acl);
    network = valid_v2;
    network["firewall"]["vpn_acl"][1]["source"] = "198.51.100.0/23";
    expect_v2_error(Code::invalid_vpn_acl);
    network = valid_v2;
    network["firewall"]["vpn_acl"][2]["source"] = "198.51.100.10/32";
    expect_v2_error(Code::invalid_vpn_acl);
    network = valid_v2;
    network["firewall"]["vpn_acl"][3]["destination"] = "198.51.100.0/24";
    expect_v2_error(Code::invalid_vpn_acl);
    network = valid_v2;
    network["firewall"]["vpn_acl"][0]["destination_port"] = 1;
    expect_v2_error(Code::schema_violation);
    for (const auto& port : {Json(0), Json(65536), Json(443.0), Json("443")}) {
        network = valid_v2;
        network["firewall"]["vpn_acl"][1]["destination_port"] = port;
        expect_v2_error(Code::schema_violation);
    }
}

TEST_F(NetworkV2Test, MaximumPolicyFitsExistingFileBudgetAndExtraEntriesFail) {
    network = valid_v2;
    auto hardware_document = Json::parse(fixture("lab-2eth.hardware.json"));
    for (unsigned index = 2; index < site_config_max_ethernet_ports; ++index) {
        const auto suffix = std::to_string(index);
        const auto id = "eth_extra_" + suffix;
        hardware_document["ethernet_ports"].push_back(
            {{"id", id}, {"required", true}, {"match", {{"name", "labeth" + suffix}}}});
        network["ethernet"].push_back({{"port_id", id}, {"role", "lan"},
            {"ipv4", {{"mode", "static"}, {"address", "10.24." + suffix + ".1"}, {"prefix_length", 24}}}});
    }
    const auto inventory = HardwareConfigLoader{}.load_profile_text(hardware_document.dump());
    ASSERT_TRUE(inventory.valid());
    hardware = inventory.profile;
    auto& firewall = network["firewall"];
    auto& protected_ranges = firewall["protected_destinations"];
    for (unsigned index = 1; protected_ranges.size() < 16; ++index) {
        protected_ranges.push_back("198.18." + std::to_string(index) + ".0/24");
    }
    for (const auto& [name, rule_index] : {std::pair{"local", 1U}, {"forwarding", 0U}, {"vpn_acl", 1U}}) {
        auto& rules = firewall[name];
        const auto rule = rules[rule_index];
        for (unsigned port = 10000; rules.size() < 32; ++port) {
            auto added = rule;
            added["destination_port"] = port;
            rules.push_back(std::move(added));
        }
    }
    const auto full = load_v2();
    ASSERT_TRUE(full.valid());
    EXPECT_EQ(full.bundle->network().ethernet.size(), site_config_max_ethernet_ports);
    EXPECT_LE(full.bundle->documents()[0].bytes.size(), network_document_max_bytes);
    protected_ranges.push_back("198.18.200.0/24");
    expect_v2_error(Code::schema_violation);
    protected_ranges.erase(protected_ranges.size() - 1);
    for (const auto& [name, rule_index] : {std::pair{"local", 1U}, {"forwarding", 0U}, {"vpn_acl", 1U}}) {
        auto extra = firewall[name][rule_index];
        extra["destination_port"] = 65535;
        firewall[name].push_back(std::move(extra));
        expect_v2_error(Code::schema_violation);
        firewall[name].erase(firewall[name].size() - 1);
    }
}
}  // namespace
