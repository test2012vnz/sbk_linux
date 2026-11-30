#pragma once

#include <array>
#include <cstdint>

namespace sbk::edge::fixtures::eh12 {

inline constexpr std::uint16_t aggregate_address = 100;
inline constexpr std::uint16_t faulted_pcs_address = 203;
inline constexpr std::uint16_t health_address = 218;
inline constexpr std::uint16_t fixture_readback_address = 0;
inline constexpr std::array<std::uint16_t, 2> mismatched_readback{0xffff, 0xfed4}; // -300 W
inline constexpr std::array<std::uint16_t, 2> matching_readback{0xffff, 0xff38}; // -200 W
inline constexpr auto discharging = [] {
    std::array<std::uint16_t, 53> words{};
    words[4] = 675;
    words[5] = 980;
    words[14] = 28;
    words[15] = 1;
    words[16] = 3;
    words[21] = 3;
    words[26] = 17;
    return words;
}();
inline constexpr auto charging = [] {
    auto words = discharging;
    words[25] = 0xffff;
    words[26] = 0xfffe;
    return words;
}();
inline constexpr auto idle = [] {
    auto words = discharging;
    words[26] = 0;
    return words;
}();
inline constexpr std::array<std::uint16_t, 20> health_clean{};
inline constexpr auto health_alarm = [] {
    auto health = health_clean;
    health[19] = 1;
    return health;
}();

}  // namespace sbk::edge::fixtures::eh12
