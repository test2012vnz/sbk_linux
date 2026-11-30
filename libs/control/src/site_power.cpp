#include <sbk_edge/control/site_power.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace sbk::edge::control {
namespace {

using domain::DeviceSnapshot;
using domain::PointId;
using domain::PointQuality;

SitePowerAggregate invalid(SitePowerError error) noexcept {
    SitePowerAggregate result;
    result.error = error;
    return result;
}

SitePowerSubtotal* subtotal_for(SitePowerAggregate& result, const SitePowerSource& source) noexcept {
    if (source.point.instance != 0) { return nullptr; }
    switch (source.role) {
        case SitePowerRole::pcc:
            return source.point.id == PointId::active_power_total ||
                source.point.id == PointId::grid_exchange_active_power ? &result.pcc : nullptr;
        case SitePowerRole::pv:
            return source.point.id == PointId::active_power_total ? &result.pv : nullptr;
        case SitePowerRole::pcs:
            return source.point.id == PointId::battery_active_power ? &result.pcs : nullptr;
        case SitePowerRole::busbar:
            return source.point.id == PointId::active_power_total ||
                source.point.id == PointId::grid_exchange_active_power ? &result.busbar : nullptr;
    }
    return nullptr;
}

void accumulate(SitePowerAggregate& result, SitePowerSubtotal& subtotal,
    const SitePowerSource& source, SitePowerWindow window) noexcept {
    ++subtotal.configured_sources;
    if (!source.snapshot) { return; }
    if (source.snapshot->stamp().binding != source.expected) {
        ++subtotal.binding_mismatches;
        return;
    }
    const auto reading = source.snapshot->read(source.point, window.now, window.max_age);
    if (!reading) { return; }
    if (reading->quality == PointQuality::stale) { ++subtotal.stale_sources; }
    if (reading->quality != PointQuality::good || !reading->value || !reading->sampled_at) { return; }

    const auto power_w = *reading->value;
    if (power_w < std::numeric_limits<std::int32_t>::min() ||
        power_w > std::numeric_limits<std::int32_t>::max()) {
        return;
    }
    const auto rounded_w = static_cast<std::int64_t>(std::llround(power_w));
    const auto signed_w = source.polarity == PowerPolarity::inverted ? -rounded_w : rounded_w;
    subtotal.observed_w = subtotal.observed_w.value_or(0) + signed_w;
    subtotal.generation_w += static_cast<std::uint64_t>(std::max<std::int64_t>(0, signed_w));
    subtotal.export_w += static_cast<std::uint64_t>(std::max<std::int64_t>(0, -signed_w));
    ++subtotal.accepted_sources;

    const auto sampled_at = *reading->sampled_at;
    const auto range = subtotal.samples.value_or(PowerSampleRange{sampled_at, sampled_at});
    subtotal.samples = PowerSampleRange{std::min(sampled_at, range.oldest), std::max(sampled_at, range.newest)};
    if (source.role != SitePowerRole::busbar) {
        result.oldest_sample_at = std::min(sampled_at, result.oldest_sample_at.value_or(sampled_at));
        result.newest_sample_at = std::max(sampled_at, result.newest_sample_at.value_or(sampled_at));
    }
}

bool complete_if_configured(const SitePowerSubtotal& subtotal) noexcept {
    return subtotal.configured_sources == subtotal.accepted_sources;
}

}  // namespace

SitePowerAggregate aggregate_site_power(std::span<const SitePowerSource> sources,
    SitePowerWindow window) noexcept {
    if (window.now < DeviceSnapshot::TimePoint{} || window.max_age <= DeviceSnapshot::Duration::zero() ||
        window.max_sample_skew < DeviceSnapshot::Duration::zero() || window.max_sample_skew > window.max_age) {
        return invalid(SitePowerError::invalid_window);
    }
    if (sources.size() > max_site_power_sources) { return invalid(SitePowerError::too_many_sources); }

    SitePowerAggregate result;
    if (!sources.empty()) { result.runtime_epoch = sources.front().expected.runtime_epoch; }
    std::array<std::uint32_t, max_site_power_sources> device_ids;
    std::size_t count = 0;
    for (const auto& source : sources) {
        auto* subtotal = subtotal_for(result, source);
        if (!subtotal || !source.expected.valid() ||
            source.expected.runtime_epoch != result.runtime_epoch ||
            (source.polarity != PowerPolarity::as_reported && source.polarity != PowerPolarity::inverted)) {
            return invalid(SitePowerError::invalid_source);
        }
        device_ids[count++] = source.expected.device_id;
        accumulate(result, *subtotal, source, window);
    }
    const auto ids = std::span(device_ids).first(count);
    std::ranges::sort(ids);
    if (std::ranges::adjacent_find(ids) != ids.end()) { return invalid(SitePowerError::duplicate_device); }

    if (result.pcc.complete() && complete_if_configured(result.pv) && complete_if_configured(result.pcs) &&
        *result.newest_sample_at - *result.oldest_sample_at <= window.max_sample_skew) {
        result.estimated_load_w = *result.pcc.observed_w + result.pv.observed_w.value_or(0) +
            result.pcs.observed_w.value_or(0);
    }
    return result;
}

ExportShadowResult evaluate_export_shadow(std::span<const SitePowerSource> sources,
    SitePowerWindow window, ExportShadowPolicy policy, ExportShadowContext context) noexcept {
    auto site = aggregate_site_power(sources, window);
    if (site.error) { return {site, ExportShadowReason::invalid_input, {}}; }
    if (!context.binding_and_capability_match || site.pcc.binding_mismatches ||
        site.pv.binding_mismatches || site.pcs.binding_mismatches) {
        return {site, ExportShadowReason::binding_or_capability_mismatch, {}};
    }
    if (!context.owner_available) { return {site, ExportShadowReason::owner_unavailable, {}}; }
    if (!site.pcc.complete()) {
        return {site, site.pcc.stale_sources ? ExportShadowReason::pcc_stale : ExportShadowReason::pcc_incomplete, {}};
    }
    if (site.pv.configured_sources + site.pcs.configured_sources == 0 ||
        !complete_if_configured(site.pv) || !complete_if_configured(site.pcs)) {
        return {site, ExportShadowReason::production_incomplete, {}};
    }
    if (!site.estimated_load_w) { return {site, ExportShadowReason::sample_skew, {}}; }

    const auto baseline_w = site.pv.observed_w.value_or(0) + site.pcs.observed_w.value_or(0);
    const auto error_w = *site.pcc.observed_w + policy.pcc_meter_offset_w -
        policy.export_safety_margin_w - policy.target_grid_import_w;
    const auto corrected_w = baseline_w + std::min<std::int64_t>(0, error_w);
    const auto proposed_w = std::clamp<std::int64_t>(corrected_w, 0, policy.production_ceiling_w);
    const auto reason = error_w < 0 || corrected_w > policy.production_ceiling_w
        ? ExportShadowReason::curtail : ExportShadowReason::hold;
    return {site, reason, static_cast<std::uint32_t>(proposed_w), error_w};
}

}  // namespace sbk::edge::control
