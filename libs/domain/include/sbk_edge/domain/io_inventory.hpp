#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>
#include <sbk_edge/domain/hardware.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::domain {

enum class IoPortKind : std::uint8_t {
    digital_input,
    digital_output,
    analog_input,
    can_port
};

enum class IoCapabilityStatus : std::uint8_t {
    available,
    unavailable,
    adapter_missing,
    protocol_mismatch
};

struct DigitalInputPort {
    std::string id;
    std::string device;
    std::uint32_t line{};
    std::string adapter;
    bool active_high{true};
    std::uint32_t debounce_ms{};
    bool required{};
};

struct DigitalOutputPort {
    std::string id;
    std::string device;
    std::uint32_t line{};
    std::string adapter;
    bool active_high{true};
    bool boot_state{false};
    bool safe_state{false};
    std::uint32_t timeout_ms{5000};
    bool required{};
};

struct AnalogInputPort {
    std::string id;
    std::string device;
    std::uint32_t channel{};
    std::string adapter;
    std::string unit;
    double min_value{};
    double max_value{};
    bool required{};
};

struct CanPort {
    std::string id;
    std::string interface_name;
    std::string adapter;
    std::uint32_t bitrate{};
    // Declaring a CAN transport does NOT imply BMS/CANopen protocol support unless matched by resolver.
    std::string protocol_profile;
    bool required{};
};

struct ExtendedHardwareInventory {
    HardwareInventory base;
    std::vector<DigitalInputPort> digital_inputs;
    std::vector<DigitalOutputPort> digital_outputs;
    std::vector<AnalogInputPort> analog_inputs;
    std::vector<CanPort> can_ports;
};

struct IoAdapterCapability {
    IoPortKind kind{IoPortKind::digital_input};
    std::string adapter;
    bool simulated{};
    // Only relevant for CAN ports: supported protocol profiles (e.g. "bms.can-v1").
    std::vector<std::string> supported_protocols;
};

struct IoResolvedEntry {
    IoPortKind kind{IoPortKind::digital_input};
    std::string id;
    std::string adapter;
    bool required{};
    bool simulated{};
    IoCapabilityStatus status{IoCapabilityStatus::unavailable};
    std::string protocol_profile;
    bool protocol_ready{};
    std::string reason;
};

struct IoResolutionReport {
    bool startup_blocked{};
    std::vector<IoResolvedEntry> entries;
};

// Fail-closed resolver: missing required adapter/resource or CAN protocol mismatch blocks startup.
// Production environments reject simulated/mock adapters.
[[nodiscard]] IoResolutionReport resolve_io_capabilities(const ExtendedHardwareInventory& inventory,
    std::span<const IoAdapterCapability> available_adapters);

// MKT-T03 runtime guards:
// 1. Digital Input debouncer with explicit polarity (monotonic clock).
class DigitalInputDebouncer final {
public:
    explicit DigitalInputDebouncer(const DigitalInputPort& port);

    [[nodiscard]] bool observe(bool raw_electrical_high, std::chrono::steady_clock::time_point now) noexcept;
    [[nodiscard]] std::optional<bool> stable_logical_state() const noexcept { return stable_logical_; }

private:
    bool active_high_{true};
    std::chrono::milliseconds debounce_{0};
    std::optional<bool> stable_logical_;
    std::optional<bool> candidate_logical_;
    std::optional<std::chrono::steady_clock::time_point> candidate_since_;
};

// 2. Analog Input range/quality evaluator (out-of-range or NaN/Inf -> invalid_value, never clamped to 0 GOOD).
struct AnalogEvaluation {
    PointQuality quality{PointQuality::invalid_value};
    std::optional<double> value;
};

[[nodiscard]] AnalogEvaluation evaluate_analog_input(const AnalogInputPort& port, double raw_value) noexcept;

// 3. Digital Output controller enforcing polarity, boot_state, lease timeout, and safe_state fallback.
struct DigitalOutputState {
    bool logical_active{};
    bool electrical_high{};
    bool in_safe_state{};
};

class DigitalOutputController final {
public:
    explicit DigitalOutputController(const DigitalOutputPort& port);

    [[nodiscard]] DigitalOutputState state() const noexcept;
    [[nodiscard]] DigitalOutputState set_logical(bool active, bool owner_alive,
        std::chrono::steady_clock::time_point now) noexcept;
    [[nodiscard]] DigitalOutputState check_timeout(bool owner_alive,
        std::chrono::steady_clock::time_point now) noexcept;

private:
    bool active_high_{true};
    bool safe_state_{false};
    std::chrono::milliseconds timeout_{5000};
    bool logical_active_{false};
    bool in_safe_state_{false};
    std::optional<std::chrono::steady_clock::time_point> lease_expires_at_;
};

[[nodiscard]] std::string_view to_string(IoPortKind) noexcept;
[[nodiscard]] std::string_view to_string(IoCapabilityStatus) noexcept;

}  // namespace sbk::edge::domain
