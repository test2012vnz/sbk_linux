#pragma once

#include <sbk_edge/control/site_policy_owner.hpp>

#include <cstdint>
#include <optional>
#include <span>

namespace sbk::edge::modbus {

inline constexpr std::uint16_t solarbk_target_holding_address = 16;
inline constexpr std::uint16_t solarbk_generator_holding_address = 20;
inline constexpr std::uint32_t solarbk_max_wire_power_w = 1'000'000'000U;

struct SolarBkControlView {
    const control::SitePowerPolicy& policy;
    bool packed_targets{};
    bool split_targets{};
    bool pv_present{};
    bool pcs_present{};
    bool generator_tripped{};
};

enum class SolarBkWriteStatus { ok, illegal_address, illegal_value, unavailable };

struct SolarBkPreparedWrite {
    SolarBkWriteStatus status;
    std::optional<control::SitePolicyChange> change;
};

[[nodiscard]] bool read_solarbk_holding_registers(SolarBkControlView, std::uint16_t address,
    std::span<std::uint16_t> words) noexcept;
[[nodiscard]] SolarBkPreparedWrite decode_solarbk_holding_write(SolarBkControlView, std::uint16_t address,
    std::span<const std::uint16_t> words) noexcept;

}  // namespace sbk::edge::modbus
