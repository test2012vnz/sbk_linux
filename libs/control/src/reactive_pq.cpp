#include <sbk_edge/control/reactive_pq.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace sbk::edge::control {
namespace {
using namespace std::chrono;
using TimePoint = domain::DeviceSnapshot::TimePoint;
using Duration = domain::DeviceSnapshot::Duration;

constexpr double epsilon = 1e-9;

bool capability_valid(const ReactiveDeviceCapability& cap) noexcept {
    return cap.device_id != 0 &&
        std::isfinite(cap.s_max_va) && cap.s_max_va > 0.0 &&
        std::isfinite(cap.p_max_w) && cap.p_max_w >= 0.0 && cap.p_max_w <= cap.s_max_va + epsilon &&
        std::isfinite(cap.q_max_var) && cap.q_max_var >= 0.0 && cap.q_max_var <= cap.s_max_va + epsilon &&
        std::isfinite(cap.q_min_var) && cap.q_min_var <= 0.0 && cap.q_min_var >= -(cap.s_max_va + epsilon) &&
        std::isfinite(cap.min_pf_ratio) && cap.min_pf_ratio >= 0.0 && cap.min_pf_ratio <= 1.0 &&
        std::isfinite(cap.q_step_var) && cap.q_step_var > 0.0;
}

bool policy_valid(const ReactivePqPolicy& policy) noexcept {
    if (!std::isfinite(policy.target_q_var) ||
        !std::isfinite(policy.target_pf_ratio) || policy.target_pf_ratio <= 0.0 || policy.target_pf_ratio > 1.0 ||
        !std::isfinite(policy.min_pcc_active_power_for_pf_w) || policy.min_pcc_active_power_for_pf_w <= 0.0 ||
        !std::isfinite(policy.deadband_var) || policy.deadband_var < 0.0 ||
        !std::isfinite(policy.max_q_ramp_var_per_second) || policy.max_q_ramp_var_per_second <= 0.0 ||
        !std::isfinite(policy.max_q_step_var) || policy.max_q_step_var <= 0.0) {
        return false;
    }
    return true;
}

bool window_valid(const SitePowerWindow& window) noexcept {
    return window.max_age > Duration::zero() &&
        window.max_sample_skew >= Duration::zero() &&
        window.max_sample_skew <= window.max_age;
}

Duration abs_duration(TimePoint a, TimePoint b) noexcept {
    return a >= b ? (a - b) : (b - a);
}

double apply_polarity(double value, PowerPolarity polarity) noexcept {
    const double signed_val = polarity == PowerPolarity::inverted ? -value : value;
    return signed_val == 0.0 ? 0.0 : signed_val;
}

struct ReadPairResult {
    bool ok{};
    bool stale{};
    double p_w{};
    double q_var{};
    TimePoint oldest{};
    TimePoint newest{};
};

ReadPairResult read_pq_snapshot(const domain::DeviceSnapshot* snapshot,
    const domain::DeviceSnapshotBinding& expected, domain::PointKey p_key, domain::PointKey q_key,
    PowerPolarity p_pol, PowerPolarity q_pol, const SitePowerWindow& window) noexcept {
    ReadPairResult out;
    if (!snapshot || !expected.valid() || snapshot->stamp().schema_version != 1 ||
        snapshot->stamp().sequence == 0 || snapshot->stamp().binding != expected) {
        return out;
    }
    const auto* p_def = domain::find_point_definition(p_key.id);
    const auto* q_def = domain::find_point_definition(q_key.id);
    if (!p_def || p_def->unit != "W" || !q_def || q_def->unit != "var") {
        return out;
    }
    const auto p_read = snapshot->read(p_key, window.now, window.max_age);
    const auto q_read = snapshot->read(q_key, window.now, window.max_age);
    if (!p_read || !q_read) { return out; }
    if (p_read->quality == domain::PointQuality::stale || q_read->quality == domain::PointQuality::stale) {
        out.stale = true;
        return out;
    }
    if (p_read->quality != domain::PointQuality::good || q_read->quality != domain::PointQuality::good ||
        !p_read->value || !q_read->value || !p_read->sampled_at || !q_read->sampled_at ||
        !std::isfinite(*p_read->value) || !std::isfinite(*q_read->value)) {
        return out;
    }
    out.ok = true;
    out.p_w = apply_polarity(*p_read->value, p_pol);
    out.q_var = apply_polarity(*q_read->value, q_pol);
    out.oldest = std::min(*p_read->sampled_at, *q_read->sampled_at);
    out.newest = std::max(*p_read->sampled_at, *q_read->sampled_at);
    return out;
}

double quantize_toward_zero(double value, double step) noexcept {
    if (step <= 0.0) { return value; }
    const double steps = std::floor((std::abs(value) + epsilon) / step);
    const double mag = steps * step;
    return value < 0.0 ? -mag : mag;
}

}  // namespace

DevicePqEnvelope compute_device_pq_envelope(const ReactiveDeviceCapability& cap,
    double active_power_w, PqPriority priority, double assigned_q_var) noexcept {
    DevicePqEnvelope env;
    if (!capability_valid(cap) || !std::isfinite(active_power_w) || !std::isfinite(assigned_q_var)) {
        return env;
    }
    env.valid = true;

    double q_limit_hi = cap.q_max_var;
    double q_limit_lo = cap.q_min_var;

    if (priority == PqPriority::p_priority) {
        const double p_sq = active_power_w * active_power_w;
        const double s_sq = cap.s_max_va * cap.s_max_va;
        const double q_circle = s_sq > p_sq ? std::sqrt(s_sq - p_sq) : 0.0;
        q_limit_hi = std::min(q_limit_hi, q_circle);
        q_limit_lo = std::max(q_limit_lo, -q_circle);
        if (cap.min_pf_ratio > 0.0) {
            const double tan_phi = std::sqrt(std::max(0.0, 1.0 - cap.min_pf_ratio * cap.min_pf_ratio)) / cap.min_pf_ratio;
            const double q_cone = std::abs(active_power_w) * tan_phi;
            q_limit_hi = std::min(q_limit_hi, q_cone);
            q_limit_lo = std::max(q_limit_lo, -q_cone);
        }
        env.q_max_available_var = std::max(0.0, q_limit_hi);
        env.q_min_available_var = std::min(0.0, q_limit_lo);
        env.p_ceiling_w = cap.p_max_w;
    } else {
        // Q-priority: allow full inverter Q capability, then derive resulting P ceiling from S_max^2 >= P^2 + Q^2.
        q_limit_hi = std::min(cap.q_max_var, cap.s_max_va);
        q_limit_lo = std::max(cap.q_min_var, -cap.s_max_va);
        env.q_max_available_var = std::max(0.0, q_limit_hi);
        env.q_min_available_var = std::min(0.0, q_limit_lo);

        const double clamped_q = std::clamp(assigned_q_var, env.q_min_available_var, env.q_max_available_var);
        const double q_sq = clamped_q * clamped_q;
        const double s_sq = cap.s_max_va * cap.s_max_va;
        const double p_circle = s_sq > q_sq ? std::sqrt(s_sq - q_sq) : 0.0;
        env.p_ceiling_w = std::min(cap.p_max_w, p_circle);
    }
    return env;
}

ReactivePqResult ReactivePqShadow::evaluate(const ReactivePccSource& pcc,
    std::span<const ReactiveDeviceSource> devices, SitePowerWindow window,
    ReactivePqPolicy policy, ExportShadowContext context, SiteControlAuthority authority) {
    ReactivePqResult result;
    if (!policy_valid(policy) || !window_valid(window) || devices.size() > max_reactive_pq_devices) {
        result.reason = ReactiveControlReason::invalid_policy;
        return result;
    }
    if (window.now < last_evaluation_) {
        result.reason = ReactiveControlReason::invalid_policy;
        return result;
    }
    last_evaluation_ = window.now;

    auto apply_fallback = [&](ReactiveControlReason reason) -> ReactivePqResult {
        result.reason = reason;
        result.fallback_active = true;
        armed_ = false;
        pcc_through_ = window.now;
        if (policy.fallback == ReactiveFallbackPolicy::fallback_zero_var) {
            result.proposed_site_q_var = 0.0;
            last_site_q_target_var_ = 0.0;
        } else {
            result.proposed_site_q_var = last_site_q_target_var_;
        }
        return result;
    };

    if (!authority.valid() || !context.binding_and_capability_match) {
        return apply_fallback(ReactiveControlReason::authority_mismatch);
    }
    if (!context.owner_available) {
        return apply_fallback(ReactiveControlReason::owner_unavailable);
    }
    if (authority_ != authority) {
        authority_ = authority;
        armed_ = false;
        pending_.reset();
        resume_after_.reset();
    }

    // Validate PCC snapshot for modes that depend on PCC (all modes check PCC epoch consistency if provided).
    if (pcc.expected.runtime_epoch != authority.runtime_epoch) {
        return apply_fallback(ReactiveControlReason::authority_mismatch);
    }
    const auto pcc_read = read_pq_snapshot(pcc.snapshot, pcc.expected, pcc.active_power_point,
        pcc.reactive_power_point, pcc.active_polarity, pcc.reactive_polarity, window);
    if (!pcc_read.ok) {
        return apply_fallback(pcc_read.stale ? ReactiveControlReason::pcc_stale
                                             : ReactiveControlReason::input_unavailable);
    }
    if (abs_duration(pcc_read.newest, pcc_read.oldest) > window.max_sample_skew) {
        return apply_fallback(ReactiveControlReason::sample_skew);
    }
    result.observed_pcc_p_w = pcc_read.p_w;
    result.observed_pcc_q_var = pcc_read.q_var;
    const double pcc_s_va = std::hypot(pcc_read.p_w, pcc_read.q_var);
    if (pcc_s_va > epsilon) {
        result.observed_pcc_pf_ratio = std::abs(pcc_read.p_w) / pcc_s_va;
    }

    // Check duplicate device IDs and gather eligible controllable inverters/PCS.
    std::set<std::uint32_t> seen_ids;
    std::vector<std::size_t> eligible_indices;
    result.devices.reserve(devices.size());
    double current_fleet_q_var = 0.0;

    for (std::size_t idx = 0; idx < devices.size(); ++idx) {
        const auto& dev = devices[idx];
        ReactiveDeviceProposal prop;
        prop.device_id = dev.capability.device_id;

        if (!capability_valid(dev.capability) || !seen_ids.insert(dev.capability.device_id).second) {
            result.reason = ReactiveControlReason::invalid_policy;
            result.devices.clear();
            return result;
        }
        if (!dev.capability.controllable || dev.expected.device_id != dev.capability.device_id ||
            dev.expected.runtime_epoch != authority.runtime_epoch) {
            result.devices.push_back(prop);
            continue;
        }
        const auto dev_read = read_pq_snapshot(dev.snapshot, dev.expected, dev.active_power_point,
            dev.reactive_power_point, dev.active_polarity, dev.reactive_polarity, window);
        if (!dev_read.ok ||
            abs_duration(dev_read.newest, dev_read.oldest) > window.max_sample_skew ||
            abs_duration(dev_read.oldest, pcc_read.oldest) > window.max_sample_skew ||
            abs_duration(dev_read.newest, pcc_read.newest) > window.max_sample_skew) {
            result.devices.push_back(prop);
            continue;
        }
        const auto env = compute_device_pq_envelope(dev.capability, dev_read.p_w, policy.priority, 0.0);
        if (!env.valid) {
            result.devices.push_back(prop);
            continue;
        }
        prop.eligible = true;
        prop.current_p_w = dev_read.p_w;
        prop.current_q_var = dev_read.q_var;
        prop.q_min_available_var = env.q_min_available_var;
        prop.q_max_available_var = env.q_max_available_var;
        prop.resulting_p_ceiling_w = env.p_ceiling_w;
        current_fleet_q_var += dev_read.q_var;
        eligible_indices.push_back(idx);
        result.devices.push_back(prop);
    }

    const auto previous_pcc = pcc_through_;
    const bool fresh_pcc = !previous_pcc || pcc_read.oldest > *previous_pcc;
    if (fresh_pcc) { pcc_through_ = pcc_read.newest; }

    if (!fresh_pcc) {
        result.reason = ReactiveControlReason::repeated_sample;
        return result;
    }
    if (!armed_ || !previous_pcc) {
        armed_ = true;
        last_site_q_target_var_ = current_fleet_q_var;
        result.reason = ReactiveControlReason::rearming;
        return result;
    }
    if (pending_) {
        result.reason = ReactiveControlReason::pending_effect;
        return result;
    }
    if (resume_after_ && pcc_read.oldest <= *resume_after_) {
        result.reason = ReactiveControlReason::repeated_sample;
        return result;
    }
    if (eligible_indices.empty()) {
        return apply_fallback(ReactiveControlReason::no_controllable_capacity);
    }

    // Compute desired site reactive power target.
    double desired_site_q_var = 0.0;
    if (policy.mode == ReactiveControlMode::fixed_q_var) {
        desired_site_q_var = policy.target_q_var;
    } else {
        double pcc_q_target = policy.target_q_var;
        if (policy.mode == ReactiveControlMode::pcc_pf_target) {
            if (std::abs(pcc_read.p_w) < policy.min_pcc_active_power_for_pf_w) {
                result.reason = ReactiveControlReason::low_active_power_for_pf;
                return result;
            }
            const double tan_phi = std::sqrt(std::max(0.0, 1.0 - policy.target_pf_ratio * policy.target_pf_ratio)) /
                policy.target_pf_ratio;
            const double mag = std::abs(pcc_read.p_w) * tan_phi;
            pcc_q_target = policy.target_pf_inductive ? mag : -mag;
        }
        const double pcc_q_error = pcc_read.q_var - pcc_q_target;
        if (std::abs(pcc_q_error) <= policy.deadband_var + epsilon) {
            result.desired_site_q_var = current_fleet_q_var;
            result.reason = ReactiveControlReason::deadband;
            return result;
        }
        desired_site_q_var = current_fleet_q_var + pcc_q_error;
    }
    result.desired_site_q_var = desired_site_q_var;

    // Apply monotonic ramp rate and max step relative to last_site_q_target_var_.
    constexpr auto max_ramp_interval = seconds(60);
    const auto elapsed = std::min(duration_cast<microseconds>(pcc_read.oldest - *previous_pcc),
        duration_cast<microseconds>(max_ramp_interval));
    const double elapsed_s = static_cast<double>(elapsed.count()) / 1'000'000.0;
    const double max_delta = std::min(policy.max_q_step_var, policy.max_q_ramp_var_per_second * elapsed_s);
    const double raw_delta = desired_site_q_var - last_site_q_target_var_;
    if (std::abs(raw_delta) <= epsilon) {
        result.reason = ReactiveControlReason::deadband;
        return result;
    }
    if (max_delta <= epsilon) {
        result.reason = ReactiveControlReason::rate_limited;
        return result;
    }
    const double clamped_delta = std::clamp(raw_delta, -max_delta, max_delta);
    const double ramped_site_q = last_site_q_target_var_ + clamped_delta;

    // Sort eligible indices deterministically by device_id for repeatable quantization remainder allocation.
    std::ranges::sort(eligible_indices, [&](std::size_t a, std::size_t b) {
        return devices[a].capability.device_id < devices[b].capability.device_id;
    });

    double total_cap = 0.0;
    for (const auto idx : eligible_indices) {
        total_cap += ramped_site_q >= 0.0
            ? result.devices[idx].q_max_available_var
            : std::abs(result.devices[idx].q_min_available_var);
    }
    if (total_cap <= epsilon && std::abs(ramped_site_q) > epsilon) {
        result.saturated = true;
        result.unallocated_q_var = ramped_site_q;
        result.proposed_site_q_var = 0.0;
        result.reason = ReactiveControlReason::no_controllable_capacity;
        return result;
    }

    const double capped_target = ramped_site_q >= 0.0
        ? std::min(ramped_site_q, total_cap)
        : std::max(ramped_site_q, -total_cap);
    if (std::abs(ramped_site_q - capped_target) > epsilon) {
        result.saturated = true;
    }

    // Proportional allocation with step quantization.
    double allocated = 0.0;
    for (const auto idx : eligible_indices) {
        const auto& cap = devices[idx].capability;
        const double dev_cap = capped_target >= 0.0
            ? result.devices[idx].q_max_available_var
            : std::abs(result.devices[idx].q_min_available_var);
        const double share = total_cap > epsilon ? capped_target * (dev_cap / total_cap) : 0.0;
        double q_dev = quantize_toward_zero(share, cap.q_step_var);
        q_dev = std::clamp(q_dev, result.devices[idx].q_min_available_var, result.devices[idx].q_max_available_var);
        result.devices[idx].proposed_q_var = q_dev;
        allocated += q_dev;
    }

    // Distribute remaining full steps by ascending device_id without exceeding device capability.
    for (const auto idx : eligible_indices) {
        const auto& cap = devices[idx].capability;
        const double remaining = capped_target - allocated;
        if (std::abs(remaining) + epsilon < cap.q_step_var) { continue; }
        const double step = remaining >= 0.0 ? cap.q_step_var : -cap.q_step_var;
        const double headroom = remaining >= 0.0
            ? (result.devices[idx].q_max_available_var - result.devices[idx].proposed_q_var)
            : (result.devices[idx].proposed_q_var - result.devices[idx].q_min_available_var);
        const double extra_steps = std::floor((std::min(std::abs(remaining), std::max(0.0, headroom)) + epsilon) / cap.q_step_var);
        if (extra_steps >= 1.0) {
            const double add = extra_steps * step;
            result.devices[idx].proposed_q_var += add;
            allocated += add;
        }
    }

    // Recompute resulting P ceiling for each device with its assigned Q (especially for q_priority!).
    for (const auto idx : eligible_indices) {
        const auto env = compute_device_pq_envelope(devices[idx].capability, result.devices[idx].current_p_w,
            policy.priority, result.devices[idx].proposed_q_var);
        result.devices[idx].resulting_p_ceiling_w = env.p_ceiling_w;
    }

    result.proposed_site_q_var = allocated;
    result.unallocated_q_var = desired_site_q_var - allocated;
    if (std::abs(desired_site_q_var) > total_cap + epsilon) {
        result.saturated = true;
    }

    if (last_ticket_ == std::numeric_limits<std::uint64_t>::max()) {
        result.reason = ReactiveControlReason::rate_limited;
        return result;
    }
    last_site_q_target_var_ = allocated;
    pending_ = PendingCommand{++last_ticket_, window.now, allocated, ReactiveCommandStage::accepted};
    result.command_ticket = pending_->ticket;
    result.reason = result.saturated ? ReactiveControlReason::applied_saturated
                                     : ReactiveControlReason::applied_within_capability;
    return result;
}

bool ReactivePqShadow::resolve_command(std::uint64_t ticket, ReactiveCommandStage stage,
    TimePoint evidence_at, TimePoint now) noexcept {
    if (!pending_ || pending_->ticket != ticket || evidence_at < pending_->issued_at || evidence_at > now) {
        return false;
    }
    pending_->last_stage = stage;
    if (stage == ReactiveCommandStage::accepted || stage == ReactiveCommandStage::readback_only) {
        // Accepted/readback alone does not prove reactive power effect on the AC bus.
        return true;
    }
    resume_after_ = evidence_at;
    pending_.reset();
    return true;
}

std::optional<ReactiveCommandStage> ReactivePqShadow::pending_stage() const noexcept {
    if (!pending_) { return std::nullopt; }
    return pending_->last_stage;
}

std::string_view to_string(ReactiveControlReason reason) noexcept {
    switch (reason) {
        case ReactiveControlReason::invalid_policy: return "invalid_policy";
        case ReactiveControlReason::authority_mismatch: return "authority_mismatch";
        case ReactiveControlReason::owner_unavailable: return "owner_unavailable";
        case ReactiveControlReason::input_unavailable: return "input_unavailable";
        case ReactiveControlReason::pcc_stale: return "pcc_stale";
        case ReactiveControlReason::sample_skew: return "sample_skew";
        case ReactiveControlReason::repeated_sample: return "repeated_sample";
        case ReactiveControlReason::rearming: return "rearming";
        case ReactiveControlReason::pending_effect: return "pending_effect";
        case ReactiveControlReason::low_active_power_for_pf: return "low_active_power_for_pf";
        case ReactiveControlReason::deadband: return "deadband";
        case ReactiveControlReason::no_controllable_capacity: return "no_controllable_capacity";
        case ReactiveControlReason::rate_limited: return "rate_limited";
        case ReactiveControlReason::applied_within_capability: return "applied_within_capability";
        case ReactiveControlReason::applied_saturated: return "applied_saturated";
    }
    return "input_unavailable";
}

}  // namespace sbk::edge::control
