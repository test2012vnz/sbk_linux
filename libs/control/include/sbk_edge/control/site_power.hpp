#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <cstddef>
#include <compare>
#include <cstdint>
#include <optional>
#include <span>

namespace sbk::edge::control {

inline constexpr std::size_t max_site_power_sources = 300;

enum class SitePowerRole { pcc, pv, pcs, busbar };
enum class PowerPolarity { as_reported, inverted };

struct SitePowerSource {
    domain::DeviceSnapshotBinding expected;
    SitePowerRole role{};
    domain::PointKey point;
    PowerPolarity polarity{};
    // The caller keeps this immutable snapshot alive for the synchronous evaluation.
    const domain::DeviceSnapshot* snapshot{};
};

struct SitePowerWindow {
    domain::DeviceSnapshot::TimePoint now;
    domain::DeviceSnapshot::Duration max_age;
    domain::DeviceSnapshot::Duration max_sample_skew;
};

struct PowerSampleRange {
    domain::DeviceSnapshot::TimePoint oldest;
    domain::DeviceSnapshot::TimePoint newest;
};

struct SitePowerSubtotal {
    // PCC positive is import, PV positive is generation, PCS positive is discharge.
    std::optional<std::int64_t> observed_w;
    std::size_t configured_sources{};
    std::size_t accepted_sources{};
    std::size_t stale_sources{};
    std::size_t binding_mismatches{};
    std::uint64_t generation_w{};
    std::uint64_t export_w{};
    std::optional<PowerSampleRange> samples;

    [[nodiscard]] bool complete() const noexcept {
        return configured_sources != 0 && accepted_sources == configured_sources;
    }
};

enum class SitePowerError { invalid_window, invalid_source, duplicate_device, too_many_sources };

struct SitePowerAggregate {
    SitePowerSubtotal pcc;
    SitePowerSubtotal pv;
    SitePowerSubtotal pcs;
    std::optional<domain::DeviceSnapshot::TimePoint> oldest_sample_at;
    std::optional<domain::DeviceSnapshot::TimePoint> newest_sample_at;
    std::optional<std::int64_t> estimated_load_w;
    std::optional<SitePowerError> error;
    SitePowerSubtotal busbar;
    std::optional<domain::RuntimeEpoch> runtime_epoch;
};

[[nodiscard]] SitePowerAggregate aggregate_site_power(std::span<const SitePowerSource> sources,
    SitePowerWindow window) noexcept;

struct ExportShadowPolicy {
    std::int32_t target_grid_import_w{};
    std::int32_t pcc_meter_offset_w{};
    std::uint32_t export_safety_margin_w{};
    std::uint32_t production_ceiling_w{};
};

struct ExportShadowContext {
    bool binding_and_capability_match{};
    bool owner_available{};
};

struct SiteControlAuthority {
    domain::RuntimeEpoch runtime_epoch;
    std::uint64_t topology_revision{};
    std::uint64_t policy_revision{};
    std::uint64_t owner_generation{};

    [[nodiscard]] bool valid() const noexcept {
        return runtime_epoch.valid() && topology_revision != 0 && policy_revision != 0 && owner_generation != 0;
    }
    auto operator<=>(const SiteControlAuthority&) const = default;
};

enum class ExportShadowReason {
    invalid_input, binding_or_capability_mismatch, owner_unavailable,
    pcc_incomplete, pcc_stale, production_incomplete, sample_skew, curtail, hold
};

struct ExportShadowResult {
    SitePowerAggregate site;
    ExportShadowReason reason;
    std::optional<std::uint32_t> proposed_production_w;
    std::optional<std::int64_t> pcc_error_w{};
};

[[nodiscard]] ExportShadowResult evaluate_export_shadow(std::span<const SitePowerSource> sources,
    SitePowerWindow window, ExportShadowPolicy policy, ExportShadowContext context) noexcept;

}  // namespace sbk::edge::control
