#pragma once

#include <sbk_edge/update/trial_health.hpp>
#include <cstdint>
#include <limits>
#include <optional>
#include <time.h>

namespace sbk::edge::update::development {
// Private CLI clock: a descheduled bracket is inconclusive, never a sample.
template<class Read>
std::optional<ClockPair> sample_lab_clock(Read&& read) noexcept {
    constexpr unsigned maximum_brackets = 4;
    constexpr std::int64_t maximum_bracket_ms = 2;
    const auto milliseconds = [](timespec value) -> std::optional<std::int64_t> {
        if (value.tv_sec < 0 || value.tv_sec > std::numeric_limits<std::int64_t>::max() / 4000 ||
            value.tv_nsec < 0 || value.tv_nsec >= 1'000'000'000) { return {}; }
        return static_cast<std::int64_t>(value.tv_sec) * 1000 + value.tv_nsec / 1'000'000;
    };
    for (unsigned attempt = 0; attempt < maximum_brackets; ++attempt) {
        timespec first{}, boot{}, last{};
        if (read(CLOCK_MONOTONIC, &first) || read(CLOCK_BOOTTIME, &boot) || read(CLOCK_MONOTONIC, &last)) { return {}; }
        const auto a = milliseconds(first), b = milliseconds(boot), c = milliseconds(last);
        if (!a || !b || !c || *c < *a) { return {}; }
        if (*c - *a <= maximum_bracket_ms) { return ClockPair{*a, *b}; }
    }
    return {};
}
}  // namespace sbk::edge::update::development
