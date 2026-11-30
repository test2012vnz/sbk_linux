#include <sbk_edge/profiles/modbus_read_profile.hpp>
#include <sbk_edge/profiles/eh12_health.hpp>

#include "profiles/pm5300_golden.hpp"
#include "profiles/sg33cx_golden.hpp"
#include "profiles/eh12_golden.hpp"
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace sbk::edge::profiles {
namespace {
using domain::PointId;
using domain::PointQuality;
using namespace std::chrono_literals;
namespace gold = fixtures::pm5300;
namespace inverter = fixtures::sg33cx;
namespace pcs = fixtures::eh12;
const std::filesystem::path pm5300_file = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/device-profiles/schneider-pm5300-v1.json";
const std::filesystem::path sg33cx_file = pm5300_file.parent_path() / "sungrow-sg33cx-v1.json";
const std::filesystem::path eh12_file = pm5300_file.parent_path() / "eh12-emu-v1.json";
constexpr auto sampled_at = domain::DeviceSnapshot::TimePoint{20s};

std::string file_text(const std::filesystem::path& source) {
    std::ifstream file(source);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void expect_mutation(std::string_view original, std::string_view replacement, ReadProfileError error,
    const std::filesystem::path& source = pm5300_file) {
    auto text = file_text(source);
    const auto position = text.find(original);
    ASSERT_NE(position, text.npos);
    text.replace(position, original.size(), replacement);
    const auto result = load_modbus_read_profile(text);
    EXPECT_FALSE(result.profile);
    EXPECT_EQ(result.error, error);
}

TEST(ModbusReadProfile, LoadsPm5300AndDecodesIndependentWords) {
    const auto loaded = load_modbus_read_profile_file(pm5300_file);
    ASSERT_TRUE(loaded.profile);
    EXPECT_FALSE(loaded.error);
    const auto& profile = *loaded.profile;
    EXPECT_EQ(profile.id(), "schneider.pm5300");
    EXPECT_EQ(profile.revision(), 1U);
    EXPECT_EQ(profile.function(), ReadFunction::holding_registers);
    EXPECT_FALSE(profile.identity());
    EXPECT_EQ(profile.point_count(), 5U);
    ASSERT_EQ(profile.blocks().size(), 3U);
    std::array<domain::PointSample, 5> output{};
    std::span remaining{output};
    std::size_t written = 0;
    for (std::size_t index = 0; index < profile.blocks().size(); ++index) {
        const auto& block = profile.blocks()[index];
        const auto words = gold::words_at(block.address);
        ASSERT_EQ(words.size(), block.count);
        const auto decoded = profile.decode_block(index, BlockRead::received, words, sampled_at, remaining.subspan(written));
        ASSERT_EQ(decoded, block.points.size());
        written += *decoded;
    }
    constexpr std::array ids{PointId::active_energy_imported, PointId::active_energy_exported, PointId::voltage_l1_n,
        PointId::active_power_total, PointId::frequency};
    constexpr std::array values{gold::imported_wh, gold::exported_wh, gold::voltage_v, gold::active_power_w, gold::frequency_hz};
    EXPECT_EQ(written, output.size());
    for (std::size_t index = 0; index < output.size(); ++index) {
        EXPECT_EQ(output[index].key.id, ids[index]);
        EXPECT_EQ(output[index].reading.quality, PointQuality::good);
        EXPECT_EQ(output[index].reading.value, values[index]);
        EXPECT_EQ(output[index].reading.sampled_at, sampled_at);
    }
}

TEST(ModbusReadProfile, InvalidAndMissingWordsNeverBecomeNumericSamples) {
    const auto loaded = load_modbus_read_profile_file(pm5300_file);
    ASSERT_TRUE(loaded.profile);
    const auto& profile = *loaded.profile;
    std::array<domain::PointSample, 1> output{};
    ASSERT_EQ(profile.decode_block(2, BlockRead::received, gold::invalid_float, sampled_at, output), 1U);
    EXPECT_EQ(output[0].reading.quality, PointQuality::invalid_value);
    EXPECT_FALSE(output[0].reading.value);
    const std::array<std::uint16_t, 2> infinity{0x7f80, 0};
    ASSERT_EQ(profile.decode_block(2, BlockRead::received, infinity, sampled_at, output), 1U);
    EXPECT_EQ(output[0].reading.quality, PointQuality::invalid_value);
    ASSERT_EQ(profile.decode_block(2, BlockRead::received, std::span(gold::frequency).first(1), sampled_at, output), 1U);
    EXPECT_EQ(output[0].reading.quality, PointQuality::communication_error);
    EXPECT_FALSE(output[0].reading.value);
    ASSERT_EQ(profile.decode_block(2, BlockRead::configuration_error, gold::frequency, sampled_at, output), 1U);
    EXPECT_EQ(output[0].reading.quality, PointQuality::configuration_error);
    EXPECT_FALSE(output[0].reading.sampled_at);
}

TEST(ModbusReadProfile, InvalidDimensionsDoNotTouchOutput) {
    const auto loaded = load_modbus_read_profile_file(pm5300_file);
    ASSERT_TRUE(loaded.profile);
    std::array<domain::PointSample, 1> output{{{{PointId::frequency, 0}, {PointQuality::good, 99.0, sampled_at}}}};
    EXPECT_FALSE(loaded.profile->decode_block(0, BlockRead::received, gold::energy, sampled_at, output));
    EXPECT_FALSE(loaded.profile->decode_block(3, BlockRead::received, gold::energy, sampled_at, output));
    EXPECT_EQ(output[0].reading.value, 99.0);
}

TEST(ModbusReadProfile, RejectsVersionUnknownMembersAndShape) {
    expect_mutation("\"schema_version\": 1", "\"schema_version\": 2", ReadProfileError::schema);
    expect_mutation("\"function\": 3", "\"function\": 3.0", ReadProfileError::schema);
    expect_mutation("\"function\": 3", "\"function\": 16", ReadProfileError::schema);
    expect_mutation("\"address\": 2699", "\"address\": 2699, \"write\": true", ReadProfileError::schema);
    expect_mutation("\"count\": 94", "\"count\": 126", ReadProfileError::schema);
    expect_mutation("\"address\": 2999", "\"address\": 18446744073709551615", ReadProfileError::schema);
}

TEST(ModbusReadProfile, RejectsInvalidAddressOffsetsAndPointKeys) {
    expect_mutation("\"address\": 2999", "\"address\": 65535", ReadProfileError::mapping);
    expect_mutation("\"address\": 2999", "\"address\": 2700", ReadProfileError::mapping);
    expect_mutation("\"word_offset\": 60", "\"word_offset\": 93", ReadProfileError::mapping);
    expect_mutation("ac.active_power.total", "ac.voltage.l1_n", ReadProfileError::mapping);
    expect_mutation("ac.active_power.total", "unknown.point", ReadProfileError::mapping);
    expect_mutation("\"instance\": 0", "\"instance\": 1", ReadProfileError::mapping);
    expect_mutation("\"scale\": 1000.0", "\"scale\": 0", ReadProfileError::mapping);
}

TEST(ModbusReadProfile, RejectsInvalidOrExcessiveJsonAndUnreadableFile) {
    expect_mutation("\"address\": 2699", "\"address\": 2699, \"address\": 2700", ReadProfileError::duplicate_key);
    EXPECT_EQ(load_modbus_read_profile("{").error, ReadProfileError::malformed_json);
    EXPECT_EQ(load_modbus_read_profile(std::string_view("{}\0x", 4)).error, ReadProfileError::malformed_json);
    EXPECT_EQ(load_modbus_read_profile("[[[[[[[[[[0]]]]]]]]]]").error, ReadProfileError::input_too_complex);
    EXPECT_EQ(load_modbus_read_profile(std::string(max_profile_bytes + 1, ' ')).error, ReadProfileError::input_too_large);
    EXPECT_EQ(load_modbus_read_profile_file(pm5300_file.parent_path()).error, ReadProfileError::input_io);
}

TEST(ModbusReadProfile, LoadsSg33cxIdentityAndDecodesWordOrder) {
    const auto loaded = load_modbus_read_profile_file(sg33cx_file);
    ASSERT_TRUE(loaded.profile);
    const auto& profile = *loaded.profile;
    EXPECT_EQ(profile.id(), "sungrow.string-inverter");
    EXPECT_EQ(profile.variant(), "sg33cx");
    EXPECT_EQ(profile.function(), ReadFunction::input_registers);
    ASSERT_TRUE(profile.identity());
    EXPECT_EQ(profile.identity()->address, inverter::identity_address);
    EXPECT_EQ(profile.identity()->count, inverter::identity.size());
    EXPECT_TRUE(profile.matches_device(inverter::identity));
    auto wrong_device = inverter::identity;
    wrong_device[10] = 0x2c02;
    EXPECT_FALSE(profile.matches_device(wrong_device));
    EXPECT_FALSE(profile.matches_device(std::span(inverter::identity).first(10)));
    ASSERT_EQ(profile.blocks().size(), 1U);
    EXPECT_EQ(profile.blocks()[0].address, inverter::telemetry_address);
    std::array<domain::PointSample, 5> output{};
    ASSERT_EQ(profile.decode_block(0, BlockRead::received, inverter::telemetry, sampled_at, output), 5U);
    constexpr std::array values{inverter::generated_daily_wh, inverter::generated_total_wh, inverter::voltage_v,
        inverter::active_power_w, inverter::frequency_hz};
    constexpr std::array ids{PointId::daily_energy_generated, PointId::total_energy_generated, PointId::voltage_l1_n,
        PointId::active_power_total, PointId::frequency};
    for (std::size_t index = 0; index < output.size(); ++index) {
        EXPECT_EQ(output[index].key.id, ids[index]);
        EXPECT_EQ(output[index].reading.quality, PointQuality::good);
        EXPECT_EQ(output[index].reading.value, values[index]);
    }
}

TEST(ModbusReadProfile, Sg33cxDropsSentinelsByWidthAndKeepsZero) {
    const auto loaded = load_modbus_read_profile_file(sg33cx_file);
    ASSERT_TRUE(loaded.profile);
    auto words = inverter::telemetry;
    words[0] = 0;
    words[16] = 0xffff;
    words[28] = words[29] = 0xffff;
    std::array<domain::PointSample, 5> output{};
    ASSERT_EQ(loaded.profile->decode_block(0, BlockRead::received, words, sampled_at, output), 5U);
    EXPECT_EQ(output[0].reading.quality, PointQuality::good);
    EXPECT_EQ(output[0].reading.value, 0.0);
    for (const auto index : {2U, 3U}) {
        EXPECT_EQ(output[index].reading.quality, PointQuality::invalid_value);
        EXPECT_FALSE(output[index].reading.value);
    }
}

TEST(ModbusReadProfile, Sg33cxRejectsInconsistentIdentityFunctionAndFormat) {
    expect_mutation("\"function\": 4", "\"function\": 6", ReadProfileError::schema, sg33cx_file);
    expect_mutation("\"word_order\": \"lsw_first\"", "\"word_order\": \"msw_first\"", ReadProfileError::schema, sg33cx_file);
    expect_mutation("\"word_offset\": 10", "\"word_offset\": 11", ReadProfileError::mapping, sg33cx_file);
    expect_mutation("\"address\": 4989", "\"address\": 65530", ReadProfileError::mapping, sg33cx_file);
    expect_mutation("\"format\": \"uint32\"", "\"format\": \"float32\"", ReadProfileError::schema, sg33cx_file);
    expect_mutation("\"word_offset\": 28", "\"word_offset\": 42", ReadProfileError::mapping, sg33cx_file);
}

TEST(ModbusReadProfile, Eh12DecodesChargeDischargeAndLimits) {
    const auto loaded = load_modbus_read_profile_file(eh12_file);
    ASSERT_TRUE(loaded.profile);
    EXPECT_EQ(loaded.profile->function(), ReadFunction::input_registers);
    EXPECT_EQ(loaded.profile->transport(), ReadTransport::tcp);
    EXPECT_EQ(loaded.profile->id(), "eh12.emu");
    ASSERT_EQ(loaded.profile->blocks().size(), 1U);
    EXPECT_EQ(loaded.profile->blocks()[0].address, pcs::aggregate_address);
    EXPECT_EQ(loaded.profile->blocks()[0].count, pcs::discharging.size());
    std::array<domain::PointSample, 6> output{};
    for (const auto& [words, power] : {std::pair{pcs::discharging, 1700.0}, std::pair{pcs::charging, -200.0}, std::pair{pcs::idle, 0.0}}) {
        ASSERT_EQ(loaded.profile->decode_block(0, BlockRead::received, words, sampled_at, output), 6U);
        constexpr std::array ids{PointId::battery_state_of_charge, PointId::battery_state_of_health, PointId::battery_charge_power_limit,
            PointId::battery_discharge_power_limit, PointId::battery_operating_state, PointId::battery_active_power};
        const std::array values{67.5, 98.0, 2800.0, 6553900.0, 3.0, power};
        for (std::size_t index = 0; index < output.size(); ++index) {
            EXPECT_EQ(output[index].key.id, ids[index]);
            EXPECT_EQ(output[index].reading.quality, PointQuality::good);
            EXPECT_EQ(output[index].reading.value, values[index]);
        }
    }
}

TEST(ModbusReadProfile, Eh12BoundsApplyWithoutBorrowingSungrowSentinel) {
    const auto loaded = load_modbus_read_profile_file(eh12_file);
    ASSERT_TRUE(loaded.profile);
    auto words = pcs::charging;
    words[4] = 1001;
    words[5] = 1000;
    words[21] = 6;
    words[26] = 0xffff;
    std::array<domain::PointSample, 6> output{};
    ASSERT_EQ(loaded.profile->decode_block(0, BlockRead::received, words, sampled_at, output), 6U);
    EXPECT_EQ(output[0].reading.quality, PointQuality::invalid_value);
    EXPECT_FALSE(output[0].reading.value);
    EXPECT_EQ(output[1].reading.value, 100.0);
    EXPECT_EQ(output[4].reading.quality, PointQuality::invalid_value);
    EXPECT_FALSE(output[4].reading.value);
    EXPECT_EQ(output[5].reading.value, -100.0);
    expect_mutation("\"maximum\": 100", "\"maximum\": -1", ReadProfileError::mapping, eh12_file);
    expect_mutation("\"protocol\": \"modbus_tcp\"", "\"protocol\": \"modbus_rtu\"", ReadProfileError::schema, eh12_file);
}

TEST(ModbusReadProfile, Eh12FaultRequiresBothResponsesAndUsesOnlyAlarmWords) {
    const std::array<std::uint16_t, 1> no_fault{0}, faulted{1};
    auto non_alarm = pcs::health_clean;
    non_alarm[9] = 1;
    EXPECT_EQ(eh12::battery_fault(no_fault, non_alarm, sampled_at).reading.value, 0.0);
    EXPECT_EQ(eh12::battery_fault(faulted, pcs::health_clean, sampled_at).reading.value, 1.0);
    EXPECT_EQ(eh12::battery_fault(no_fault, pcs::health_alarm, sampled_at).reading.value, 1.0);
    const auto missing = eh12::battery_fault(faulted, {}, sampled_at);
    EXPECT_EQ(missing.key.id, PointId::battery_fault);
    EXPECT_EQ(missing.reading.quality, PointQuality::communication_error);
    EXPECT_FALSE(missing.reading.value);
    EXPECT_FALSE(eh12::battery_fault({}, pcs::health_clean, sampled_at).reading.value);
}
}  // namespace
}  // namespace sbk::edge::profiles
