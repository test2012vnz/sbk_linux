#include <sbk_edge/config/hardware_loader.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace {
using Json = nlohmann::json;
using sbk::edge::domain::DiagnosticCode;
using sbk::edge::config::HardwareConfigLoader;

std::filesystem::path source_path(std::string_view relative) {
    return std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / relative;
}

Json lab_document() {
    std::ifstream input(source_path("configs/lab/lab-3rs485-4eth.hardware.json"));
    return Json::parse(input);
}

bool has_code(const sbk::edge::config::ValidationResult& result, DiagnosticCode code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                       [code](const auto& diagnostic) { return diagnostic.code == code; });
}

void expect_invalid(const Json& document, DiagnosticCode code) {
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(document.dump());
    EXPECT_FALSE(result.valid());
    EXPECT_FALSE(result.inventory.has_value());
    EXPECT_TRUE(has_code(result, code));
}

struct ProfileCase { const char* file; std::size_t serial; std::size_t ethernet; };
class LabProfileTest : public testing::TestWithParam<ProfileCase> {};

TEST_P(LabProfileTest, SameLoaderAcceptsConfiguredInventory) {
    HardwareConfigLoader loader;
    const auto& fixture = GetParam();
    const auto result = loader.load_file(source_path(fixture.file));
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.diagnostics.empty());
    EXPECT_EQ(result.inventory->rs485_ports.size(), fixture.serial);
    EXPECT_EQ(result.inventory->ethernet_ports.size(), fixture.ethernet);
    EXPECT_EQ(result.inventory->environment, sbk::edge::domain::Environment::lab);
}
INSTANTIATE_TEST_SUITE_P(PortMatrix, LabProfileTest, testing::Values(
    ProfileCase{"configs/lab/lab-1rs485-1eth.hardware.json", 1, 1},
    ProfileCase{"configs/lab/lab-2rs485-2eth.hardware.json", 2, 2},
    ProfileCase{"configs/lab/lab-3rs485-4eth.hardware.json", 3, 4}));

TEST(HardwareConfig, LowMemoryCapacityAcceptsOneOrTwoEthernetPorts) {
    HardwareConfigLoader loader(sbk::edge::config::HardwareCapacityProfile::low_memory_256_mib);
    for (const auto& item : {ProfileCase{"configs/lab/lab-1rs485-1eth.hardware.json", 1, 1},
                            ProfileCase{"configs/lab/lab-2rs485-2eth.hardware.json", 2, 2}}) {
        const auto result = loader.load_profile_file(source_path(item.file));
        ASSERT_TRUE(result.valid()) << item.file;
        EXPECT_EQ(result.profile->inventory().ethernet_ports.size(), item.ethernet);
        EXPECT_EQ(result.profile->inventory().rs485_ports.size(), item.serial);
    }
}

TEST(HardwareConfig, LowMemoryCapacityRejectsThirdEthernetPort) {
    auto document = lab_document();
    document["ethernet_ports"].erase(3);
    const auto bytes = document.dump();
    HardwareConfigLoader standard;
    ASSERT_TRUE(standard.validate_text(bytes).valid());

    HardwareConfigLoader constrained(sbk::edge::config::HardwareCapacityProfile::low_memory_256_mib);
    const auto result = constrained.load_profile_text(bytes);
    EXPECT_FALSE(result.valid());
    ASSERT_EQ(result.diagnostics.size(), 1U);
    EXPECT_EQ(result.diagnostics.front().code, DiagnosticCode::hardware_capacity_exceeded);
    EXPECT_EQ(result.diagnostics.front().path, "/ethernet_ports");
    EXPECT_NE(result.diagnostics.front().message.find("declares 3"), std::string::npos);
}

TEST(HardwareConfig, ZeroPortsAreExplicitAndDoNotCreateDefaults) {
    auto document = lab_document();
    document["rs485_ports"] = Json::array();
    document["ethernet_ports"] = Json::array();
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(document.dump());
    ASSERT_TRUE(result.valid());
    EXPECT_TRUE(result.inventory->rs485_ports.empty());
    EXPECT_TRUE(result.inventory->ethernet_ports.empty());
}

TEST(HardwareConfig, ReorderingPortsKeepsIdToResourceBindings) {
    auto document = lab_document();
    HardwareConfigLoader loader;
    const auto before = loader.validate_text(document.dump());
    std::reverse(document["rs485_ports"].begin(), document["rs485_ports"].end());
    std::reverse(document["ethernet_ports"].begin(), document["ethernet_ports"].end());
    const auto after = loader.validate_text(document.dump());
    ASSERT_TRUE(before.valid());
    ASSERT_TRUE(after.valid());
    const auto bindings = [](const auto& inventory) {
        std::map<std::string, std::string> result;
        for (const auto& port : inventory.rs485_ports) { result.emplace(port.id, port.device); }
        for (const auto& port : inventory.ethernet_ports) { result.emplace(port.id, port.selector); }
        return result;
    };
    EXPECT_EQ(bindings(*before.inventory), bindings(*after.inventory));
}

TEST(HardwareConfig, ValidatesDeclarationsWithoutOpeningDevices) {
    auto document = lab_document();
    document["rs485_ports"][0]["device"] = "/dev/sbk-edge/definitely-not-a-real-device";
    HardwareConfigLoader loader;
    EXPECT_TRUE(loader.validate_text(document.dump()).valid());
}

TEST(HardwareConfig, ProductionUsesExplicitKernelPolarity) {
    auto document = lab_document();
    document.erase("environment");
    for (auto& port : document["rs485_ports"]) {
        port["adapter"] = "linux_termios";
        port["direction"] = {{"backend", "kernel_rs485"}, {"rts_active_high", true}};
    }
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(document.dump());
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.inventory->environment, sbk::edge::domain::Environment::production);
    EXPECT_TRUE(result.inventory->rs485_ports.front().rts_active_high);
}

TEST(HardwareConfig, MissingKernelPolarityIsRejected) {
    auto document = lab_document();
    document["rs485_ports"][0]["adapter"] = "linux_termios";
    document["rs485_ports"][0]["direction"] = {{"backend", "kernel_rs485"}};
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, MissingRequiredInventoryIsRejected) {
    auto document = lab_document();
    document.erase("rs485_ports");
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, UnknownFieldsIncludingDuplicateCountAreRejected) {
    auto document = lab_document();
    document["rs485_count"] = 3;
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, NetworkRoleDoesNotBelongInHardwareInventory) {
    auto document = lab_document();
    document["ethernet_ports"][0]["role"] = "wan";
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, RejectsDuplicateIdsAcrossCollections) {
    auto document = lab_document();
    document["ethernet_ports"][0]["id"] = document["rs485_ports"][0]["id"];
    expect_invalid(document, DiagnosticCode::duplicate_resource_id);
}

TEST(HardwareConfig, RejectsDuplicateSerialDevice) {
    auto document = lab_document();
    document["rs485_ports"][1]["device"] = document["rs485_ports"][0]["device"];
    expect_invalid(document, DiagnosticCode::duplicate_resource_selector);
}

TEST(HardwareConfig, RejectsNoncanonicalDevicePath) {
    auto document = lab_document();
    document["rs485_ports"][0]["device"] = "/dev/sbk-edge/../ttyS0";
    expect_invalid(document, DiagnosticCode::noncanonical_device_path);
}

TEST(HardwareConfig, RejectsDuplicateEthernetSelector) {
    auto document = lab_document();
    document["ethernet_ports"][1]["match"] = document["ethernet_ports"][0]["match"];
    expect_invalid(document, DiagnosticCode::duplicate_resource_selector);
}

TEST(HardwareConfig, MacAddressComparisonIsCaseInsensitive) {
    auto document = lab_document();
    document["ethernet_ports"][0]["match"] = {{"mac_address", "AA:BB:CC:DD:EE:01"}};
    document["ethernet_ports"][1]["match"] = {{"mac_address", "aa:bb:cc:dd:ee:01"}};
    expect_invalid(document, DiagnosticCode::duplicate_resource_selector);
}

TEST(HardwareConfig, RejectsAmbiguousEthernetMatch) {
    auto document = lab_document();
    document["ethernet_ports"][0]["match"]["of_path"] = "/soc/gmac0";
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, RejectsNoncanonicalDeviceTreeSelector) {
    auto document = lab_document();
    document["ethernet_ports"][0]["match"] = {{"of_path", "/soc/../gmac0"}};
    expect_invalid(document, DiagnosticCode::noncanonical_device_path);
}

class TrailingSelectorTest : public testing::TestWithParam<unsigned> {};
TEST_P(TrailingSelectorTest, RejectedBeforeResourceResolution) {
    auto document = lab_document();
    switch (GetParam()) {
        case 0: document["rs485_ports"][0]["device"] = "/dev/sbk-edge/serial/"; break;
        case 1: document["ethernet_ports"][0]["match"] = {{"of_path", "/soc/gmac0/"}}; break;
        case 2: document["rtc"] = {{"present", true}, {"device", "/dev/rtc0/"}}; break;
        case 3: document["watchdog"] = {{"present", true}, {"device", "/dev/watchdog0/"}}; break;
        default: FAIL() << "Unknown selector scenario.";
    }
    expect_invalid(document, DiagnosticCode::noncanonical_device_path);
}
INSTANTIATE_TEST_SUITE_P(CanonicalSelectors, TrailingSelectorTest, testing::Range(0U, 4U));

TEST(HardwareConfig, UnknownAdapterIsRejected) {
    HardwareConfigLoader loader;
    const auto result = loader.load_file(source_path("tests/fixtures/unsupported-adapter.hardware.json"));
    EXPECT_FALSE(result.valid());
    EXPECT_TRUE(has_code(result, DiagnosticCode::unsupported_adapter));
}

TEST(HardwareConfig, MockRequiresExplicitLabEnvironment) {
    auto document = lab_document();
    document.erase("environment");
    expect_invalid(document, DiagnosticCode::invalid_adapter_binding);
}

TEST(HardwareConfig, RejectsMismatchedDirectionBackend) {
    auto document = lab_document();
    document["rs485_ports"][0]["direction"]["backend"] = "kernel_rs485";
    document["rs485_ports"][0]["direction"]["rts_active_high"] = true;
    expect_invalid(document, DiagnosticCode::invalid_adapter_binding);
}

TEST(HardwareConfig, RejectsRequiredAbsentPeripheral) {
    auto document = lab_document();
    document["rtc"] = {{"present", false}, {"required", true}};
    expect_invalid(document, DiagnosticCode::invalid_capability);
}

TEST(HardwareConfig, RejectsUnsupportedPeripheralAdapter) {
    auto document = lab_document();
    document["bluetooth"] = {{"present", true}, {"adapter", "unknown"}};
    expect_invalid(document, DiagnosticCode::unsupported_adapter);
}

TEST(HardwareConfig, RejectsMissingPeripheralDetails) {
    auto document = lab_document();
    document["wifi"] = {{"present", true}};
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, RejectsDuplicateWifiModes) {
    auto document = lab_document();
    document["wifi"] = {{"present", true}, {"adapter", "linux_wifi"}, {"allowed_modes", {"sta", "sta"}}};
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, RejectsResourceBudgetAboveValidationCeiling) {
    auto document = lab_document();
    document["resource_limits"]["max_tcp_connections"] = 513;
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, RejectsZeroResourceBudget) {
    auto document = lab_document();
    document["resource_limits"]["max_pending_control_requests"] = 0;
    expect_invalid(document, DiagnosticCode::schema_violation);
}

TEST(HardwareConfig, UnsupportedVersionNeverProducesInventory) {
    HardwareConfigLoader loader;
    const auto result = loader.load_file(source_path("tests/fixtures/unsupported-version.hardware.json"));
    EXPECT_FALSE(result.valid());
    EXPECT_TRUE(has_code(result, DiagnosticCode::unsupported_schema_version));
}

TEST(HardwareConfig, MalformedJsonIsRejected) {
    HardwareConfigLoader loader;
    const auto result = loader.load_file(source_path("tests/fixtures/malformed.hardware.json"));
    EXPECT_FALSE(result.valid());
    EXPECT_TRUE(has_code(result, DiagnosticCode::malformed_json));
}

TEST(HardwareConfig, DuplicateObjectKeysAreRejected) {
    HardwareConfigLoader loader;
    const auto result = loader.load_file(source_path("tests/fixtures/duplicate-key.hardware.json"));
    EXPECT_FALSE(result.valid());
    EXPECT_TRUE(has_code(result, DiagnosticCode::duplicate_json_key));
}

TEST(HardwareConfig, EscapedDuplicateNestedKeysAreRejected) {
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(R"({"nested":{"x":1,"\u0078":2}})");
    EXPECT_FALSE(result.valid());
    EXPECT_TRUE(has_code(result, DiagnosticCode::duplicate_json_key));
}

TEST(HardwareConfig, InvalidUtf8IsRejected) {
    HardwareConfigLoader loader;
    const std::string input = std::string("{\"field\":\"") + char(0xFF) + "\"}";
    const auto result = loader.validate_text(input);
    EXPECT_TRUE(has_code(result, DiagnosticCode::malformed_json));
}

TEST(HardwareConfig, OversizedInputIsRejectedBeforeParsing) {
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(std::string(sbk::edge::config::max_config_bytes + 1, ' '));
    EXPECT_TRUE(has_code(result, DiagnosticCode::input_too_large));
}

TEST(HardwareConfig, OutOfRangeJsonNumberIsAnInputError) {
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(R"({"schema_version":1e9999})");
    EXPECT_FALSE(result.valid());
    EXPECT_TRUE(has_code(result, DiagnosticCode::malformed_json));
}

TEST(HardwareConfig, LongStringsAreRejectedBeforeSchemaRegexWork) {
    auto document = lab_document();
    document["profile_id"] = std::string(sbk::edge::config::max_json_string_bytes + 1, 'a');
    expect_invalid(document, DiagnosticCode::input_too_complex);
}

TEST(HardwareConfig, ExcessiveObjectMembersAreRejected) {
    Json document = Json::object();
    for (int index = 0; index < 129; ++index) {
        document["field_" + std::to_string(index)] = 0;
    }
    expect_invalid(document, DiagnosticCode::input_too_complex);
}

TEST(HardwareConfig, ExcessiveNestingIsRejected) {
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(std::string(40, '[') + "0" + std::string(40, ']'));
    EXPECT_TRUE(has_code(result, DiagnosticCode::input_too_complex));
}

TEST(HardwareConfig, ExcessiveParseEventsAreRejected) {
    std::string input = "[";
    for (std::size_t index = 0; index < sbk::edge::config::max_parse_events; ++index) { input += "0,"; }
    input += "0]";
    HardwareConfigLoader loader;
    EXPECT_TRUE(has_code(loader.validate_text(input), DiagnosticCode::input_too_complex));
}

TEST(HardwareConfig, MissingFileAndDirectoryAreIoErrors) {
    HardwareConfigLoader loader;
    EXPECT_TRUE(has_code(loader.load_file(source_path("tests/no-such-hardware.json")),
                         DiagnosticCode::input_io_error));
    EXPECT_TRUE(has_code(loader.load_file(source_path("configs/lab")), DiagnosticCode::input_io_error));
}

TEST(HardwareConfig, DiagnosticsAreBoundedAndNoInventoryEscapesOnFailure) {
    auto document = lab_document();
    const auto port = document["rs485_ports"][0];
    document["rs485_ports"] = Json::array();
    for (int index = 0; index < 64; ++index) { document["rs485_ports"].push_back(port); }
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(document.dump());
    EXPECT_FALSE(result.valid());
    EXPECT_FALSE(result.inventory.has_value());
    EXPECT_EQ(result.diagnostics.size(), sbk::edge::config::max_diagnostics);
}

TEST(HardwareConfig, SchemaErrorsDoNotEchoInstanceValues) {
    auto document = lab_document();
    const std::string sensitive = "DO_NOT_ECHO_THIS_VALUE";
    document["profile_id"] = sensitive;
    HardwareConfigLoader loader;
    const auto result = loader.validate_text(document.dump());
    ASSERT_FALSE(result.valid());
    for (const auto& error : result.diagnostics) {
        EXPECT_EQ(error.message.find(sensitive), std::string::npos);
    }
}

class ReservedCollectionTest : public testing::TestWithParam<const char*> {};
TEST_P(ReservedCollectionTest, RejectsNonemptyUnsupportedCollection) {
    auto document = lab_document();
    document[GetParam()] = Json::array({{{"id", "not_implemented"}}});
    expect_invalid(document, DiagnosticCode::schema_violation);
}
INSTANTIATE_TEST_SUITE_P(FutureIo, ReservedCollectionTest,
    testing::Values("digital_inputs", "digital_outputs", "analog_inputs", "can_ports"));

class EthernetNameTest : public testing::TestWithParam<const char*> {};
TEST_P(EthernetNameTest, RejectsReservedLinuxNames) {
    auto document = lab_document();
    document["ethernet_ports"][0]["match"] = {{"name", GetParam()}};
    expect_invalid(document, DiagnosticCode::schema_violation);
}
INSTANTIATE_TEST_SUITE_P(ReservedLinuxInterfaces, EthernetNameTest, testing::Values(".", ".."));

class DottedEthernetNameTest : public testing::TestWithParam<const char*> {};
TEST_P(DottedEthernetNameTest, KeepsValidDottedNames) {
    auto document = lab_document();
    document["ethernet_ports"][0]["match"] = {{"name", GetParam()}};
    EXPECT_TRUE(HardwareConfigLoader{}.validate_text(document.dump()).valid());
}
INSTANTIATE_TEST_SUITE_P(ValidLinuxInterfaces, DottedEthernetNameTest,
    testing::Values("eth.0", ".eth", "..eth"));
}  // namespace
