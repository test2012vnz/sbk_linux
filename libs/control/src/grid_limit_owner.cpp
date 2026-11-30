#include <sbk_edge/control/grid_limit_owner.hpp>

#include <limits>

namespace sbk::edge::control {
namespace {

bool valid(GridLimitChange change) noexcept {
    if (change.target_import_w.has_value() == change.enable.has_value()) { return false; }
    if (change.enable) { return !change.requires_enabled && !change.percentage_basis_w && !change.enable_on_target; }
    return !(change.requires_enabled && change.enable_on_target);
}

bool permits(std::int32_t watts, PowerPermission permission) noexcept {
    return watts >= permission.minimum_w && watts <= permission.maximum_w;
}
}  // namespace

GridLimitOwner::GridLimitOwner(CommandTarget target, Duration max_ttl, CommandPriorities priorities,
    GridLimitState initial) noexcept
    : arbiter_(target, max_ttl, priorities), state_(initial) {}

bool GridLimitOwner::activate(CommandLease lease) noexcept {
    if (!arbiter_.activate(lease)) { return false; }
    if (waiting_ && waiting_->dispatch.intent.lease.source == lease.source) { waiting_.reset(); }
    return true;
}

bool GridLimitOwner::revoke(CommandLease lease) noexcept {
    if (!arbiter_.revoke(lease)) { return false; }
    if (waiting_ && waiting_->dispatch.intent.lease == lease) { waiting_.reset(); }
    return true;
}

std::optional<GridLimitState> propose_grid_limit(GridLimitState state, GridLimitChange change, GridLimitContext context) noexcept {
    if (!valid(change) || !context.control_ready || !context.permission || state.revision == 0 ||
        state.revision == std::numeric_limits<std::uint64_t>::max()) { return std::nullopt; }
    auto next = state;
    if (change.target_import_w) {
        if ((change.requires_enabled && !state.setpoint_enabled) ||
            (change.percentage_basis_w && (*change.percentage_basis_w == 0 ||
                change.percentage_basis_w != context.controllable_capacity_w)) ||
            !permits(*change.target_import_w, *context.permission)) { return std::nullopt; }
        next.stored_import_w = *change.target_import_w;
        if (change.enable_on_target) { next.setpoint_enabled = true; }
    } else {
        next.setpoint_enabled = *change.enable;
    }
    if (!permits(next.effective_import_w(), *context.permission)) { return std::nullopt; }
    ++next.revision;
    return next;
}

CommandAdmission GridLimitOwner::submit(CommandLease lease, std::uint64_t id, GridLimitChange change, TimePoint deadline,
    TimePoint now, GridLimitContext context) noexcept {
    if (!valid(change)) { return CommandAdmission::invalid; }
    const auto next = propose_grid_limit(state_, change, context);
    if (!next) { return CommandAdmission::protection_denied; }
    const PowerIntent intent{lease, id, next->effective_import_w(), deadline};
    const auto outcome = arbiter_.submit(intent, now, context.permission);
    if (outcome == CommandAdmission::accepted) { waiting_ = Staged{change, {intent, *next}}; }
    return outcome;
}

std::optional<GridLimitDispatch> GridLimitOwner::claim(TimePoint now, GridLimitContext context) noexcept {
    if (!waiting_) { return std::nullopt; }
    const auto updated = propose_grid_limit(state_, waiting_->change, context);
    if (updated != waiting_->dispatch.proposed || now >= waiting_->dispatch.intent.deadline) {
        arbiter_.refresh(now, std::nullopt);
        waiting_.reset();
        return std::nullopt;
    }
    const auto item = arbiter_.claim(now, context.permission);
    if (!item) { return std::nullopt; }
    claimed_ = waiting_;
    waiting_.reset();
    return claimed_->dispatch;
}

DispatchCompletion GridLimitOwner::commit(const GridLimitDispatch& dispatch, TimePoint now, GridLimitContext context) noexcept {
    if (!claimed_ || dispatch != claimed_->dispatch) { return DispatchCompletion::unknown; }
    const auto current = propose_grid_limit(state_, claimed_->change, context);
    const auto outcome = arbiter_.complete(dispatch.intent, now,
        current == dispatch.proposed ? context.permission : std::nullopt);
    if (outcome == DispatchCompletion::current) { state_ = dispatch.proposed; }
    claimed_.reset();
    return outcome;
}

}  // namespace sbk::edge::control
