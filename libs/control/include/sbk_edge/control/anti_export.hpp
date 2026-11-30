#pragma once

#include <sbk_edge/control/site_power.hpp>

namespace sbk::edge::control {

struct AntiExportPolicy {
    ExportShadowPolicy export_limit;
    std::uint32_t release_deadband_w{};
    std::uint32_t release_rate_w_per_second{};
    std::uint32_t release_max_step_w{};
};

enum class ReleaseReason {
    unavailable, curtail, rearming, repeated_pcc, pending_effect, deadband, no_headroom, rate_limited, released
};
enum class IncreaseOutcome { effect_observed, definitively_not_applied };

struct AntiExportResult {
    ExportShadowResult base;
    ReleaseReason reason{ReleaseReason::unavailable};
    // Only curtail and released produce a new intent. The base holds diagnostics.
    std::optional<std::uint32_t> new_target_w;
    std::optional<std::uint64_t> increase_ticket;
};

// Owned by the sequential Runtime composition for a single site. Each change
// to a PCC binding must advance topology_revision before supplying new data.
class AntiExportShadow final {
public:
    AntiExportShadow() = default;
    AntiExportShadow(const AntiExportShadow&) = delete;
    AntiExportShadow& operator=(const AntiExportShadow&) = delete;

    [[nodiscard]] AntiExportResult evaluate(std::span<const SitePowerSource>, SitePowerWindow,
        AntiExportPolicy, ExportShadowContext, SiteControlAuthority) noexcept;

    // Only a trusted executor may resolve its exact ticket. An accepted command
    // or register readback alone is insufficient.
    [[nodiscard]] bool resolve_increase(std::uint64_t ticket, IncreaseOutcome,
        domain::DeviceSnapshot::TimePoint evidence_at, domain::DeviceSnapshot::TimePoint now) noexcept;

private:
    struct PendingIncrease {
        std::uint64_t ticket;
        domain::DeviceSnapshot::TimePoint issued_at;
    };

    SiteControlAuthority authority_;
    domain::DeviceSnapshot::TimePoint last_evaluation_{};
    std::optional<domain::DeviceSnapshot::TimePoint> pcc_through_;
    std::optional<PendingIncrease> pending_;
    std::uint64_t last_ticket_{};
    bool armed_{};
};

}  // namespace sbk::edge::control
