#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace sbk::edge::fixtures::sg33cx {

constexpr std::uint16_t identity_address = 4989;
constexpr std::uint16_t telemetry_address = 5002;
constexpr std::uint16_t device_code = 0x2c00;
constexpr std::array<std::uint16_t, 11> identity{0x5345, 0x5249, 0x414c, 0x4c41, 0x4230, 0x3031, 0, 0, 0, 0, device_code};
constexpr auto telemetry = [] {
    std::array<std::uint16_t, 43> words{};
    words[0] = 12;
    words[1] = 0x2345;
    words[2] = 0x0001;
    words[16] = 2300;
    words[28] = 28000;
    words[33] = 500;
    return words;
}();

constexpr double generated_daily_wh = 1200.0;
constexpr double generated_total_wh = 74565000.0;
constexpr double voltage_v = 230.0;
constexpr double active_power_w = 28000.0;
constexpr double frequency_hz = 50.0;

constexpr std::span<const std::uint16_t> words_at(std::uint16_t address) {
    if (address == identity_address) { return identity; }
    if (address == telemetry_address) { return telemetry; }
    return {};
}

}  // namespace sbk::edge::fixtures::sg33cx
