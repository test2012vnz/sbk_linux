#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace sbk::edge::fixtures::pm5300 {

constexpr std::uint16_t energy_address = 2699;
constexpr std::uint16_t ac_address = 2999;
constexpr std::uint16_t frequency_address = 3109;
constexpr std::array<std::uint16_t, 24> energy{0x3fa0, 0, 0, 0};
constexpr auto ac = [] {
    std::array<std::uint16_t, 94> words{};
    words[28] = 0x4365;
    words[29] = 0x8080;
    words[60] = 0xc020;
    return words;
}();
constexpr std::array<std::uint16_t, 2> frequency{0x4248, 0};
constexpr std::array<std::uint16_t, 2> invalid_float{0x7fc0, 0};

constexpr double imported_wh = 1250.0;
constexpr double exported_wh = 0.0;
constexpr double voltage_v = 229.501953125;
constexpr double active_power_w = -2500.0;
constexpr double frequency_hz = 50.0;

constexpr std::span<const std::uint16_t> words_at(std::uint16_t address) {
    if (address == energy_address) { return energy; }
    if (address == ac_address) { return ac; }
    if (address == frequency_address) { return frequency; }
    return {};
}

}  // namespace sbk::edge::fixtures::pm5300
