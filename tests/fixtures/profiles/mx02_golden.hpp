#pragma once

#include "sg33cx_golden.hpp"

namespace sbk::edge::fixtures::mx02 {
inline constexpr auto telemetry = [] {
    auto words = sg33cx::telemetry;
    words[30] = 42'000;
    words[31] = 0;
    return words;
}();
inline constexpr double a_power_w = 28'000.0;
inline constexpr double b_power_w = 42'000.0;
}  // namespace sbk::edge::fixtures::mx02
