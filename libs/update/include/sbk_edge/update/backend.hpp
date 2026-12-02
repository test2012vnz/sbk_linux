#pragma once
#include <sbk_edge/update/trial_health.hpp>
#include <optional>
#include <stop_token>

namespace sbk::edge::update {
class UpdateClock {
public:
    virtual ~UpdateClock() = default;
    [[nodiscard]] virtual std::optional<ClockPair> now() const noexcept = 0;
};
struct UpdateWindow {
    const UpdateClock& clock;
    ClockPair issued;
    std::int64_t deadline_ms{}, suspend_ms{5};
    std::stop_token stop;
    [[nodiscard]] bool contains(ClockPair) const noexcept;
    [[nodiscard]] std::optional<ClockPair> sample() const noexcept;
    [[nodiscard]] bool live() const noexcept;
};
enum class BackendPhase { unavailable, trial, confirm_pending, confirmed, rollback_pending, rolled_back, not_applied };
struct BackendObservation {
    TrialBinding binding; // Original admitted trial; receipt preserves this after reboot.
    TrialPolicy policy;
    ClockPair begin;
    Identity current_boot{}, operation{};
    std::int64_t sampled_ms{};
    std::uint32_t max_attempts{};
    BackendPhase phase{BackendPhase::unavailable};
    bool admitted{}, rollback_permitted{};
};
enum class BackendAction { indeterminate, accepted, rejected };
// Trusted platform boundary. No adapter may report admitted/receipt from caller
// JSON alone. Inspect must prove actual image/data/profile and sample in-window.
class UpdateBackend {
public:
    virtual ~UpdateBackend() = default;
    [[nodiscard]] virtual BackendObservation inspect(const UpdateWindow&) = 0;
    // Recheck exact context and window immediately before effect. Idempotence is
    // keyed by full binding + operation; ACK alone never proves a boot receipt.
    [[nodiscard]] virtual BackendAction confirm(const TrialBinding&, const Identity&, const UpdateWindow&) = 0;
    [[nodiscard]] virtual BackendAction request_rollback(const TrialBinding&, const Identity&, const UpdateWindow&) = 0;
};
class UpdateOperationIds {
public:
    virtual ~UpdateOperationIds() = default;
    [[nodiscard]] virtual std::optional<Identity> next(const UpdateWindow&) = 0;
};
}
