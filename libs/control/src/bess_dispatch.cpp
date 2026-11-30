#include <sbk_edge/control/bess_dispatch.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace sbk::edge::control {
namespace {
using domain::DeviceSnapshot;
using domain::StorageCommandOwner;
using domain::StorageCommandProgress;
using domain::StorageDirection;
using domain::StorageMeasurement;
using domain::StorageReadiness;

constexpr auto max_command_w = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());

bool valid(BessPowerPolicy policy) noexcept {
    return policy.charge_limit_w <= max_command_w && policy.discharge_limit_w <= max_command_w &&
        policy.power_step_w != 0 && policy.power_step_w <= max_command_w &&
        std::isfinite(policy.minimum_soc_percent) && std::isfinite(policy.maximum_soc_percent) &&
        policy.minimum_soc_percent >= 0 && policy.minimum_soc_percent < policy.maximum_soc_percent &&
        policy.maximum_soc_percent <= 100;
}

domain::StoragePowerLimits configured_limits(const BessDevice& device) noexcept {
    return {static_cast<double>(device.policy.charge_limit_w), static_cast<double>(device.policy.discharge_limit_w)};
}

StorageDirection direction(std::int32_t watts) noexcept {
    if (watts < 0) { return StorageDirection::charging; }
    if (watts > 0) { return StorageDirection::discharging; }
    return StorageDirection::idle;
}

struct EligibleStorage {
    BessDeviceState state;
    std::optional<StorageMeasurement> measurement;
};

EligibleStorage assess(const BessDevice& device, DeviceSnapshot::TimePoint now, DeviceSnapshot::Duration max_age) noexcept {
    if (!device.owner_available) { return {BessDeviceState::owner_unavailable, {}}; }
    if (!device.snapshot) { return {BessDeviceState::unavailable, {}}; }
    const auto observation = domain::assess_eh12_storage_feedback(*device.snapshot, device.binding,
        configured_limits(device), now, max_age);
    switch (observation.readiness) {
        case StorageReadiness::ready: return {BessDeviceState::available, observation.measurement};
        case StorageReadiness::faulted: return {BessDeviceState::faulted, {}};
        case StorageReadiness::inactive: return {BessDeviceState::inactive, {}};
        case StorageReadiness::unavailable: return {BessDeviceState::unavailable, {}};
    }
    return {BessDeviceState::unavailable, {}};
}

struct Capacity {
    BessDeviceState state{BessDeviceState::available};
    std::uint32_t watts{};
};

Capacity capacity(const BessDevice& device, const StorageMeasurement& measurement, StorageDirection requested) noexcept {
    if (requested == StorageDirection::idle) { return {}; }
    const bool charge = requested == StorageDirection::charging;
    if ((charge && measurement.state_of_charge_percent >= device.policy.maximum_soc_percent) ||
        (!charge && measurement.state_of_charge_percent <= device.policy.minimum_soc_percent)) {
        return {BessDeviceState::soc_limited, 0};
    }
    // assess_eh12_storage_feedback has already bounded the BMS values by the
    // validated uint32 configuration. Round down to a full device step.
    const auto limit_w = static_cast<std::uint32_t>(
        charge ? measurement.effective_limits.charge_w : measurement.effective_limits.discharge_w);
    const auto stepped_w = limit_w / device.policy.power_step_w * device.policy.power_step_w;
    return {stepped_w == 0 ? BessDeviceState::bms_limited : BessDeviceState::available, stepped_w};
}

std::uint32_t magnitude(std::int32_t watts) noexcept {
    const auto value = static_cast<std::int64_t>(watts);
    return static_cast<std::uint32_t>(value < 0 ? -value : value);
}

std::int32_t signed_w(std::uint32_t watts, StorageDirection requested) noexcept {
    const auto value = static_cast<std::int64_t>(watts);
    return static_cast<std::int32_t>(requested == StorageDirection::charging ? -value : value);
}

std::uint32_t site_limit(BessRequest request, BessSiteBudget budget) noexcept {
    if (request.target_w >= 0) { return budget.pcc_discharge_limit_w; }
    auto allowed = budget.charge_limit_w;
    if (!request.grid_charge_allowed) { allowed = std::min(allowed, budget.pv_charge_limit_w); }
    if (request.charge_priority == TouChargePriority::load_first) {
        allowed = std::min(allowed, budget.strategy_charge_limit_w);
    }
    return allowed;
}

bool valid_scope(BessDirectionScope scope) noexcept {
    return scope.lease.target.binding.valid() && scope.lease.target.authority_generation != 0 &&
        scope.lease.generation != 0 && scope.lease.source < CommandSource::count &&
        scope.policy_revision != 0 && scope.clock_generation != 0;
}

bool matches_zero(const PowerIntent& claim, const domain::StorageCommandRequest& request) noexcept {
    const StorageCommandOwner owner{claim.lease.target.binding, claim.lease.target.authority_generation};
    return claim.target_w == 0 && request.target_w == 0 && request.effect_tolerance_w == 0 &&
        request.command_id == claim.command_id && request.deadline == claim.deadline && request.owner == owner;
}

bool opposite(StorageDirection left, StorageDirection right) noexcept {
    return left != StorageDirection::idle && right != StorageDirection::idle && left != right;
}
}  // namespace

std::optional<BessRequest> current_tou_request(const TouMatch& match, std::uint64_t policy_revision,
    std::uint64_t clock_generation) noexcept {
    if (policy_revision == 0 || clock_generation == 0 ||
        match.policy_revision != policy_revision || match.clock_generation != clock_generation ||
        (match.state != TouState::in_window && match.state != TouState::idle) || !match.target_w) {
        return std::nullopt;
    }
    return BessRequest{*match.target_w, match.priority, match.grid_charge_allowed};
}

BessPlan allocate_bess_power(std::span<const BessDevice> devices, BessRequest request, std::optional<BessSiteBudget> budget,
    DeviceSnapshot::TimePoint now, DeviceSnapshot::Duration max_age) noexcept {
    BessPlan plan;
    plan.unallocated_w = request.target_w;
    if (devices.size() > max_site_power_sources || now < DeviceSnapshot::TimePoint{} ||
        max_age <= DeviceSnapshot::Duration::zero() ||
        (request.charge_priority != TouChargePriority::load_first && request.charge_priority != TouChargePriority::charge_first)) {
        return plan;
    }
    if (!budget) {
        plan.state = BessPlanState::no_site_budget;
        return plan;
    }
    struct Work {
        const BessDevice* device;
        std::uint32_t capacity_w;
        std::uint32_t assigned_w;
    };
    std::array<Work, max_site_power_sources> work;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        const auto& device = devices[i];
        if (!device.binding.valid() || device.binding.runtime_epoch != devices.front().binding.runtime_epoch ||
            !valid(device.policy)) { return plan; }
        work[i] = {&device, 0, 0};
    }
    const auto active = std::span(work).first(devices.size());
    const auto device_id = [](const Work& item) { return item.device->binding.device_id; };
    std::ranges::sort(active, {}, device_id);
    if (std::ranges::adjacent_find(active, {}, device_id) != active.end()) { return plan; }

    plan.state = BessPlanState::planned;
    plan.count = active.size();
    const auto requested = direction(request.target_w);
    std::uint64_t capacity_w = 0;
    for (std::size_t i = 0; i < active.size(); ++i) {
        auto& item = active[i];
        const auto eligible = assess(*item.device, now, max_age);
        plan.setpoints[i] = {device_id(item), eligible.state, {}};
        if (!eligible.measurement) { continue; }
        const auto limit = capacity(*item.device, *eligible.measurement, requested);
        plan.setpoints[i].state = limit.state;
        plan.setpoints[i].target_w = 0;
        item.capacity_w = limit.watts;
        capacity_w += limit.watts;
    }
    const auto target_w = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        {capacity_w, magnitude(request.target_w), site_limit(request, *budget)}));
    if (target_w == 0) { return plan; }

    auto spare_w = target_w;
    for (auto& item : active) {
        const auto step = item.device->policy.power_step_w;
        const auto share_w = static_cast<std::uint64_t>(target_w) * item.capacity_w / capacity_w;
        item.assigned_w = static_cast<std::uint32_t>(share_w) / step * step;
        spare_w -= item.assigned_w;
    }
    for (std::size_t i = 0; i < active.size(); ++i) {
        auto& item = active[i];
        const auto step = item.device->policy.power_step_w;
        const auto addition = std::min(spare_w, item.capacity_w - item.assigned_w) / step * step;
        spare_w -= addition;
        item.assigned_w += addition;
        if (plan.setpoints[i].target_w) { plan.setpoints[i].target_w = signed_w(item.assigned_w, requested); }
    }
    plan.total_w = signed_w(target_w - spare_w, requested);
    plan.unallocated_w = request.target_w - plan.total_w;
    return plan;
}

BessDirectionDecision BessDirectionGuard::evaluate(BessDirectionScope scope, const BessDevice& device,
    std::optional<std::int32_t> requested_w, TimePoint now, Duration max_age) noexcept {
    if (now < last_at_) { return {}; }
    const auto previous_at = last_at_;
    last_at_ = now;
    const auto eligible = assess(device, now, max_age);
    if (!valid_scope(scope) || scope.lease.target.binding != device.binding ||
        (scope_.lease.target.binding.device_id != 0 && scope_.lease.target.binding.device_id != device.binding.device_id) ||
        !valid(device.policy) || !requested_w || !eligible.measurement) {
        require_sample_after_ = now;
        offered_zero_sequence_.reset();
        pending_zero_.reset();
        return {};
    }
    const auto& sample = *eligible.measurement;
    if (scope_ != scope) {
        if (scope_.lease.target.binding.device_id != 0) { require_sample_after_ = previous_at; }
        if (scope_.lease.target.binding != scope.lease.target.binding) { seen_sequence_ = 0; }
        scope_ = scope;
        offered_zero_sequence_.reset();
        pending_zero_.reset();
    }
    const auto sequence = device.snapshot->stamp().sequence;
    if ((require_sample_after_ && sample.oldest_sample_at <= *require_sample_after_) || sequence <= seen_sequence_) {
        return {BessDirectionState::repeated_sample, {}};
    }
    require_sample_after_.reset();
    seen_sequence_ = sequence;
    offered_zero_sequence_.reset();
    const auto requested = direction(*requested_w);
    if (magnitude(*requested_w) > capacity(device, sample, requested).watts ||
        magnitude(*requested_w) % device.policy.power_step_w != 0) {
        return {};
    }
    if (last_nonzero_direction_ == StorageDirection::idle) { last_nonzero_direction_ = sample.direction; }
    if (pending_zero_) {
        if (now < pending_zero_->deadline) { return {BessDirectionState::waiting_for_zero, {}}; }
        pending_zero_.reset();
    }
    const bool zero_required = device.policy.require_confirmed_zero &&
        (opposite(last_nonzero_direction_, requested) || opposite(sample.direction, requested) ||
         (requested == StorageDirection::idle && last_nonzero_direction_ != StorageDirection::idle));
    if (zero_required) {
        offered_zero_sequence_ = sequence;
        return {BessDirectionState::zero_required, 0};
    }
    if (requested != StorageDirection::idle) { last_nonzero_direction_ = requested; }
    return {BessDirectionState::setpoint, requested_w};
}

bool BessDirectionGuard::track_zero_claim(BessDirectionScope scope, const PowerIntent& claim,
    const domain::StorageCommandTrace& trace, CommandArbiter& arbiter, TimePoint now,
    std::optional<PowerPermission> permission) noexcept {
    if (scope != scope_ || claim.lease != scope.lease || !offered_zero_sequence_ || pending_zero_ ||
        trace.initial_sequence() != *offered_zero_sequence_ || !matches_zero(claim, trace.request()) ||
        trace.progress() != StorageCommandProgress::dispatched || now < last_at_ || now >= claim.deadline ||
        !arbiter.is_current(claim, now, permission)) {
        return false;
    }
    last_at_ = now;
    offered_zero_sequence_.reset();
    pending_zero_ = claim;
    return true;
}

bool BessDirectionGuard::confirm_zero(BessDirectionScope scope, const domain::StorageCommandTrace& trace,
    CommandArbiter& arbiter, TimePoint now, Duration max_age, std::optional<PowerPermission> permission) noexcept {
    if (scope != scope_ || !pending_zero_ || !matches_zero(*pending_zero_, trace.request()) || now < last_at_ ||
        trace.progress() != StorageCommandProgress::effect_observed || !trace.effect() ||
        max_age <= Duration::zero() || now < trace.effect()->verified_at ||
        now - trace.effect()->oldest_sample_at > max_age || trace.effect()->snapshot.sequence < seen_sequence_ ||
        !arbiter.is_current(*pending_zero_, now, permission)) {
        return false;
    }
    last_at_ = now;
    seen_sequence_ = trace.effect()->snapshot.sequence;
    require_sample_after_ = trace.effect()->oldest_sample_at;
    last_nonzero_direction_ = StorageDirection::idle;
    pending_zero_.reset();
    return true;
}

}  // namespace sbk::edge::control
