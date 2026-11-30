#include <sbk_edge/modbus/evn_registers.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <limits>

namespace sbk::edge::modbus {
namespace {

static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == sizeof(std::uint32_t));

bool inside(std::uint16_t address, std::size_t count, std::uint16_t start, std::size_t size) noexcept {
    if (count == 0 || address < start) { return false; }
    const auto offset = static_cast<std::size_t>(address - start);
    return offset < size && count <= size - offset;
}

std::array<std::uint16_t, 2> abcd(float value) noexcept {
    const auto word_pair = std::bit_cast<std::uint32_t>(std::isfinite(value) && value != 0.0F ? value : 0.0F);
    return {static_cast<std::uint16_t>(word_pair >> 16U), static_cast<std::uint16_t>(word_pair)};
}

std::array<std::uint16_t, 2> abcd(const northbound::EvnField& field) noexcept {
    return abcd(field.quality == domain::PointQuality::good ? field.value.value_or(0.0F) : 0.0F);
}
}  // namespace

std::string_view evn_profile_id(EvnProfile profile) noexcept {
    switch (profile) {
        case EvnProfile::legacy_v1: return "evn.legacy-v1";
        case EvnProfile::evn_2026_v1: return "evn.2026-v1";
    }
    return {};
}

EvnReadStatus read_evn_input_registers(EvnProfile profile, const northbound::EvnProjection& view,
    std::uint16_t address, std::span<std::uint16_t> words) noexcept {
    if (evn_profile_id(profile).empty()) { return EvnReadStatus::unknown_profile; }
    constexpr auto words_per_float = 2U;
    if (inside(address, words.size(), evn_telemetry_start, evn_telemetry_words)) {
        const auto begin = static_cast<std::size_t>(address - evn_telemetry_start);
        for (std::size_t i = 0; i < words.size(); ++i) {
            const auto offset = begin + i;
            words[i] = abcd(view.fields[offset / words_per_float])[offset % words_per_float];
        }
        return EvnReadStatus::ok;
    }
    if (profile != EvnProfile::evn_2026_v1 || !inside(address, words.size(), evn_2026_applied_start, words_per_float)) {
        return EvnReadStatus::illegal_address;
    }
    const auto encoded = abcd(view.limit_applied_kw);
    const auto begin = static_cast<std::size_t>(address - evn_2026_applied_start);
    for (std::size_t i = 0; i < words.size(); ++i) { words[i] = encoded[begin + i]; }
    return EvnReadStatus::ok;
}

EvnReadStatus read_evn_discrete_inputs(EvnProfile profile, const northbound::EvnProjection& view,
    std::uint16_t address, std::span<std::uint8_t> bits) noexcept {
    if (evn_profile_id(profile).empty()) { return EvnReadStatus::unknown_profile; }
    if (profile == EvnProfile::legacy_v1) { return EvnReadStatus::illegal_function; }
    const std::array<std::uint8_t, 2> encoded{view.enable_applied, view.device_status_fault};
    if (!inside(address, bits.size(), evn_2026_discrete_start, encoded.size())) { return EvnReadStatus::illegal_address; }
    const auto begin = static_cast<std::size_t>(address - evn_2026_discrete_start);
    for (std::size_t i = 0; i < bits.size(); ++i) { bits[i] = encoded[begin + i]; }
    return EvnReadStatus::ok;
}

EvnReadStatus read_evn_holding_registers(EvnProfile profile, EvnControlView control, std::uint16_t address,
    std::span<std::uint16_t> words) noexcept {
    constexpr std::uint16_t start = 13;
    constexpr std::size_t count = 8;
    if (evn_profile_id(profile).empty()) { return EvnReadStatus::unknown_profile; }
    if (!inside(address, words.size(), start, count)) { return EvnReadStatus::illegal_address; }
    const auto kw = abcd(northbound::evn_export_kw(control.stored_import_w));
    const auto percent = abcd(northbound::evn_export_percent(control.stored_import_w,
        control.controllable_capacity_w).value_or(0.0F));
    const auto first = profile == EvnProfile::evn_2026_v1 ? kw : percent;
    const auto second = profile == EvnProfile::evn_2026_v1 ? percent : kw;
    const std::array<std::uint16_t, count> all{first[0], first[1], second[0], second[1], 0, 0, 0, 0};
    const auto begin = static_cast<std::size_t>(address - start);
    for (std::size_t i = 0; i < words.size(); ++i) { words[i] = all[begin + i]; }
    return EvnReadStatus::ok;
}

EvnReadStatus read_evn_coils(EvnProfile profile, EvnControlView control, std::uint16_t address,
    std::span<std::uint8_t> bits) noexcept {
    constexpr std::uint16_t start = 11;
    if (evn_profile_id(profile).empty()) { return EvnReadStatus::unknown_profile; }
    if (!inside(address, bits.size(), start, 2)) { return EvnReadStatus::illegal_address; }
    for (std::size_t i = 0; i < bits.size(); ++i) {
        bits[i] = static_cast<std::uint8_t>(i == 0 && address == start && control.setpoint_enabled);
    }
    return EvnReadStatus::ok;
}

}  // namespace sbk::edge::modbus
