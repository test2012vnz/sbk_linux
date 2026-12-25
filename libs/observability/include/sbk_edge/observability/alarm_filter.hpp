#pragma once

#include <sbk_edge/observability/event_journal.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace sbk::edge::observability {

enum class ConditionObservation : std::uint8_t { clear, active, unavailable };

struct AlarmObservation {
    EventSource source{};
    AlarmCondition condition{};
    ConditionObservation state{ConditionObservation::unavailable};
    std::int64_t observed_mono_ms{};
    std::optional<std::int64_t> observed_utc_ms;
    std::optional<std::uint64_t> revision;
    std::optional<std::uint64_t> generation;
};

struct AlarmTransition {
    EventSource source{};
    AlarmCondition condition{};
    bool active{};
    std::int64_t confirmed_mono_ms{};
    std::optional<std::int64_t> observed_utc_ms;
    std::optional<std::uint64_t> revision;
    std::optional<std::uint64_t> generation;
    bool operator==(const AlarmTransition&) const = default;
};

struct AlarmPolicy {
    std::int64_t debounce_ms{250};
    std::int64_t publish_interval_ms{100};
};

enum class AlarmError { none, invalid_policy, invalid_observation, clock_regressed };

// The caller supplies monotonic timestamps from one clock and serializes calls.
// At most one stable state is pending per source/condition pair.
class AlarmFilter final {
public:
    explicit AlarmFilter(AlarmPolicy = {}) noexcept;
    [[nodiscard]] AlarmError observe(const AlarmObservation&) noexcept;
    [[nodiscard]] AlarmError drain(std::int64_t now_mono_ms, std::optional<AlarmTransition>&) noexcept;
    [[nodiscard]] std::uint64_t coalesced_transitions() const noexcept { return coalesced_; }
    [[nodiscard]] bool has_pending() const noexcept;

private:
    static constexpr auto source_count = static_cast<std::size_t>(EventSource::updater);
    static constexpr auto condition_count = static_cast<std::size_t>(AlarmCondition::config_apply);
    static constexpr auto key_count = source_count * condition_count;

    struct State {
        std::optional<bool> candidate;
        std::int64_t candidate_since_ms{};
        bool stable{};
        bool published{};
        std::int64_t confirmed_ms{};
        std::optional<std::int64_t> observed_utc_ms;
        std::optional<std::uint64_t> revision;
        std::optional<std::uint64_t> generation;
    };

    [[nodiscard]] AlarmError advance_clock(std::int64_t) noexcept;

    AlarmPolicy policy_;
    bool policy_valid_{};
    std::array<State, key_count> states_{};
    std::optional<std::int64_t> last_mono_ms_;
    std::optional<std::int64_t> last_published_ms_;
    std::size_t next_key_{};
    std::uint64_t coalesced_{};
};

}  // namespace sbk::edge::observability
