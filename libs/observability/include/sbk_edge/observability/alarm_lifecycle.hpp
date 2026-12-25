#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace sbk::edge::observability {

using AlarmRuleId = std::uint32_t;
using AlarmSourceId = std::uint32_t;
using AlarmActorId = std::uint32_t;
using AlarmOccurrenceId = std::uint64_t;
inline constexpr std::size_t max_alarm_rules = 16;

struct AlarmRule {
    AlarmRuleId id{};
    std::uint64_t revision{};
    AlarmSourceId source{};
    double high{}, low{};
    std::int64_t raise_delay_ms{}, clear_delay_ms{}, max_gap_ms{}, max_sample_age_ms{};
    bool operator==(const AlarmRule&) const = default;
};

enum class AlarmSampleQuality { good, stale, unavailable, invalid };

struct AlarmSample {
    AlarmSourceId source{};
    std::array<std::uint8_t, 16> epoch{};
    std::uint64_t source_revision{}, sequence{};
    std::int64_t sampled_mono_ms{};
    AlarmSampleQuality quality{AlarmSampleQuality::unavailable};
    std::optional<double> value;
};

struct AlarmAcknowledgment {
    AlarmActorId actor{};
    std::int64_t acknowledged_mono_ms{};
    bool operator==(const AlarmAcknowledgment&) const = default;
};

struct AlarmOccurrence {
    AlarmOccurrenceId id{};
    AlarmRuleId rule{};
    std::uint64_t rule_revision{};
    std::int64_t raised_mono_ms{};
    std::optional<AlarmAcknowledgment> acknowledgment;
    bool operator==(const AlarmOccurrence&) const = default;
};

struct AlarmCheckpoint {
    AlarmOccurrenceId last_occurrence{};
    std::optional<AlarmOccurrence> active;
};

enum class AlarmChange { raised, acknowledged, cleared, rule_replaced, rule_removed };

struct AlarmLifecycleEvent {
    AlarmChange change{};
    AlarmOccurrence occurrence;
    std::int64_t confirmed_mono_ms{};
};

enum class AlarmLifecycleOutcome {
    accepted, ignored, invalid_rule, unknown_rule, obsolete_rule, invalid_sample, clock_regressed,
    capacity, forbidden, occurrence_not_active, already_acknowledged
};

struct AlarmLifecycleResult {
    AlarmLifecycleOutcome outcome{AlarmLifecycleOutcome::accepted};
    std::optional<AlarmLifecycleEvent> event{};
};

// One serial caller supplies all events in the same monotonic clock domain.
// Occurrence IDs are unique within this instance. History is returned to the
// caller as events. The evaluator holds only rule and current occurrence state.
class AlarmLifecycle final {
public:
    AlarmLifecycle() = default;
    AlarmLifecycle(const AlarmLifecycle&) = delete;
    AlarmLifecycle& operator=(const AlarmLifecycle&) = delete;

    [[nodiscard]] AlarmLifecycleResult set_rule(const AlarmRule&, std::int64_t now_mono_ms) noexcept;
    [[nodiscard]] AlarmLifecycleResult remove_rule(AlarmRuleId, std::uint64_t revision, std::int64_t now_mono_ms) noexcept;
    [[nodiscard]] AlarmLifecycleResult observe(AlarmRuleId, const AlarmSample&, std::int64_t now_mono_ms) noexcept;
    [[nodiscard]] AlarmLifecycleResult set_maintenance(bool enabled, std::int64_t now_mono_ms) noexcept;
    // The caller derives the actor from an authorized context. Empty represents
    // denied admission. Repeated ACK returns already_acknowledged and no event.
    [[nodiscard]] AlarmLifecycleResult acknowledge(AlarmRuleId, AlarmOccurrenceId,
        std::optional<AlarmActorId> authorized_actor, std::int64_t now_mono_ms) noexcept;
    [[nodiscard]] std::optional<AlarmOccurrence> active(AlarmRuleId) const noexcept;
    // For a single-rule owner. Sample cursors and transition delays stay transient.
    [[nodiscard]] AlarmCheckpoint checkpoint(AlarmRuleId) const noexcept;
    [[nodiscard]] bool restore(AlarmRuleId, const AlarmCheckpoint&) noexcept;

private:
    struct Cursor {
        std::array<std::uint8_t, 16> epoch;
        std::uint64_t revision, sequence;
        std::int64_t sampled_ms;
    };
    struct Slot {
        AlarmRule rule{};
        std::int64_t sample_floor_ms{};
        std::optional<Cursor> cursor;
        std::optional<std::int64_t> candidate_since_ms;
        std::optional<AlarmOccurrence> occurrence;
    };

    [[nodiscard]] std::optional<std::size_t> find(AlarmRuleId) const noexcept;
    [[nodiscard]] bool advance_clock(std::int64_t now) noexcept;

    std::array<Slot, max_alarm_rules> rules_{};
    std::optional<std::int64_t> last_mono_ms_;
    AlarmOccurrenceId last_occurrence_{};
    bool maintenance_{};
};

}  // namespace sbk::edge::observability
