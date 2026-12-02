#pragma once
#include <sbk_edge/update/trial_health.hpp>
#include <cstdlib>
#include <limits>

namespace sbk::edge::update::detail {
inline constexpr auto max_clock_ms = std::numeric_limits<std::int64_t>::max() / 4;
inline bool valid_clock(ClockPair value) noexcept {
    return value.monotonic_ms >= 0 && value.monotonic_ms <= max_clock_ms && value.boottime_ms >= 0 && value.boottime_ms <= max_clock_ms &&
        value.boottime_ms - value.monotonic_ms >= -2;
}
inline bool continuous_clock(ClockPair first, ClockPair current, std::int64_t tolerance) noexcept {
    return valid_clock(first) && valid_clock(current) && current.monotonic_ms >= first.monotonic_ms && current.boottime_ms >= first.boottime_ms &&
        std::abs((current.boottime_ms - current.monotonic_ms) - (first.boottime_ms - first.monotonic_ms)) <= tolerance;
}
}
