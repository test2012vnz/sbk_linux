#pragma once
#include <sbk_edge/ipc/types.hpp>

namespace sbk::edge::ipc {
// Local diagnostics only; does not change wire errors or clock admission.
enum class ClockFailure { none, sample_unavailable, bracket_too_wide, invalid_sample, discontinuity, identity };
[[nodiscard]] constexpr const char* clock_failure_name(ClockFailure value) noexcept {
    switch (value) {
    case ClockFailure::none: return "none";
    case ClockFailure::sample_unavailable: return "sample_unavailable";
    case ClockFailure::bracket_too_wide: return "bracket_too_wide";
    case ClockFailure::invalid_sample: return "invalid_sample";
    case ClockFailure::discontinuity: return "discontinuity";
    case ClockFailure::identity: return "identity";
    }
    return "unknown";
}
[[nodiscard]] Result<std::int64_t> seal_age(std::int64_t now_ns, std::int64_t observed_ns) noexcept;
[[nodiscard]] Result<std::int64_t> effective_age(std::int64_t sealed_age_ns,
    std::int64_t sampled_ns, std::int64_t now_ns) noexcept;
[[nodiscard]] std::optional<CodecError> check_deadline(std::int64_t sampled_ns,
    std::int64_t deadline_ns, std::int64_t now_ns) noexcept;
struct ClockSample { std::int64_t monotonic_before_ns{}, boottime_ns{}, monotonic_after_ns{}; };
class ClockGuard final {
public:
    [[nodiscard]] std::optional<CodecError> observe(ClockSample sample) noexcept;
    [[nodiscard]] bool discontinuity_latched() const noexcept { return discontinuity_; }
private:
    struct Interval { std::int64_t lower, upper; };
    std::optional<Interval> baseline_;
    bool discontinuity_{false};
};
// Requires a validated DTO and Synced/clock/session admission by the caller;
// this additionally checks membership and age, never grants control readiness.
[[nodiscard]] bool resource_usable(const Snapshot& snapshot, const ResourceRecord& resource,
    std::int64_t sampled_ns, std::int64_t now_ns) noexcept;
}  // namespace sbk::edge::ipc
