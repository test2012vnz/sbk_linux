#include <sbk_edge/control/command_arbitration.hpp>

namespace sbk::edge::control {
namespace {

bool valid(const CommandTarget& target) noexcept {
    return target.binding.valid() && target.authority_generation != 0;
}

std::size_t index_of(CommandSource source) noexcept { return static_cast<std::size_t>(source); }

bool permits(std::optional<PowerPermission> permission, std::int32_t target_w) noexcept {
    return permission && target_w >= permission->minimum_w && target_w <= permission->maximum_w;
}

}  // namespace

CommandArbiter::CommandArbiter(CommandTarget target, Duration max_ttl, CommandPriorities priorities) noexcept
    : target_(target), max_ttl_(max_ttl), priorities_(priorities) {}

bool CommandArbiter::replace_target(CommandTarget next) noexcept {
    if (!valid(next) || next.binding.device_id != target_.binding.device_id ||
        next.authority_generation <= target_.authority_generation) {
        return false;
    }
    target_ = next;
    sources_ = {};
    active_.reset();
    return true;
}

bool CommandArbiter::activate(CommandLease lease) noexcept {
    const auto i = index_of(lease.source);
    if (!valid(target_) || lease.target != target_ || i >= sources_.size() || priorities_[i] == 0 ||
        lease.generation <= sources_[i].lease_generation) {
        return false;
    }
    if (active_ && active_->intent.lease.source == lease.source) { active_.reset(); }
    sources_[i] = {.lease_generation = lease.generation, .enabled = true};
    return true;
}

CommandArbiter::SourceState* CommandArbiter::current_source(CommandLease lease) noexcept {
    const auto i = index_of(lease.source);
    if (lease.target != target_ || i >= sources_.size() || !sources_[i].enabled ||
        lease.generation != sources_[i].lease_generation) {
        return nullptr;
    }
    return &sources_[i];
}

bool CommandArbiter::revoke(CommandLease lease) noexcept {
    auto* source = current_source(lease);
    if (!source) { return false; }
    source->enabled = false;
    if (active_ && active_->intent.lease == lease) { active_.reset(); }
    return true;
}

bool CommandArbiter::refresh_at(TimePoint now, std::optional<PowerPermission> permission) noexcept {
    if (now < last_check_at_) { return false; }
    last_check_at_ = now;
    if (active_ && (now >= active_->intent.deadline || !permits(permission, active_->intent.target_w))) {
        active_.reset();
    }
    return true;
}

void CommandArbiter::refresh(TimePoint now, std::optional<PowerPermission> permission) noexcept {
    (void)refresh_at(now, permission);
}

CommandAdmission CommandArbiter::submit(PowerIntent intent, TimePoint now,
    std::optional<PowerPermission> permission) noexcept {
    if (!refresh_at(now, permission) || intent.command_id == 0 || max_ttl_ <= Duration::zero()) {
        return CommandAdmission::invalid;
    }
    auto* source = current_source(intent.lease);
    if (!source) { return CommandAdmission::lease_inactive; }
    if (intent.command_id <= source->last_command_id) {
        return intent.command_id == source->last_command_id ? CommandAdmission::duplicate : CommandAdmission::stale;
    }
    source->last_command_id = intent.command_id;
    if (intent.deadline <= now) { return CommandAdmission::expired; }
    if (intent.deadline == TimePoint::max() || intent.deadline - now > max_ttl_) { return CommandAdmission::invalid; }
    if (!permits(permission, intent.target_w)) { return CommandAdmission::protection_denied; }
    if (in_flight_) { return CommandAdmission::dispatch_busy; }
    if (active_ && active_->intent.lease != intent.lease &&
        priorities_[index_of(intent.lease.source)] <= priorities_[index_of(active_->intent.lease.source)]) {
        return CommandAdmission::priority_conflict;
    }
    active_ = ActiveIntent{intent};
    return CommandAdmission::accepted;
}

std::optional<PowerIntent> CommandArbiter::claim(TimePoint now, std::optional<PowerPermission> permission) noexcept {
    if (!refresh_at(now, permission) || !active_ || active_->claimed || in_flight_) { return std::nullopt; }
    active_->claimed = true;
    in_flight_ = active_->intent;
    return in_flight_;
}

bool CommandArbiter::is_current(const PowerIntent& dispatch, TimePoint now,
    std::optional<PowerPermission> permission) noexcept {
    return refresh_at(now, permission) && active_ && active_->claimed && active_->intent == dispatch;
}

DispatchCompletion CommandArbiter::complete(const PowerIntent& dispatch, TimePoint now,
    std::optional<PowerPermission> permission) noexcept {
    if (!in_flight_ || *in_flight_ != dispatch) { return DispatchCompletion::unknown; }
    in_flight_.reset();
    if (is_current(dispatch, now, permission)) { return DispatchCompletion::current; }
    if (active_ && active_->intent == dispatch) { active_.reset(); }
    return DispatchCompletion::retired;
}

}  // namespace sbk::edge::control
