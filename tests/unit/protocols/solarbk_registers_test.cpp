#include <sbk_edge/modbus/solarbk_registers.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

namespace sbk::edge::modbus {
namespace {

// Aster e7dd23d1fc6d solarbk_profile_test.cpp, frozen wire words IR0..60.
constexpr SolarBkHeaderWords golden_empty{
    0x4245, 0x4C49, 0x4E4B, 0x2056, 0x3300, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x454D, 0x5054, 0x5900, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x002A, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
};

constexpr SolarBkHeaderWords golden_rich{
    0x4245, 0x4C49, 0x4E4B, 0x2056, 0x3300, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x5342, 0x4B2D, 0x5249, 0x4348, 0x2D30, 0x3030,
    0x3132, 0x3334, 0x0000, 0x0000, 0x002A, 0xFFFF, 0xFFFF, 0x7FB1,
    0x0539, 0x8203, 0x0000, 0x04D4, 0x0000, 0x1A02, 0x1871, 0x0002,
    0x0000, 0x0005, 0x0002, 0x0000, 0xFFFF, 0xFFFF, 0x0000, 0x0000,
    0x0000, 0x0000, 0xA5C3, 0xCDEF, 0x89AB, 0x6C00, 0x88CA, 0xBA98,
    0xFEDC, 0x0001, 0x0000, 0x0000, 0x8000, 0x9400, 0x7735, 0x5A3C,
    0x1DC0, 0xFFFE, 0x0000, 0x0001, 0x8000,
};

constexpr SolarBkHeaderWords golden_saturated{
    0x4245, 0x4C49, 0x4E4B, 0x2056, 0x3300, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x5341, 0x5400, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x002A, 0x0000, 0x0000, 0x0000,
    0x0000, 0x7D08, 0x0000, 0x0040, 0x0000, 0x0060, 0x0000, 0x0000,
    0x0000, 0x001E, 0x000F, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
};

SolarBkHeader header_with_serial(std::string_view serial) {
    SolarBkHeader header;
    std::ranges::copy(serial, header.serial.begin());
    return header;
}

void check_all_windows(const SolarBkHeader& header, const SolarBkHeaderWords& golden) {
    const auto encoded = encode_solarbk_header(header);
    ASSERT_EQ(encoded, golden);
    for (std::uint16_t address = 0; address < solarbk_header_words; ++address) {
        for (std::size_t count = 1; count <= golden.size() - address; ++count) {
            SolarBkHeaderWords output;
            output.fill(0xABCD);
            const auto window = std::span(output).first(count);
            ASSERT_TRUE(read_solarbk_header(encoded, address, window)) << address << '/' << count;
            ASSERT_TRUE(std::ranges::equal(window, std::span(golden).subspan(address, count))) << address << '/' << count;
            ASSERT_TRUE(std::ranges::all_of(std::span(output).subspan(count),
                [](auto word) { return word == 0xABCD; }));
        }
    }
}

TEST(SolarBkRegisters, EmptyGoldenAndAllWindows) {
    check_all_windows(header_with_serial("EMPTY"), golden_empty);
}

TEST(SolarBkRegisters, RichGoldenAndAllWindows) {
    auto header = header_with_serial("SBK-RICH-0001234");
    header.captured_at_epoch_seconds = UINT32_MAX;
    header.production_active_power_w = 87654321;
    header.production_capacity_w = (1ULL << 40) + 5;
    header.reactive_power_var = 33333.5 - 50.4;
    header.daily_energy_wh = 1234567.8 + 999.4;
    header.total_energy_wh = 9000000000000.4 + 1500.5;
    header.inverter_count = 5;
    header.meter_count = 2;
    header.feedback = {
        .flags = 0xA5C3U,
        .pv_controllable_capacity_w = 0x89ABCDEFU,
        .pcs_measured_power_w = -2'000'000'000,
        .pcs_available_charge_w = 0xFEDCBA98U,
        .pcs_available_discharge_w = 1U,
        .pv_applied_ceiling_w = 0x80000000U,
        .pcs_applied_target_w = 2'000'000'000,
        .reasons = 0x5A3CU,
        .pv_measured_power_w = -123456,
        .grid_power_w = -2'147'483'647,
    };
    check_all_windows(header, golden_rich);
}

TEST(SolarBkRegisters, SaturatedCountGoldenAndAllWindows) {
    auto header = header_with_serial("SAT");
    header.reactive_power_var = 32 * 1000.25;
    header.daily_energy_wh = 32 * 2000.25;
    header.total_energy_wh = 32 * 3000.25;
    header.inverter_count = 32;
    header.meter_count = 20;
    check_all_windows(header, golden_saturated);
}

TEST(SolarBkRegisters, RejectsOutOfRangeWithoutTouchingOutput) {
    std::array<std::uint16_t, 2> output{0x1234, 0x5678};
    const auto original = output;
    EXPECT_FALSE(read_solarbk_header(golden_rich, 60, output));
    EXPECT_FALSE(read_solarbk_header(golden_rich, 61, output));
    EXPECT_FALSE(read_solarbk_header(golden_rich, UINT16_MAX, output));
    EXPECT_FALSE(read_solarbk_header(golden_rich, 0, {}));
    EXPECT_EQ(output, original);
}

TEST(SolarBkRegisters, HandlesNonFiniteAndIntegerExtrema) {
    auto header = header_with_serial(std::string_view("A\0HIDDEN", 8));
    header.production_active_power_w = std::numeric_limits<double>::infinity();
    header.reactive_power_var = -std::numeric_limits<double>::max();
    header.daily_energy_wh = std::numeric_limits<double>::quiet_NaN();
    header.total_energy_wh = std::numeric_limits<double>::max();
    auto words = encode_solarbk_header(header);
    EXPECT_EQ(words[10], 0x4100);
    EXPECT_EQ(words[11], 0);
    EXPECT_EQ(words[23], 0);
    EXPECT_EQ(words[24], 0);
    EXPECT_EQ(words[25], 0);
    EXPECT_EQ(words[26], 0x8000);
    EXPECT_EQ(words[27], 0);
    EXPECT_EQ(words[28], 0);
    EXPECT_TRUE(std::ranges::all_of(std::span(words).subspan<29, 4>(), [](auto word) { return word == UINT16_MAX; }));

    header = header_with_serial("12345678901234567890");
    header.production_active_power_w = -1.0;
    header.reactive_power_var = -0.5;
    header.total_energy_wh = -500.0;
    words = encode_solarbk_header(header);
    EXPECT_EQ(words[19], 0x3930);
    EXPECT_EQ(words[20], 42);
    EXPECT_EQ(words[23], 0);
    EXPECT_EQ(words[25], UINT16_MAX);
    EXPECT_EQ(words[26], UINT16_MAX);
    EXPECT_EQ(words[29], 0);
}

}  // namespace
}  // namespace sbk::edge::modbus
