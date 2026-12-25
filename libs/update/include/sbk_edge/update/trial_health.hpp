#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace sbk::edge::update {
using Identity = std::array<std::uint8_t, 16>;
using Digest = std::array<std::uint8_t, 32>;
struct TrialBinding {
    Identity job{}, boot{};
    Digest release{}, hardware{}, config{}, data{};
    std::uint32_t attempt{};
    std::string slot;
    bool operator==(const TrialBinding&) const = default;
};
struct TrialPolicy {
    std::int64_t probation_ms{5000}, deadline_ms{120000}, max_age_ms{2000}, max_gap_ms{1500}, suspend_ms{5};
    bool require_time{true};
    bool operator==(const TrialPolicy&) const = default;
};
struct ClockPair { std::int64_t monotonic_ms{}, boottime_ms{}; bool operator==(const ClockPair&) const = default; };
struct TrialHealthProof {
    TrialBinding binding;
    Identity reporter{};
    Digest graph{}; // Includes service instances and their admitted config/time generations.
    std::uint64_t sequence{};
    std::int64_t sampled_ms{}; // Original monotonic sample; never the receive timestamp.
    bool services_healthy{}, config_current{}, io_progress{}, storage_healthy{}, time_valid{};
};
enum class TrialDecision { waiting, eligible, rejected };
enum class TrialReason { no_proof, probation, healthy, invalid_proof, binding_mismatch, report_expired,
    nonmonotonic_proof, health_failed, deadline, clock_discontinuity };
struct TrialAssessment {
    TrialDecision decision{};
    TrialReason reason{};
    std::int64_t stable_ms{};
    std::uint64_t sequence{};
    std::int64_t valid_until_ms{}; // Exclusive; zero unless currently eligible.
};
// Single updater owner, no I/O/threads/slot side effects. Eligibility is transient;
// the backend must recheck current binding/boot state immediately before confirm.
class TrialHealthGate final {
public:
    TrialHealthGate(TrialBinding, TrialPolicy, ClockPair begin);
    TrialHealthGate(const TrialHealthGate&) = delete;
    TrialHealthGate& operator=(const TrialHealthGate&) = delete;
    [[nodiscard]] TrialAssessment observe(const TrialHealthProof&, ClockPair now) noexcept;
    [[nodiscard]] TrialAssessment evaluate(ClockPair now) noexcept;
    [[nodiscard]] const TrialBinding& binding() const noexcept { return binding_; }
private:
    bool advance(ClockPair) noexcept;
    void clear(TrialReason) noexcept;
    TrialAssessment assessment(std::int64_t now) const noexcept;
    TrialBinding binding_;
    TrialPolicy policy_;
    ClockPair begin_, previous_;
    Identity reporter_{};
    Digest graph_{};
    std::uint64_t sequence_{};
    std::int64_t sampled_{}, received_{};
    std::optional<std::int64_t> stable_;
    TrialReason reason_{TrialReason::no_proof};
    bool healthy_{}, rejected_{};
};
}
