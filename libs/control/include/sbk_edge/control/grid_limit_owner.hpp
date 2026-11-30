#pragma once

#include <sbk_edge/control/command_arbitration.hpp>

namespace sbk::edge::control {

struct GridLimitState {
    std::uint64_t revision{};
    std::int32_t stored_import_w{};
    bool setpoint_enabled{};
    auto operator<=>(const GridLimitState&) const = default;

    [[nodiscard]] std::int32_t effective_import_w() const noexcept {
        return setpoint_enabled ? stored_import_w : 0;
    }
};

struct GridLimitChange {
    // Exactly one of target_import_w and enable must be set.
    std::optional<std::int32_t> target_import_w;
    std::optional<bool> enable;
    bool requires_enabled{};
    std::optional<std::uint64_t> percentage_basis_w;
    bool enable_on_target{};
};

struct GridLimitContext {
    bool control_ready{};
    std::optional<std::uint64_t> controllable_capacity_w;
    std::optional<PowerPermission> permission;
};

[[nodiscard]] std::optional<GridLimitState> propose_grid_limit(GridLimitState, GridLimitChange, GridLimitContext) noexcept;

struct GridLimitDispatch {
    PowerIntent intent;
    GridLimitState proposed;
    auto operator<=>(const GridLimitDispatch&) const = default;
};

// Owned and called sequentially by the Runtime control zone. Commit updates
// the volatile policy; downstream actuator dispatch/readback are separate.
class GridLimitOwner final {
public:
    using TimePoint = CommandArbiter::TimePoint;
    using Duration = CommandArbiter::Duration;

    GridLimitOwner(CommandTarget, Duration max_ttl, CommandPriorities, GridLimitState initial) noexcept;
    [[nodiscard]] bool activate(CommandLease) noexcept;
    [[nodiscard]] bool revoke(CommandLease) noexcept;
    [[nodiscard]] const GridLimitState& state() const noexcept { return state_; }
    [[nodiscard]] CommandAdmission submit(CommandLease, std::uint64_t id, GridLimitChange, TimePoint deadline,
        TimePoint now, GridLimitContext) noexcept;
    [[nodiscard]] std::optional<GridLimitDispatch> claim(TimePoint, GridLimitContext) noexcept;
    [[nodiscard]] DispatchCompletion commit(const GridLimitDispatch&, TimePoint, GridLimitContext) noexcept;

private:
    struct Staged {
        GridLimitChange change;
        GridLimitDispatch dispatch;
    };

    CommandArbiter arbiter_;
    GridLimitState state_;
    std::optional<Staged> waiting_, claimed_;
};

}  // namespace sbk::edge::control
