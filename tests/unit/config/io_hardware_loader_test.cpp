#include <sbk_edge/config/io_hardware_loader.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;

std::string read_file_text(const std::filesystem::path& path) {
    std::ifstream stream(path);
    EXPECT_TRUE(stream.is_open()) << path;
    std::ostringstream out;
    out << stream.rdbuf();
    return out.str();
}

std::filesystem::path repo_root() {
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
}

TEST(IoHardwareLoaderTest, LoadsV1EmptyAndV2PopulatedAndFormatsCapabilitiesJson) {
    IoHardwareConfigLoader loader;

    // 1. Existing v1 profile loads cleanly with empty DI/DO/AI/CAN collections.
    const auto v1 = loader.validate_file(repo_root() / "configs/lab/lab-1rs485-1eth.hardware.json");
    ASSERT_TRUE(v1.valid());
    EXPECT_EQ(v1.inventory->base.schema_version, 1U);
    EXPECT_TRUE(v1.inventory->digital_inputs.empty());
    EXPECT_TRUE(v1.inventory->digital_outputs.empty());
    EXPECT_TRUE(v1.inventory->analog_inputs.empty());
    EXPECT_TRUE(v1.inventory->can_ports.empty());

    const auto v1_res = domain::resolve_io_capabilities(*v1.inventory, {});
    EXPECT_FALSE(v1_res.startup_blocked);
    const auto v1_json = Json::parse(format_io_capabilities_json(*v1.inventory, v1_res));
    EXPECT_EQ(v1_json.at("digital_inputs").size(), 0U);
    EXPECT_EQ(v1_json.at("can_ports").size(), 0U);

    // 2. Extended v2 fixture loads DI/DO/AI/CAN and formats capabilities JSON cleanly.
    const auto v2 = loader.validate_file(repo_root() / "configs/lab/lab-io-extended-v2.hardware.json");
    ASSERT_TRUE(v2.valid());
    EXPECT_EQ(v2.inventory->base.schema_version, 2U);
    EXPECT_EQ(v2.inventory->digital_inputs.size(), 1U);
    EXPECT_EQ(v2.inventory->digital_outputs.size(), 1U);
    EXPECT_EQ(v2.inventory->analog_inputs.size(), 1U);
    EXPECT_EQ(v2.inventory->can_ports.size(), 1U);

    const std::vector<domain::IoAdapterCapability> adapters{
        {domain::IoPortKind::digital_input, "mock_di", true, {}},
        {domain::IoPortKind::digital_output, "mock_do", true, {}},
        {domain::IoPortKind::analog_input, "mock_ai", true, {}},
        {domain::IoPortKind::can_port, "mock_can", true, {"bms.can-v1"}},
    };
    const auto v2_res = domain::resolve_io_capabilities(*v2.inventory, adapters);
    EXPECT_FALSE(v2_res.startup_blocked);
    const auto v2_json = Json::parse(format_io_capabilities_json(*v2.inventory, v2_res));
    EXPECT_FALSE(v2_json.at("startup_blocked").get<bool>());
    EXPECT_EQ(v2_json.at("digital_inputs").size(), 1U);
    EXPECT_EQ(v2_json.at("can_ports")[0].at("protocol_ready").get<bool>(), true);
}

TEST(IoHardwareLoaderTest, RejectsDuplicateIdsGpioCollisionBadRangeAndMockInProduction) {
    IoHardwareConfigLoader loader;
    const auto base_doc = Json::parse(read_file_text(repo_root() / "configs/lab/lab-io-extended-v2.hardware.json"));

    // Duplicate ID across RS485 and DI
    auto dup_id = base_doc;
    dup_id["digital_inputs"][0]["id"] = "rs485_1";
    EXPECT_FALSE(loader.validate_text(dup_id.dump()).valid());

    // Duplicate GPIO device:line between DI and DO
    auto dup_gpio = base_doc;
    dup_gpio["digital_outputs"][0]["line"] = 4;
    EXPECT_FALSE(loader.validate_text(dup_gpio.dump()).valid());

    // Invalid analog range min_value >= max_value
    auto bad_ai = base_doc;
    bad_ai["analog_inputs"][0]["min_value"] = 20.0;
    bad_ai["analog_inputs"][0]["max_value"] = 20.0;
    EXPECT_FALSE(loader.validate_text(bad_ai.dump()).valid());

    // Duplicate interface between Ethernet and CAN
    auto dup_iface = base_doc;
    dup_iface["can_ports"][0]["interface"] = "eth0";
    EXPECT_FALSE(loader.validate_text(dup_iface.dump()).valid());

    // Mock adapter rejected in production environment
    auto prod_mock = base_doc;
    prod_mock["environment"] = "production";
    prod_mock["rs485_ports"][0]["adapter"] = "linux_termios";
    prod_mock["rs485_ports"][0]["direction"]["backend"] = "kernel_rs485";
    EXPECT_FALSE(loader.validate_text(prod_mock.dump()).valid());
}

}  // namespace
}  // namespace sbk::edge::config
