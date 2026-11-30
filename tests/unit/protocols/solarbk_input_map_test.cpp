#include <sbk_edge/modbus/solarbk_registers.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::modbus {
namespace {
using namespace std::chrono_literals;
using domain::DeviceSnapshot;
using domain::DeviceSnapshotBinding;
using domain::PointId;
using domain::PointQuality;
using domain::PointSample;
using Class = SolarBkDeviceClass;
using Block = std::array<std::uint16_t, solarbk_device_stride>;

constexpr domain::RuntimeEpoch epoch{{1}};
constexpr domain::RuntimeEpoch reboot_epoch{{2}};
constexpr DeviceSnapshot::TimePoint capture{10s};

SolarBkInventoryDevice device(std::uint32_t id, Class kind, std::string_view profile,
    std::string_view product = {}, std::string_view serial = {}) {
    SolarBkInventoryDevice result;
    result.expected = {epoch, id, 1, 1};
    result.device_class = kind;
    result.profile_id = profile;
    std::ranges::copy(product.substr(0, result.product.size()), result.product.begin());
    std::ranges::copy(serial.substr(0, result.serial.size()), result.serial.begin());
    return result;
}

PointSample good(PointId id, double value, std::uint16_t instance = 0, DeviceSnapshot::TimePoint sampled = capture) {
    return {{id, instance}, {PointQuality::good, value, sampled}};
}

std::shared_ptr<const DeviceSnapshot> snapshot(DeviceSnapshotBinding binding, std::initializer_list<PointSample> points,
    DeviceSnapshot::TimePoint received = capture) {
    auto built = domain::build_device_snapshot({1, binding, 1}, received, received,
        std::vector<PointSample>(points), 32);
    EXPECT_FALSE(built.error.has_value());
    return std::move(built.snapshot);
}

TEST(SolarBkInputMap, MatchesAsterDeviceBlocksAndWordOrder) {
    auto inverter = device(7, Class::inverter, "sma.sunspec", "STP 125-70", "3018173742");
    inverter.mppt_count = 1;
    inverter.snapshot = snapshot(inverter.expected, {
        good(PointId::active_power_total, 25000),
        good(PointId::reactive_power_total, -1200),
        good(PointId::daily_energy_generated, 123000),
        good(PointId::total_energy_generated, 8590000131000.0),
        good(PointId::power_factor_total, .987),
        good(PointId::frequency, 50),
        good(PointId::dc_mppt_voltage, 615.2, 1),
        good(PointId::dc_mppt_current, 12.3, 1),
        good(PointId::dc_mppt_power, 7566, 1),
    });
    auto meter = device(8, Class::meter, "mikro.dpm380", {}, "METER1");
    meter.snapshot = snapshot(meter.expected, {
        good(PointId::active_power_total, -4321),
        good(PointId::active_energy_imported, 123456),
    });
    const std::array devices{meter, inverter};
    const auto map = SolarBkInputMap::build({}, epoch, capture, 1s, devices);
    ASSERT_TRUE(map);

    // Aster e7dd23d1fc6d sample_snapshot and test_inverter_and_meter_offsets.
    Block expected_inverter{};
    const std::array<std::uint16_t, 5> inverter_product{0x5354, 0x5020, 0x3132, 0x352D, 0x3730};
    const std::array<std::uint16_t, 5> inverter_serial{0x3330, 0x3138, 0x3137, 0x3337, 0x3432};
    std::ranges::copy(inverter_product, expected_inverter.begin());
    std::ranges::copy(inverter_serial, expected_inverter.begin() + 10);
    expected_inverter[20] = 8;
    expected_inverter[21] = 1;
    expected_inverter[24] = 123;
    expected_inverter[26] = UINT16_MAX;
    expected_inverter[27] = UINT16_MAX;
    expected_inverter[28] = 25000;
    expected_inverter[30] = 0xFB50;
    expected_inverter[31] = UINT16_MAX;
    expected_inverter[34] = 987;
    expected_inverter[44] = 50;
    expected_inverter[58] = 1;
    expected_inverter[59] = 6152;
    expected_inverter[60] = 123;
    expected_inverter[61] = INT16_MAX;
    Block expected_meter{};
    const std::array<std::uint16_t, 6> meter_product{0x6D69, 0x6B72, 0x6F2E, 0x6470, 0x6D33, 0x3830};
    const std::array<std::uint16_t, 3> meter_serial{0x4D45, 0x5445, 0x5231};
    std::ranges::copy(meter_product, expected_meter.begin());
    std::ranges::copy(meter_serial, expected_meter.begin() + 10);
    expected_meter[20] = 1;
    expected_meter[21] = 1;
    expected_meter[48] = 0xEF1F;
    expected_meter[49] = UINT16_MAX;
    expected_meter[82] = 0xE240;
    expected_meter[83] = 0x0001;
    Block actual;
    ASSERT_TRUE(map->read(solarbk_inverter_base, actual, capture));
    EXPECT_EQ(actual, expected_inverter);
    ASSERT_TRUE(map->read(solarbk_meter_base, actual, capture));
    EXPECT_EQ(actual, expected_meter);
}

TEST(SolarBkInputMap, WindowsCrossHeaderAndUpToThreePopulatedSlots) {
    const std::array devices{device(90, Class::inverter, "sungrow.string-inverter", "THIRD"),
        device(20, Class::inverter, "sungrow.string-inverter", "FIRST"),
        device(45, Class::inverter, "unknown.profile", "SECOND")};
    const auto map = SolarBkInputMap::build({}, epoch, capture, 1s, devices);
    ASSERT_TRUE(map);
    std::array<std::uint16_t, solarbk_max_read_words> words;

    ASSERT_TRUE(map->read(57, words, capture));
    EXPECT_TRUE(std::ranges::all_of(std::span(words).first(43), [](auto word) { return word == 0; }));
    EXPECT_EQ(words[43], 0x4649);  // FIRST at IR100.
    EXPECT_EQ(words[63], 14);

    ASSERT_TRUE(map->read(219, words, capture));
    EXPECT_EQ(words[0], 0);
    EXPECT_EQ(words[1], 0x5345);  // SECOND at IR220.
    EXPECT_EQ(words[21], 0);      // Unknown profile, slot retained.
    EXPECT_EQ(words[121], 0x5448);  // THIRD at IR340.
    EXPECT_EQ(words[122], 0x4952);

    ASSERT_TRUE(map->read(5499, words, capture));  // Meter / reserved irradiation boundary.
    EXPECT_TRUE(std::ranges::all_of(words, [](auto word) { return word == 0; }));
    ASSERT_TRUE(map->read(5649, std::span(words).first(1), capture));
    EXPECT_EQ(words.front(), 0);
    words.fill(0xBEEF);
    EXPECT_FALSE(map->read(5649, words, capture));
    EXPECT_FALSE(map->read(5650, std::span(words).first(1), capture));
    EXPECT_FALSE(map->read(0, {}, capture));
    std::array<std::uint16_t, solarbk_max_read_words + 1> oversized{};
    EXPECT_FALSE(map->read(0, oversized, capture));
    EXPECT_TRUE(std::ranges::all_of(words, [](auto word) { return word == 0xBEEF; }));
}

TEST(SolarBkInputMap, KeepsOfflineIdentityAndAgesEachPoint) {
    auto meter = device(1, Class::meter, "schneider.pm5300", {}, "SITE-PCC");
    meter.meter_role = SolarBkMeterRole::grid;
    meter.snapshot = snapshot(meter.expected, {
        good(PointId::active_power_total, -2500, 0, capture - 500ms),
        good(PointId::voltage_l1_n, 229.5),
        {{PointId::frequency}, {PointQuality::communication_error, {}, capture}},
    });
    const auto map = SolarBkInputMap::build({}, epoch, capture, 1s, std::span(&meter, 1));
    ASSERT_TRUE(map);
    Block words;
    ASSERT_TRUE(map->read(3700, words, capture));
    EXPECT_EQ(words[20], 38);
    EXPECT_EQ(words[21], 1);
    EXPECT_EQ(words[30], 77);  // Aster mean uses missing phases as zero.
    EXPECT_EQ(words[32], 230);
    EXPECT_EQ(words[46], 0);
    EXPECT_EQ(words[48], 0xF63C);
    EXPECT_EQ(words[49], UINT16_MAX);
    EXPECT_EQ(words[110], 2);

    ASSERT_TRUE(map->read(3700, words, capture + 501ms));
    EXPECT_EQ(words[21], 1);
    EXPECT_EQ(words[32], 230);
    EXPECT_EQ(words[48], 0);
    EXPECT_EQ(words[49], 0);
    const auto before = words;
    EXPECT_FALSE(map->read(3700, words, capture + 1001ms));
    EXPECT_FALSE(map->read(3700, words, capture - 1ms));
    EXPECT_EQ(words, before);

    meter.expected.runtime_epoch = reboot_epoch;
    ++meter.expected.identity_generation;
    const auto rebooted = SolarBkInputMap::build({}, reboot_epoch, capture, 1s, std::span(&meter, 1));
    ASSERT_TRUE(rebooted);
    ASSERT_TRUE(rebooted->read(3700, words, capture));
    EXPECT_EQ(words[10], 0x5349);
    EXPECT_EQ(words[20], 38);
    EXPECT_TRUE(std::ranges::all_of(std::span(words).subspan(21), [](auto word) { return word == 0; }));
    ASSERT_TRUE(map->read(3700, words, capture));
    EXPECT_EQ(words[21], 1);
    EXPECT_EQ(words[48], 0xF63C);
}

TEST(SolarBkInputMap, BoundedInventoryReportsEveryUnmappedId) {
    std::vector<SolarBkInventoryDevice> devices;
    for (std::uint32_t id = 31; id != 0; --id) { devices.push_back(device(id, Class::inverter, "sungrow.string-inverter")); }
    for (std::uint32_t id = 116; id > 100; --id) { devices.push_back(device(id, Class::meter, "schneider.pm5300")); }
    devices.push_back(device(200, Class::irradiation, "sensor"));
    devices.push_back(device(201, Class::other, "eh12.emu"));
    for (std::uint32_t id = 500; devices.size() < solarbk_max_inventory; ++id) {
        devices.push_back(device(id, Class::other, "other"));
    }
    const auto map = SolarBkInputMap::build({}, epoch, capture, 1s, devices);
    ASSERT_TRUE(map);
    const auto& coverage = map->coverage();
    EXPECT_EQ(coverage.configured, 300U);
    EXPECT_EQ(coverage.inverter_slots, 30U);
    EXPECT_EQ(coverage.meter_slots, 15U);
    EXPECT_EQ(coverage.irradiation_configured, 1U);
    ASSERT_EQ(coverage.unmapped_device_ids.size(), 255U);
    const std::array<std::uint32_t, 5> first_ids{31, 116, 200, 201, 500};
    EXPECT_TRUE(std::ranges::equal(std::span(coverage.unmapped_device_ids).first(5), first_ids));
    EXPECT_EQ(coverage.unmapped_device_ids.back(), 750U);
    std::array<std::uint16_t, 3> header_counts;
    ASSERT_TRUE(map->read(33, header_counts, capture));
    EXPECT_EQ(header_counts, (std::array<std::uint16_t, 3>{30, 15, 0}));

    devices.push_back(device(751, Class::other, "other"));
    EXPECT_FALSE(SolarBkInputMap::build({}, epoch, capture, 1s, devices));
    devices.pop_back();
    devices.back().expected.device_id = 1;
    EXPECT_FALSE(SolarBkInputMap::build({}, epoch, capture, 1s, devices));
    EXPECT_FALSE(SolarBkInputMap::build({}, reboot_epoch, capture, 1s, std::span(devices).first(2)));
    EXPECT_FALSE(SolarBkInputMap::build({}, epoch, capture, 0s, {}));
}

}  // namespace
}  // namespace sbk::edge::modbus
