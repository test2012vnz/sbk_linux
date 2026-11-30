#pragma once

#include <sbk_edge/control/command_arbitration.hpp>
#include <sbk_edge/control/site_power.hpp>
#include <sbk_edge/control/tou_schedule.hpp>
#include <sbk_edge/domain/storage_command_trace.hpp>

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sbk::edge::control {

struct BessPowerPolicy {
    std::uint32_t charge_limit_w{};
    std::uint32_t discharge_limit_w{};
    std::uint32_t power_step_w{};
    double minimum_soc_percent{};
    double maximum_soc_percent{};
    bool require_confirmed_zero{};
};

struct BessDevice {
    domain::DeviceSnapshotBinding binding;
    BessPowerPolicy policy;
    const domain::DeviceSnapshot* snapshot{};  // Borrowed for the evaluation only.
    bool owner_available{};
};

struct BessRequest {
    std::int32_t target_w{};
    TouChargePriority charge_priority{};
    bool grid_charge_allowed{};
};

// Trusted composition supplies budgets only while site inputs are coherent.
struct BessSiteBudget {
    std::uint32_t charge_limit_w{};
    std::uint32_t pv_charge_limit_w{};
    std::uint32_t strategy_charge_limit_w{};
    std::uint32_t pcc_discharge_limit_w{};
};

enum class BessDeviceState { available, owner_unavailable, unavailable, faulted, inactive, soc_limited, bms_limited };
enum class BessPlanState { planned, invalid_input, no_site_budget };

struct BessSetpoint {
    std::uint32_t device_id{};
    BessDeviceState state{BessDeviceState::unavailable};
    std::optional<std::int32_t> target_w;
};

struct BessPlan {
    BessPlanState state{BessPlanState::invalid_input};
    std::array<BessSetpoint, max_site_power_sources> setpoints;
    std::size_t count{};
    std::int32_t total_w{};
    std::int32_t unallocated_w{};

    [[nodiscard]] std::span<const BessSetpoint> devices() const noexcept {
        return std::span(setpoints).first(count);
    }
};

[[nodiscard]] std::optional<BessRequest> current_tou_request(const TouMatch&, std::uint64_t current_policy_revision,
    std::uint64_t current_clock_generation) noexcept;
[[nodiscard]] BessPlan allocate_bess_power(std::span<const BessDevice>, BessRequest, std::optional<BessSiteBudget>,
    domain::DeviceSnapshot::TimePoint now, domain::DeviceSnapshot::Duration max_age) noexcept;

struct BessDirectionScope {
    CommandLease lease;
    std::uint64_t policy_revision{};
    std::uint64_t clock_generation{};
    auto operator<=>(const BessDirectionScope&) const = default;
};

enum class BessDirectionState { unavailable, repeated_sample, setpoint, zero_required, waiting_for_zero };

struct BessDirectionDecision {
    BessDirectionState state{BessDirectionState::unavailable};
    std::optional<std::int32_t> target_w;
};

// One sequential guard per physical PCS. Keep it across scope changes to retain
// the direction history. The arbiter owns adapter dispatch and quiescence.
class BessDirectionGuard final {
public:
    using TimePoint = domain::DeviceSnapshot::TimePoint;
    using Duration = domain::DeviceSnapshot::Duration;

    BessDirectionGuard() = default;
    BessDirectionGuard(const BessDirectionGuard&) = delete;
    BessDirectionGuard& operator=(const BessDirectionGuard&) = delete;

    [[nodiscard]] BessDirectionDecision evaluate(BessDirectionScope, const BessDevice&,
        std::optional<std::int32_t> requested_w, TimePoint, Duration max_age) noexcept;
    [[nodiscard]] bool track_zero_claim(BessDirectionScope, const PowerIntent&, const domain::StorageCommandTrace&,
        CommandArbiter&, TimePoint, std::optional<PowerPermission>) noexcept;
    [[nodiscard]] bool confirm_zero(BessDirectionScope, const domain::StorageCommandTrace&, CommandArbiter&,
        TimePoint, Duration max_age, std::optional<PowerPermission>) noexcept;

private:
    BessDirectionScope scope_;
    TimePoint last_at_{};
    std::optional<TimePoint> require_sample_after_;
    std::uint64_t seen_sequence_{};
    std::optional<std::uint64_t> offered_zero_sequence_;
    std::optional<PowerIntent> pending_zero_;
    domain::StorageDirection last_nonzero_direction_{domain::StorageDirection::idle};
};

}  // namespace sbk::edge::control
