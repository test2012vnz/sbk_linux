#include <sbk_edge/control/anti_export.hpp>

#include <algorithm>
#include <chrono>
#include <limits>

namespace sbk::edge::control {

AntiExportResult AntiExportShadow::evaluate(std::span<const SitePowerSource> sources, SitePowerWindow window,
    AntiExportPolicy policy, ExportShadowContext context, SiteControlAuthority authority) noexcept {
    using namespace std::chrono;
    AntiExportResult result{evaluate_export_shadow(sources, window, policy.export_limit, context),
        ReleaseReason::unavailable, {}, {}};
    if (window.now < last_evaluation_) { return result; }
    last_evaluation_ = window.now;
    if (!authority.valid() || result.base.site.runtime_epoch != authority.runtime_epoch ||
        !result.base.proposed_production_w || !result.base.pcc_error_w || !result.base.site.pcc.samples) {
        armed_ = false;
        pcc_through_ = window.now;
        return result;
    }
    if (authority_ != authority) {
        authority_ = authority;
        armed_ = false;
    }

    const auto pcc = *result.base.site.pcc.samples;
    const auto previous = pcc_through_;
    const bool fresh = !previous || pcc.oldest > *previous;
    if (fresh) { pcc_through_ = pcc.newest; }

    if (result.base.reason == ExportShadowReason::curtail) {
        if (fresh) { armed_ = true; }
        result.reason = ReleaseReason::curtail;
        result.new_target_w = result.base.proposed_production_w;
        return result;
    }
    if (!fresh) {
        result.reason = ReleaseReason::repeated_pcc;
        return result;
    }
    if (!armed_ || !previous) {
        armed_ = true;
        result.reason = ReleaseReason::rearming;
        return result;
    }
    if (pending_) {
        result.reason = ReleaseReason::pending_effect;
        return result;
    }
    const auto import_excess_w = *result.base.pcc_error_w - policy.release_deadband_w;
    if (import_excess_w <= 0) {
        result.reason = ReleaseReason::deadband;
        return result;
    }
    const auto baseline_w = *result.base.proposed_production_w;
    const auto headroom_w = policy.export_limit.production_ceiling_w - baseline_w;
    if (headroom_w == 0) {
        result.reason = ReleaseReason::no_headroom;
        return result;
    }
    // Limit the elapsed budget after a long interval and keep W * us within uint64.
    constexpr microseconds max_release_interval = seconds(60);
    constexpr auto us_per_second = microseconds(seconds(1)).count();
    const auto elapsed = std::min(duration_cast<microseconds>(pcc.oldest - *previous), max_release_interval);
    const auto ramp_w = policy.release_rate_w_per_second * static_cast<std::uint64_t>(elapsed.count()) /
        static_cast<std::uint64_t>(us_per_second);
    const auto increase_w = std::min<std::uint64_t>(
        {ramp_w, static_cast<std::uint64_t>(import_excess_w), policy.release_max_step_w, headroom_w});
    if (increase_w == 0 || last_ticket_ == std::numeric_limits<std::uint64_t>::max()) {
        result.reason = ReleaseReason::rate_limited;
        return result;
    }
    pending_ = PendingIncrease{++last_ticket_, window.now};
    result.reason = ReleaseReason::released;
    result.new_target_w = baseline_w + static_cast<std::uint32_t>(increase_w);
    result.increase_ticket = pending_->ticket;
    return result;
}

bool AntiExportShadow::resolve_increase(std::uint64_t ticket, IncreaseOutcome outcome,
    domain::DeviceSnapshot::TimePoint evidence_at, domain::DeviceSnapshot::TimePoint now) noexcept {
    if (!pending_ || ticket != pending_->ticket || evidence_at < pending_->issued_at || evidence_at > now ||
        now < last_evaluation_ || (outcome != IncreaseOutcome::effect_observed &&
            outcome != IncreaseOutcome::definitively_not_applied)) {
        return false;
    }
    pcc_through_ = std::max(pcc_through_.value_or(evidence_at), evidence_at);
    last_evaluation_ = now;
    pending_.reset();
    return true;
}

}  // namespace sbk::edge::control
