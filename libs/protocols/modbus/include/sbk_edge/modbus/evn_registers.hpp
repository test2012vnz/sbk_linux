#pragma once

#include <sbk_edge/northbound/evn_telemetry.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace sbk::edge::modbus {

enum class EvnProfile { legacy_v1, evn_2026_v1 };
enum class EvnReadStatus { ok, illegal_function, illegal_address, unknown_profile };

inline constexpr std::uint16_t evn_telemetry_start = 1;
inline constexpr auto evn_telemetry_words = 2 * northbound::evn_metric_count;
inline constexpr std::uint16_t evn_2026_applied_start = 501;
inline constexpr std::uint16_t evn_2026_discrete_start = 101;

struct EvnControlView {
    std::int32_t stored_import_w{};
    bool setpoint_enabled{};
    std::optional<std::uint64_t> controllable_capacity_w;
};

[[nodiscard]] std::string_view evn_profile_id(EvnProfile) noexcept;

// Read the exact requested PDU window. Errors leave the destination unchanged.
[[nodiscard]] EvnReadStatus read_evn_input_registers(EvnProfile, const northbound::EvnProjection&,
    std::uint16_t address, std::span<std::uint16_t> words) noexcept;
[[nodiscard]] EvnReadStatus read_evn_discrete_inputs(EvnProfile, const northbound::EvnProjection&,
    std::uint16_t address, std::span<std::uint8_t> bits) noexcept;
[[nodiscard]] EvnReadStatus read_evn_holding_registers(EvnProfile, EvnControlView, std::uint16_t address,
    std::span<std::uint16_t> words) noexcept;
[[nodiscard]] EvnReadStatus read_evn_coils(EvnProfile, EvnControlView, std::uint16_t address,
    std::span<std::uint8_t> bits) noexcept;

}  // namespace sbk::edge::modbus
