#pragma once

#include <sbk_edge/control/site_power.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace sbk::edge::control {

inline constexpr std::size_t max_reactive_pq_devices = 60;

// Sign convention (explicit across all MX04 APIs):
// - PCC active power (W): + = import from grid, - = export to grid.
// - PCC reactive power (var): + = inductive reactive import from grid, - = capacitive reactive export.
// - Controllable inverter/PCS active power (W): + = generation/discharge, - = charge/consumption.
// - Controllable inverter/PCS reactive power (var): + = inductive injection into bus (reduces PCC Q import),
//   - = capacitive absorption from bus (increases PCC Q import).

enum class ReactiveControlMode : std::uint8_t {
    fixed_q_var,
    pcc_q_target_var,
    pcc_pf_target
};

enum class PqPriority : std::uint8_t {
    p_priority,
    q_priority
};

enum class ReactiveFallbackPolicy : std::uint8_t {
    hold_last_target,
    fallback_zero_var
};

enum class ReactiveControlReason : std::uint8_t {
    invalid_policy,
    authority_mismatch,
    owner_unavailable,
    input_unavailable,
    pcc_stale,
    sample_skew,
    repeated_sample,
    rearming,
    pending_effect,
    low_active_power_for_pf,
    deadband,
    no_controllable_capacity,
    rate_limited,
    applied_within_capability,
    applied_saturated
};

enum class ReactiveCommandStage : std::uint8_t {
    accepted,
    readback_only,
    effect_observed,
    definitively_not_applied
};

struct ReactiveDeviceCapability {
    std::uint32_t device_id{};
    // Rated apparent power S_max in VA (> 0).
    double s_max_va{};
    // Rated active power ceiling in W (0 <= p_max_w <= s_max_va).
    double p_max_w{};
    // Max inductive reactive injection in var (0 <= q_max_var <= s_max_va).
    double q_max_var{};
    // Max capacitive reactive absorption in var (-s_max_va <= q_min_var <= 0).
    double q_min_var{};
    // Optional minimum power factor cone in (0, 1]; 0.0 disables PF cone restriction (STATCOM-capable).
    double min_pf_ratio{0.0};
    // Quantization step in var (> 0, e.g. 100 var).
    double q_step_var{100.0};
    bool controllable{true};
};

struct ReactiveDeviceSource {
    domain::DeviceSnapshotBinding expected;
    ReactiveDeviceCapability capability;
    domain::PointKey active_power_point{domain::PointId::active_power_total, 0};
    domain::PointKey reactive_power_point{domain::PointId::reactive_power_total, 0};
    PowerPolarity active_polarity{PowerPolarity::as_reported};
    PowerPolarity reactive_polarity{PowerPolarity::as_reported};
    const domain::DeviceSnapshot* snapshot{};
};

struct ReactivePccSource {
    domain::DeviceSnapshotBinding expected;
    domain::PointKey active_power_point{domain::PointId::active_power_total, 0};
    domain::PointKey reactive_power_point{domain::PointId::reactive_power_total, 0};
    PowerPolarity active_polarity{PowerPolarity::as_reported};
    PowerPolarity reactive_polarity{PowerPolarity::as_reported};
    const domain::DeviceSnapshot* snapshot{};
};

struct ReactivePqPolicy {
    ReactiveControlMode mode{ReactiveControlMode::pcc_q_target_var};
    PqPriority priority{PqPriority::p_priority};
    ReactiveFallbackPolicy fallback{ReactiveFallbackPolicy::fallback_zero_var};
    // Used in fixed_q_var (site inverter target) or pcc_q_target_var (desired PCC Q import).
    double target_q_var{0.0};
    // Used in pcc_pf_target: magnitude in (0, 1], plus inductive (true) vs capacitive (false) sign.
    double target_pf_ratio{0.98};
    bool target_pf_inductive{true};
    // Guard against PF division instability when |P_pcc| is small.
    double min_pcc_active_power_for_pf_w{5'000.0};
    // Deadband around PCC Q target in var (>= 0).
    double deadband_var{500.0};
    // Ramp and step limits for site Q target changes (monotonic clock).
    double max_q_ramp_var_per_second{20'000.0};
    double max_q_step_var{25'000.0};
};

struct ReactiveDeviceProposal {
    std::uint32_t device_id{};
    bool eligible{};
    double current_p_w{};
    double current_q_var{};
    double q_min_available_var{};
    double q_max_available_var{};
    double proposed_q_var{};
    // Resulting active power ceiling from S_max^2 >= P^2 + Q^2 (critical in q_priority mode).
    double resulting_p_ceiling_w{};
};

struct ReactivePqResult {
    ReactiveControlReason reason{ReactiveControlReason::input_unavailable};
    bool saturated{};
    bool fallback_active{};
    std::optional<double> observed_pcc_p_w;
    std::optional<double> observed_pcc_q_var;
    std::optional<double> observed_pcc_pf_ratio;
    std::optional<double> desired_site_q_var;
    std::optional<double> proposed_site_q_var;
    double unallocated_q_var{};
    std::optional<std::uint64_t> command_ticket;
    std::vector<ReactiveDeviceProposal> devices;
};

// Pure capability helper: computes available [q_lo, q_hi] and P ceiling under S^2 >= P^2 + Q^2.
struct DevicePqEnvelope {
    bool valid{};
    double q_min_available_var{};
    double q_max_available_var{};
    double p_ceiling_w{};
};

[[nodiscard]] DevicePqEnvelope compute_device_pq_envelope(const ReactiveDeviceCapability& capability,
    double active_power_w, PqPriority priority, double assigned_q_var = 0.0) noexcept;

// Sequential Runtime shadow controller for PCC Q/PF and P/Q coordination.
class ReactivePqShadow final {
public:
    ReactivePqShadow() = default;
    ReactivePqShadow(const ReactivePqShadow&) = delete;
    ReactivePqShadow& operator=(const ReactivePqShadow&) = delete;

    [[nodiscard]] ReactivePqResult evaluate(const ReactivePccSource& pcc,
        std::span<const ReactiveDeviceSource> devices, SitePowerWindow window,
        ReactivePqPolicy policy, ExportShadowContext context, SiteControlAuthority authority);

    // Only effect_observed or definitively_not_applied clears the pending gate.
    // accepted and readback_only are recorded as telemetry without unlocking the next step.
    [[nodiscard]] bool resolve_command(std::uint64_t ticket, ReactiveCommandStage stage,
        domain::DeviceSnapshot::TimePoint evidence_at, domain::DeviceSnapshot::TimePoint now) noexcept;

    [[nodiscard]] std::optional<ReactiveCommandStage> pending_stage() const noexcept;

private:
    struct PendingCommand {
        std::uint64_t ticket{};
        domain::DeviceSnapshot::TimePoint issued_at{};
        double target_q_var{};
        ReactiveCommandStage last_stage{ReactiveCommandStage::accepted};
    };

    SiteControlAuthority authority_;
    domain::DeviceSnapshot::TimePoint last_evaluation_{};
    std::optional<domain::DeviceSnapshot::TimePoint> pcc_through_;
    std::optional<domain::DeviceSnapshot::TimePoint> resume_after_;
    std::optional<PendingCommand> pending_;
    double last_site_q_target_var_{0.0};
    std::uint64_t last_ticket_{};
    bool armed_{};
};

[[nodiscard]] std::string_view to_string(ReactiveControlReason) noexcept;

}  // namespace sbk::edge::control
