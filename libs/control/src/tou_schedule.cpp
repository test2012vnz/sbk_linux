#include <sbk_edge/control/tou_schedule.hpp>

#include <algorithm>

namespace sbk::edge::control {
namespace {

using namespace std::chrono;
constexpr auto minutes_per_day = 1440;
constexpr unsigned days_per_week = 7;
constexpr unsigned valid_weekdays = (1U << days_per_week) - 1;
constexpr int max_offset_minutes = 840;
constexpr int target_resolution_w = 100;
constexpr std::int32_t max_site_target_w = 1'000'000'000;
constexpr sys_days first_trusted_day{year{2000} / January / 1};
constexpr sys_days last_trusted_day{year{2100} / January / 1};

bool valid(TouWindow window) noexcept {
    return window.id != 0 && window.weekdays != 0 && window.weekdays <= valid_weekdays &&
        window.start_minute < minutes_per_day && window.end_minute < minutes_per_day &&
        window.start_minute != window.end_minute && window.target_w % target_resolution_w == 0 &&
        window.target_w >= -max_site_target_w && window.target_w <= max_site_target_w &&
        (window.priority == TouChargePriority::load_first || window.priority == TouChargePriority::charge_first);
}

struct MinuteRange {
    int start{};
    int end{};
};

std::array<MinuteRange, 2> ranges_on(TouWindow window, unsigned day) noexcept {
    if (!window.enabled) { return {}; }
    const bool overnight = window.end_minute < window.start_minute;
    const auto yesterday = (day + days_per_week - 1) % days_per_week;
    std::array<MinuteRange, 2> result{};
    if ((window.weekdays & (1U << day)) != 0) {
        result[0] = {window.start_minute, overnight ? minutes_per_day : window.end_minute};
    }
    if (overnight && (window.weekdays & (1U << yesterday)) != 0) {
        result[1] = {0, window.end_minute};
    }
    return result;
}

bool overlaps(TouWindow left, TouWindow right) noexcept {
    if (!left.enabled || !right.enabled) { return false; }
    for (unsigned day = 0; day < days_per_week; ++day) {
        const auto left_ranges = ranges_on(left, day);
        const auto right_ranges = ranges_on(right, day);
        for (const auto a : left_ranges) {
            for (const auto b : right_ranges) {
                if (std::max(a.start, b.start) < std::min(a.end, b.end)) { return true; }
            }
        }
    }
    return false;
}

}  // namespace

TouSchedule::TouSchedule(TouPolicy policy, std::span<const TouWindow> windows) noexcept
    : policy_(policy), count_(windows.size()) {
    std::ranges::copy(windows, windows_.begin());
}

TouScheduleBuild TouSchedule::build(TouPolicy policy, std::span<const TouWindow> windows) noexcept {
    if (policy.revision == 0 || policy.timezone_offset_minutes < -max_offset_minutes ||
        policy.timezone_offset_minutes > max_offset_minutes ||
        (policy.outside_mode != TouOutsideMode::follow_strategy && policy.outside_mode != TouOutsideMode::idle)) {
        return {{}, TouScheduleError::invalid_policy};
    }
    if (windows.size() > max_tou_windows) { return {{}, TouScheduleError::too_many_windows}; }
    for (std::size_t index = 0; index < windows.size(); ++index) {
        const auto current = windows[index];
        if (!valid(current)) { return {{}, TouScheduleError::invalid_window}; }
        for (const auto earlier : windows.first(index)) {
            if (earlier.id == current.id) { return {{}, TouScheduleError::duplicate_window_id}; }
            if (overlaps(earlier, current)) { return {{}, TouScheduleError::overlapping_windows}; }
        }
    }
    if (policy.enabled && std::ranges::none_of(windows, &TouWindow::enabled)) {
        return {{}, TouScheduleError::no_enabled_windows};
    }
    return {TouSchedule(policy, windows), {}};
}

TouMatch TouSchedule::evaluate(TouClock clock) const noexcept {
    TouMatch match{TouState::disabled, policy_.revision, clock.generation, {}, {}};
    if (!policy_.enabled) { return match; }
    if (!clock.trusted || clock.generation == 0 || clock.utc < first_trusted_day || clock.utc >= last_trusted_day) {
        match.state = TouState::clock_untrusted;
        return match;
    }

    const auto local = clock.utc + minutes(policy_.timezone_offset_minutes);
    const auto local_day = floor<days>(local);
    // ISO weekdays are 1 (Monday) through 7 (Sunday).
    const auto weekday_index = weekday(local_day).iso_encoding() - 1;
    const auto minute = duration_cast<minutes>(local - local_day).count();
    for (const auto& window : std::span(windows_).first(count_)) {
        for (const auto range : ranges_on(window, weekday_index)) {
            if (range.start <= minute && minute < range.end) {
                const bool charging = window.target_w < 0;
                return {TouState::in_window, policy_.revision, clock.generation, window.target_w, window.id,
                    charging ? window.priority : TouChargePriority::load_first, charging && window.grid_charge_allowed};
            }
        }
    }
    if (policy_.outside_mode == TouOutsideMode::idle) {
        match.state = TouState::idle;
        match.target_w = 0;
    } else {
        match.state = TouState::follow_strategy;
    }
    return match;
}

}  // namespace sbk::edge::control
