#include <sbk_edge/control/site_policy_owner.hpp>

#include <limits>
#include <utility>

namespace sbk::edge::control {
namespace {
using Mode = SitePolicyMode;
using Action = SitePolicyAction;

bool permits_pv(std::optional<std::uint32_t> watts, const SitePolicyContext& context) noexcept {
    return !watts || *watts <= context.controllable_pv_w.value_or(0);
}

bool permits_pcs(std::optional<std::int32_t> watts, const SitePolicyContext& context) noexcept {
    if (!watts) { return true; }
    if (!context.pcs_permission) { return *watts == 0; }
    return *watts >= context.pcs_permission->minimum_w && *watts <= context.pcs_permission->maximum_w;
}

bool permits_external(const ExternalSiteTarget& target, const SitePolicyContext& context) noexcept {
    return context.grid.control_ready && context.grid.permission && context.grid.permission->minimum_w <= 0 &&
        context.grid.permission->maximum_w >= 0 &&
        permits_pv(target.pv_ceiling_w, context) && permits_pcs(target.pcs_target_w, context);
}

bool external_action(Action action) noexcept {
    return action == Action::external_legacy_pv || action == Action::external_pair ||
        action == Action::external_pv || action == Action::external_pcs;
}

std::optional<ExternalSiteTarget> external_target(const SitePolicyChange& change, const SitePowerPolicy& state,
    CommandLease lease, CommandArbiter::TimePoint received_at, const SitePolicyContext& context) noexcept {
    using TimePoint = CommandArbiter::TimePoint;
    if (state.mode != Mode::external_slave ||
        received_at >= TimePoint::max() - external_site_target_ttl) { return std::nullopt; }
    const auto current = state.external && state.external->lease == lease ? state.external : std::nullopt;
    ExternalSiteTarget target{lease, received_at + external_site_target_ttl, {}, {}};
    switch (change.action) {
        case Action::external_legacy_pv:
            if (current && current->pcs_target_w) { return std::nullopt; }
            target.pv_ceiling_w = change.pv_w_or_percent_milli;
            break;
        case Action::external_pair:
            target.pv_ceiling_w = change.pv_w_or_percent_milli;
            target.pcs_target_w = change.pcs_w;
            break;
        case Action::external_pv:
            target.pv_ceiling_w = change.pv_w_or_percent_milli;
            target.pcs_target_w = current ? current->pcs_target_w.value_or(0) : 0;
            break;
        case Action::external_pcs:
            if (current) { target.pv_ceiling_w = current->pv_ceiling_w; }
            target.pcs_target_w = change.pcs_w;
            break;
        default: return std::nullopt;
    }
    return permits_external(target, context) ? std::optional(target) : std::nullopt;
}

bool live_proposal(const SitePolicyDispatch& dispatch, CommandArbiter::TimePoint now) noexcept {
    return now < dispatch.intent.deadline && (!dispatch.proposed.external || now < dispatch.proposed.external->deadline);
}
}  // namespace

SitePolicyOwner::SitePolicyOwner(CommandTarget target, Duration command_ttl, CommandPriorities priorities,
    GridLimitState initial) noexcept
    : arbiter_(target, command_ttl, priorities), priorities_(priorities),
      state_{initial, initial.setpoint_enabled ? Mode::evn_export_limit : Mode::no_limit, 0, 0, {}} {}

void SitePolicyOwner::clear_external() noexcept {
    if (!state_.external) { return; }
    state_.external.reset();
    if (state_.grid.revision != std::numeric_limits<std::uint64_t>::max()) { ++state_.grid.revision; }
}

bool SitePolicyOwner::activate(CommandLease lease) noexcept {
    if (!arbiter_.activate(lease)) { return false; }
    if (waiting_ && waiting_->dispatch.intent.lease.source == lease.source) { waiting_.reset(); }
    if (state_.external && state_.external->lease.source == lease.source) { clear_external(); }
    return true;
}

bool SitePolicyOwner::revoke(CommandLease lease) noexcept {
    if (!arbiter_.revoke(lease)) { return false; }
    if (waiting_ && waiting_->dispatch.intent.lease == lease) { waiting_.reset(); }
    if (state_.external && state_.external->lease == lease) { clear_external(); }
    return true;
}

bool SitePolicyOwner::replace_target(CommandTarget target) noexcept {
    if (!arbiter_.replace_target(target)) { return false; }
    waiting_.reset();
    clear_external();
    return true;
}

bool SitePolicyOwner::update_time(TimePoint now, SitePolicyContext context) noexcept {
    if (now < last_check_at_) { return false; }
    last_check_at_ = now;
    if (state_.external && (now >= state_.external->deadline || !permits_external(*state_.external, context))) {
        clear_external();
    }
    return true;
}

bool SitePolicyOwner::refresh(TimePoint now, SitePolicyContext context) noexcept {
    const bool had_external = state_.external.has_value();
    if (!update_time(now, context)) { return false; }
    if (waiting_ && (!live_proposal(waiting_->dispatch, now) ||
        propose(waiting_->change, waiting_->dispatch.intent.lease, waiting_->received_at, context) != waiting_->dispatch.proposed)) {
        arbiter_.refresh(now, std::nullopt);
        waiting_.reset();
    }
    return had_external && !state_.external;
}

std::optional<SitePowerPolicy> SitePolicyOwner::propose(const SiteChange& change, CommandLease lease,
    TimePoint received_at, SitePolicyContext context) const noexcept {
    auto next = state_;
    if (const auto* grid = std::get_if<GridLimitChange>(&change)) {
        const auto policy = propose_grid_limit(state_.grid, *grid, context.grid);
        if (!policy) { return std::nullopt; }
        next.grid = *policy;
        next.mode = next.grid.setpoint_enabled ? Mode::evn_export_limit : Mode::no_limit;
        next.external.reset();
        return next;
    }
    const auto& site = std::get<SitePolicyChange>(change);
    if (site.expected_revision != state_.grid.revision || !context.grid.control_ready || !context.grid.permission ||
        state_.grid.revision == 0 || state_.grid.revision == std::numeric_limits<std::uint64_t>::max()) { return std::nullopt; }
    ++next.grid.revision;
    if (external_action(site.action)) {
        next.external = external_target(site, state_, lease, received_at, context);
        return next.external ? std::optional(next) : std::nullopt;
    }

    next.grid.setpoint_enabled = false;
    next.external.reset();
    const auto value = site.pv_w_or_percent_milli;
    switch (site.action) {
        case Action::no_limit: next.mode = Mode::no_limit; break;
        case Action::fixed_watts:
            if (!permits_pv(value, context)) { return std::nullopt; }
            next.mode = Mode::fixed_watts;
            next.fixed_pv_w = value;
            break;
        case Action::percent:
            if (value > 100'000U || (value != 0 && context.controllable_pv_w.value_or(0) == 0)) { return std::nullopt; }
            next.mode = Mode::percent;
            next.pv_percent_milli = value;
            break;
        case Action::export_limit:
            if (value > static_cast<std::uint32_t>(INT32_MAX)) { return std::nullopt; }
            next.mode = Mode::export_limit;
            next.grid.stored_import_w = -static_cast<std::int32_t>(value);
            next.grid.setpoint_enabled = true;
            break;
        case Action::external_slave: next.mode = Mode::external_slave; break;
        default: return std::nullopt;
    }
    return next;
}

CommandAdmission SitePolicyOwner::submit(CommandLease lease, std::uint64_t id, SiteChange change, TimePoint deadline,
    TimePoint now, SitePolicyContext context) noexcept {
    if (!update_time(now, context)) { return CommandAdmission::invalid; }
    const auto source = static_cast<std::size_t>(lease.source);
    if (source >= priorities_.size()) { return CommandAdmission::invalid; }
    if (state_.external && state_.external->lease != lease &&
        priorities_[source] <= priorities_[static_cast<std::size_t>(state_.external->lease.source)]) {
        return CommandAdmission::priority_conflict;
    }
    const auto next = propose(change, lease, now, context);
    if (!next) { return CommandAdmission::protection_denied; }
    const PowerIntent intent{lease, id, next->grid.effective_import_w(), deadline};
    const auto outcome = arbiter_.submit(intent, now, context.grid.permission);
    if (outcome == CommandAdmission::accepted) { waiting_ = Staged{std::move(change), {intent, *next}, now}; }
    return outcome;
}

std::optional<SitePolicyDispatch> SitePolicyOwner::claim(TimePoint now, SitePolicyContext context) noexcept {
    (void)refresh(now, context);
    if (!waiting_ || now < last_check_at_ || !arbiter_.claim(now, context.grid.permission)) { return std::nullopt; }
    claimed_ = std::exchange(waiting_, std::nullopt);
    return claimed_->dispatch;
}

DispatchCompletion SitePolicyOwner::commit(const SitePolicyDispatch& dispatch, TimePoint now, SitePolicyContext context) noexcept {
    if (!claimed_ || claimed_->dispatch != dispatch) { return DispatchCompletion::unknown; }
    const bool revalidated = update_time(now, context) && live_proposal(dispatch, now) &&
        propose(claimed_->change, dispatch.intent.lease, claimed_->received_at, context) == dispatch.proposed;
    const auto outcome = arbiter_.complete(dispatch.intent, now, revalidated ? context.grid.permission : std::nullopt);
    if (outcome == DispatchCompletion::current) { state_ = dispatch.proposed; }
    claimed_.reset();
    return outcome;
}

}  // namespace sbk::edge::control
