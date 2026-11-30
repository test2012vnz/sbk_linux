#include <sbk_edge/control/solar_ceiling.hpp>

#include <algorithm>
#include <limits>

namespace sbk::edge::control {
namespace {
constexpr std::int64_t max_aggregate_w = static_cast<std::int64_t>(max_site_power_sources) *
    (static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()) + 1);

bool coherent(const SitePowerSubtotal& pcc, const SitePowerSubtotal& branch, const SitePowerSubtotal& pv,
    SitePowerWindow window) noexcept {
    if (!pcc.complete() || !branch.complete() || !pv.complete() || !pcc.samples || !branch.samples || !pv.samples ||
        pcc.binding_mismatches || branch.binding_mismatches || pv.binding_mismatches) {
        return false;
    }
    for (const auto range : {*pcc.samples, *branch.samples, *pv.samples}) {
        if (range.oldest < domain::DeviceSnapshot::TimePoint{} || range.oldest > range.newest) { return false; }
    }
    const auto oldest = std::min({pcc.samples->oldest, branch.samples->oldest, pv.samples->oldest});
    const auto newest = std::max({pcc.samples->newest, branch.samples->newest, pv.samples->newest});
    return newest <= window.now && window.now - oldest <= window.max_age && newest - oldest <= window.max_sample_skew;
}

bool regressed(PowerSampleRange next, const std::optional<PowerSampleRange>& previous) noexcept {
    return previous && (next.oldest < previous->oldest || next.newest < previous->newest);
}

bool advanced(PowerSampleRange next, const std::optional<PowerSampleRange>& previous) noexcept {
    return !previous || next.oldest > previous->newest;
}
}  // namespace

SolarCeilingResult SolarCeilingShadow::evaluate(const SitePowerAggregate& site, SitePowerWindow window,
    SolarCeilingPolicy policy, SolarCeilingDemand demand, ExportShadowContext context,
    SiteControlAuthority authority) noexcept {
    SolarCeilingResult result;
    result.pv_cap_w = cap_;
    if (window.now < last_evaluation_) { return result; }
    last_evaluation_ = window.now;
    if (site.error || !authority.valid() || site.runtime_epoch != authority.runtime_epoch ||
        !context.owner_available || !context.binding_and_capability_match ||
        policy.pv_nameplate_w == 0 || policy.release_band_percent >= 100 ||
        window.max_age <= domain::DeviceSnapshot::Duration::zero() || window.max_sample_skew > window.max_age ||
        !coherent(site.pcc, site.busbar, site.pv, window) || !site.pcc.observed_w ||
        *site.pcc.observed_w < -max_aggregate_w || *site.pcc.observed_w > max_aggregate_w ||
        site.busbar.export_w > static_cast<std::uint64_t>(max_aggregate_w) ||
        site.pv.generation_w > static_cast<std::uint64_t>(max_aggregate_w)) {
        resume_after_ = window.now;
        return result;
    }
    const auto pcc = *site.pcc.samples;
    const auto branch = *site.busbar.samples;
    const auto pv = *site.pv.samples;
    if (resume_after_ && std::min({pcc.oldest, branch.oldest, pv.oldest}) <= *resume_after_) {
        result.reason = SolarCeilingReason::rearming;
        return result;
    }
    if (regressed(pcc, pcc_through_) || regressed(branch, branch_through_)) {
        result.reason = SolarCeilingReason::repeated_sample;
        return result;
    }
    const bool can_release = authority_ == authority && !resume_after_;
    if (cap_) { cap_ = std::min(*cap_, policy.pv_nameplate_w); }
    authority_ = authority;
    resume_after_.reset();

    const auto flow_w = static_cast<std::uint64_t>(std::max<std::int64_t>(0,
        *site.pcc.observed_w + static_cast<std::int64_t>(site.busbar.export_w) + demand.pcc_offset_w));
    result.busbar_flow_w = flow_w;
    const bool fresh = advanced(pcc, pcc_through_) || advanced(branch, branch_through_);
    if (advanced(pcc, pcc_through_)) { pcc_through_ = pcc; }
    if (advanced(branch, branch_through_)) { branch_through_ = branch; }
    const auto gross_w = site.pv.generation_w;
    if (flow_w > policy.busbar_threshold_w) {
        const auto prior_cap = cap_;
        if (cap_ && gross_w < *cap_) { cap_ = static_cast<std::uint32_t>(gross_w); }
        if (!fresh) {
            result.reason = SolarCeilingReason::repeated_sample;
        } else if (prior_cap && ((cut_pv_through_ && pv.oldest <= *cut_pv_through_) ||
            gross_w > static_cast<std::uint64_t>(*prior_cap) + policy.settle_tolerance_w)) {
            result.reason = SolarCeilingReason::waiting_for_effect;
        } else {
            const auto excess_w = flow_w - policy.busbar_threshold_w;
            const auto baseline_w = std::min<std::uint64_t>(cap_.value_or(policy.pv_nameplate_w), gross_w);
            cap_ = static_cast<std::uint32_t>(excess_w >= baseline_w ? 0 : baseline_w - excess_w);
            result.reason = SolarCeilingReason::cut;
        }
        if (cap_ != prior_cap) { cut_pv_through_ = pv.newest; }
    } else if (!cap_) {
        result.reason = SolarCeilingReason::normal;
    } else if (!fresh) {
        result.reason = SolarCeilingReason::repeated_sample;
    } else if (!can_release) {
        result.reason = SolarCeilingReason::rearming;
    } else if (flow_w * 100 > static_cast<std::uint64_t>(policy.busbar_threshold_w) * policy.release_band_percent ||
        policy.release_step_w == 0) {
        result.reason = SolarCeilingReason::hysteresis;
    } else {
        const auto raised_w = static_cast<std::uint64_t>(*cap_) + policy.release_step_w;
        if (raised_w >= policy.pv_nameplate_w) { cap_.reset(); }
        else { cap_ = static_cast<std::uint32_t>(raised_w); }
        cut_pv_through_.reset();
        result.reason = SolarCeilingReason::released;
    }

    result.pv_cap_w = cap_;
    const auto maximum_w = cap_.value_or(policy.pv_nameplate_w);
    result.reserve_exceeds_cap = demand.uncontrolled_reserve_w > maximum_w;
    const auto remaining_w = maximum_w - std::min(maximum_w, demand.uncontrolled_reserve_w);
    result.controllable_pv_budget_w = std::min(remaining_w, demand.controllable_request_w);
    return result;
}

}  // namespace sbk::edge::control
