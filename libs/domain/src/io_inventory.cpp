#include <sbk_edge/domain/io_inventory.hpp>

#include <algorithm>
#include <cmath>

namespace sbk::edge::domain {
namespace {

const IoAdapterCapability* find_adapter(std::span<const IoAdapterCapability> adapters, IoPortKind kind,
    std::string_view name, Environment env) noexcept {
    for (const auto& cap : adapters) {
        if (cap.kind != kind || cap.adapter != name) { continue; }
        // Never allow silent fallback to simulated/mock adapter in production.
        if (cap.simulated && env == Environment::production) { continue; }
        return &cap;
    }
    return nullptr;
}

}  // namespace

IoResolutionReport resolve_io_capabilities(const ExtendedHardwareInventory& inventory,
    std::span<const IoAdapterCapability> available_adapters) {
    IoResolutionReport report;
    const auto env = inventory.base.environment;

    auto resolve_basic = [&](IoPortKind kind, const std::string& id, const std::string& adapter, bool required) {
        IoResolvedEntry entry{kind, id, adapter, required, false, IoCapabilityStatus::adapter_missing, "", false, ""};
        const auto* cap = find_adapter(available_adapters, kind, adapter, env);
        if (!cap) {
            entry.status = IoCapabilityStatus::adapter_missing;
            entry.reason = env == Environment::production ? "adapter_unavailable_in_production" : "adapter_not_registered";
            if (required) { report.startup_blocked = true; }
        } else {
            entry.simulated = cap->simulated;
            entry.status = IoCapabilityStatus::available;
            entry.reason = cap->simulated ? "simulated_adapter_ready" : "driver_adapter_ready";
        }
        report.entries.push_back(std::move(entry));
    };

    for (const auto& di : inventory.digital_inputs) {
        resolve_basic(IoPortKind::digital_input, di.id, di.adapter, di.required);
    }
    for (const auto& dout : inventory.digital_outputs) {
        resolve_basic(IoPortKind::digital_output, dout.id, dout.adapter, dout.required);
    }
    for (const auto& ai : inventory.analog_inputs) {
        resolve_basic(IoPortKind::analog_input, ai.id, ai.adapter, ai.required);
    }
    for (const auto& can : inventory.can_ports) {
        IoResolvedEntry entry{IoPortKind::can_port, can.id, can.adapter, can.required, false,
            IoCapabilityStatus::adapter_missing, can.protocol_profile, false, ""};
        const auto* cap = find_adapter(available_adapters, IoPortKind::can_port, can.adapter, env);
        if (!cap) {
            entry.status = IoCapabilityStatus::adapter_missing;
            entry.reason = env == Environment::production ? "can_adapter_unavailable_in_production" : "can_adapter_not_registered";
            if (can.required) { report.startup_blocked = true; }
        } else {
            entry.simulated = cap->simulated;
            if (can.protocol_profile == "none") {
                entry.status = IoCapabilityStatus::available;
                entry.protocol_ready = false;
                entry.reason = "transport_only_no_protocol_bound";
            } else if (std::ranges::find(cap->supported_protocols, can.protocol_profile) != cap->supported_protocols.end()) {
                entry.status = IoCapabilityStatus::available;
                entry.protocol_ready = true;
                entry.reason = "can_transport_and_protocol_ready";
            } else {
                entry.status = IoCapabilityStatus::protocol_mismatch;
                entry.protocol_ready = false;
                entry.reason = "can_protocol_not_supported_by_adapter";
                if (can.required) { report.startup_blocked = true; }
            }
        }
        report.entries.push_back(std::move(entry));
    }

    return report;
}

DigitalInputDebouncer::DigitalInputDebouncer(const DigitalInputPort& port)
    : active_high_(port.active_high), debounce_(std::chrono::milliseconds{port.debounce_ms}) {}

bool DigitalInputDebouncer::observe(bool raw_electrical_high, std::chrono::steady_clock::time_point now) noexcept {
    const bool logical = active_high_ ? raw_electrical_high : !raw_electrical_high;
    if (!stable_logical_) {
        if (debounce_.count() == 0) {
            stable_logical_ = logical;
            candidate_logical_.reset();
            candidate_since_.reset();
            return true;
        }
        if (!candidate_logical_ || *candidate_logical_ != logical) {
            candidate_logical_ = logical;
            candidate_since_ = now;
            return false;
        }
        if (now >= *candidate_since_ && (now - *candidate_since_) >= debounce_) {
            stable_logical_ = logical;
            candidate_logical_.reset();
            candidate_since_.reset();
            return true;
        }
        return false;
    }

    if (logical == *stable_logical_) {
        candidate_logical_.reset();
        candidate_since_.reset();
        return false;
    }
    if (debounce_.count() == 0) {
        stable_logical_ = logical;
        return true;
    }
    if (!candidate_logical_ || *candidate_logical_ != logical) {
        candidate_logical_ = logical;
        candidate_since_ = now;
        return false;
    }
    if (now >= *candidate_since_ && (now - *candidate_since_) >= debounce_) {
        stable_logical_ = logical;
        candidate_logical_.reset();
        candidate_since_.reset();
        return true;
    }
    return false;
}

AnalogEvaluation evaluate_analog_input(const AnalogInputPort& port, double raw_value) noexcept {
    if (!std::isfinite(raw_value) || !std::isfinite(port.min_value) || !std::isfinite(port.max_value) ||
        port.min_value >= port.max_value) {
        return {PointQuality::invalid_value, std::nullopt};
    }
    if (raw_value < port.min_value || raw_value > port.max_value) {
        return {PointQuality::invalid_value, std::nullopt};
    }
    return {PointQuality::good, raw_value == 0.0 ? 0.0 : raw_value};
}

DigitalOutputController::DigitalOutputController(const DigitalOutputPort& port)
    : active_high_(port.active_high),
      safe_state_(port.safe_state),
      timeout_(std::chrono::milliseconds{port.timeout_ms}),
      logical_active_(port.boot_state),
      in_safe_state_(port.boot_state == port.safe_state) {}

DigitalOutputState DigitalOutputController::state() const noexcept {
    const bool electrical = active_high_ ? logical_active_ : !logical_active_;
    return {logical_active_, electrical, in_safe_state_};
}

DigitalOutputState DigitalOutputController::set_logical(bool active, bool owner_alive,
    std::chrono::steady_clock::time_point now) noexcept {
    if (!owner_alive) {
        logical_active_ = safe_state_;
        in_safe_state_ = true;
        lease_expires_at_.reset();
        return state();
    }
    logical_active_ = active;
    in_safe_state_ = false;
    lease_expires_at_ = now + timeout_;
    return state();
}

DigitalOutputState DigitalOutputController::check_timeout(bool owner_alive,
    std::chrono::steady_clock::time_point now) noexcept {
    if (!owner_alive || (lease_expires_at_ && now >= *lease_expires_at_)) {
        logical_active_ = safe_state_;
        in_safe_state_ = true;
        lease_expires_at_.reset();
    }
    return state();
}

std::string_view to_string(IoPortKind kind) noexcept {
    switch (kind) {
        case IoPortKind::digital_input: return "digital_input";
        case IoPortKind::digital_output: return "digital_output";
        case IoPortKind::analog_input: return "analog_input";
        case IoPortKind::can_port: return "can_port";
    }
    return "digital_input";
}

std::string_view to_string(IoCapabilityStatus status) noexcept {
    switch (status) {
        case IoCapabilityStatus::available: return "available";
        case IoCapabilityStatus::unavailable: return "unavailable";
        case IoCapabilityStatus::adapter_missing: return "adapter_missing";
        case IoCapabilityStatus::protocol_mismatch: return "protocol_mismatch";
    }
    return "unavailable";
}

}  // namespace sbk::edge::domain
