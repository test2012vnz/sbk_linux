#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sbk::edge::control {

inline constexpr std::size_t max_tou_windows = 16;

enum class TouOutsideMode { follow_strategy, idle };
enum class TouChargePriority { load_first, charge_first };

struct TouPolicy {
    std::uint64_t revision{};
    std::int16_t timezone_offset_minutes{};
    TouOutsideMode outside_mode{};
    bool enabled{};
};

struct TouWindow {
    std::uint32_t id{};
    std::uint8_t weekdays{};  // Bit 0 is Monday, bit 6 is Sunday.
    std::uint16_t start_minute{};
    std::uint16_t end_minute{};  // Exclusive. An earlier end is on the next day.
    std::int32_t target_w{};  // Positive discharges, negative charges.
    TouChargePriority priority{};
    bool enabled{};
    bool grid_charge_allowed{};
};

struct TouClock {
    std::chrono::sys_seconds utc;
    std::uint64_t generation{};
    bool trusted{};
};

enum class TouState { disabled, clock_untrusted, follow_strategy, idle, in_window };

struct TouMatch {
    TouState state;
    std::uint64_t policy_revision;
    std::uint64_t clock_generation;
    std::optional<std::int32_t> target_w;
    std::optional<std::uint32_t> window_id;
    TouChargePriority priority{};
    bool grid_charge_allowed{};
};

enum class TouScheduleError {
    invalid_policy, too_many_windows, invalid_window, duplicate_window_id, overlapping_windows, no_enabled_windows
};
struct TouScheduleBuild;

class TouSchedule final {
public:
    [[nodiscard]] static TouScheduleBuild build(TouPolicy, std::span<const TouWindow>) noexcept;
    [[nodiscard]] TouMatch evaluate(TouClock) const noexcept;

private:
    TouSchedule(TouPolicy, std::span<const TouWindow>) noexcept;

    TouPolicy policy_;
    std::array<TouWindow, max_tou_windows> windows_{};
    std::size_t count_{};
};

struct TouScheduleBuild {
    std::optional<TouSchedule> schedule;
    std::optional<TouScheduleError> error;
};

}  // namespace sbk::edge::control
