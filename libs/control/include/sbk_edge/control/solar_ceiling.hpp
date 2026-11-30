#pragma once

#include <sbk_edge/control/site_power.hpp>

namespace sbk::edge::control {

struct SolarCeilingPolicy {
    std::uint32_t busbar_threshold_w{};
    std::uint32_t pv_nameplate_w{};
    std::uint32_t release_step_w{};
    std::uint32_t settle_tolerance_w{};
    std::uint8_t release_band_percent{90};
};

struct SolarCeilingDemand {
    std::uint32_t controllable_request_w{};
    std::uint32_t uncontrolled_reserve_w{};
    std::int32_t pcc_offset_w{};
};

enum class SolarCeilingReason {
    unavailable, rearming, repeated_sample, normal, cut, waiting_for_effect, hysteresis, released
};

struct SolarCeilingResult {
    SolarCeilingReason reason{SolarCeilingReason::unavailable};
    std::optional<std::uint64_t> busbar_flow_w;
    std::optional<std::uint32_t> pv_cap_w;
    std::optional<std::uint32_t> controllable_pv_budget_w;
    bool reserve_exceeds_cap{};
};

class SolarCeilingShadow final {
public:
    SolarCeilingShadow() = default;
    SolarCeilingShadow(const SolarCeilingShadow&) = delete;
    SolarCeilingShadow& operator=(const SolarCeilingShadow&) = delete;

    // site must be the result of aggregate_site_power on this window and scope.
    [[nodiscard]] SolarCeilingResult evaluate(const SitePowerAggregate& site, SitePowerWindow,
        SolarCeilingPolicy, SolarCeilingDemand, ExportShadowContext, SiteControlAuthority) noexcept;

private:
    SiteControlAuthority authority_;
    domain::DeviceSnapshot::TimePoint last_evaluation_{};
    std::optional<domain::DeviceSnapshot::TimePoint> resume_after_;
    std::optional<PowerSampleRange> pcc_through_, branch_through_;
    std::optional<domain::DeviceSnapshot::TimePoint> cut_pv_through_;
    std::optional<std::uint32_t> cap_;
};

}  // namespace sbk::edge::control
