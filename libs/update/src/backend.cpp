#include <sbk_edge/update/backend.hpp>
#include "clock_support.hpp"

namespace sbk::edge::update {
bool UpdateWindow::contains(ClockPair current) const noexcept {
    if (stop.stop_requested() || suspend_ms < 1 || suspend_ms > 1000 || !detail::valid_clock(issued) ||
        deadline_ms <= issued.monotonic_ms || deadline_ms > detail::max_clock_ms) { return false; }
    return current.monotonic_ms < deadline_ms && detail::continuous_clock(issued, current, suspend_ms);
}
std::optional<ClockPair> UpdateWindow::sample() const noexcept {
    if (!contains(issued)) { return {}; }
    const auto current = clock.now();
    return current && contains(*current) ? current : std::nullopt;
}
bool UpdateWindow::live() const noexcept { return sample().has_value(); }
}
