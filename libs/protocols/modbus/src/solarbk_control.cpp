#include <sbk_edge/modbus/solarbk_control.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>

namespace sbk::edge::modbus {
namespace {

using Mode = control::SitePolicyMode;
using Action = control::SitePolicyAction;
using Status = SolarBkWriteStatus;
constexpr std::uint16_t mode_holding = 2;
constexpr std::uint16_t fixed_holding = 3;
constexpr std::uint16_t percent_holding = 5;
constexpr std::uint16_t pcs_holding = solarbk_target_holding_address + 2;

std::uint16_t mode_word(Mode mode) noexcept {
    switch (mode) {
        case Mode::no_limit: return 0;
        case Mode::fixed_watts:
        case Mode::percent: return 1;
        case Mode::export_limit: return 2;
        case Mode::external_slave: return 3;
        case Mode::evn_export_limit: return 4;
    }
    return 0;
}

std::uint32_t u32(std::span<const std::uint16_t> words, std::size_t at) noexcept {
    return words[at] | (static_cast<std::uint32_t>(words[at + 1]) << 16U);
}

std::uint16_t low_word(std::uint32_t value) noexcept { return static_cast<std::uint16_t>(value); }
std::uint16_t high_word(std::uint32_t value) noexcept { return low_word(value >> 16U); }

SolarBkPreparedWrite success(SolarBkControlView view, Action action, std::uint32_t value = 0, std::int32_t pcs_w = 0) noexcept {
    return {Status::ok, control::SitePolicyChange{view.policy.grid.revision, action, value, pcs_w}};
}

SolarBkPreparedWrite fixed(SolarBkControlView view, Action action, std::uint32_t watts) noexcept {
    if (watts > solarbk_max_wire_power_w) { return {Status::illegal_value, {}}; }
    return success(view, action, watts);
}

SolarBkPreparedWrite mode_change(SolarBkControlView view, std::uint16_t mode, std::uint32_t pv_w, std::uint16_t percent,
    bool use_percent) noexcept {
    switch (mode) {
        case 0: return success(view, Action::no_limit);
        case 1:
            if (use_percent && percent <= 100) { return success(view, Action::percent, static_cast<std::uint32_t>(percent) * 1000U); }
            return fixed(view, Action::fixed_watts, pv_w);
        case 2:
        case 4: {
            const auto exported_w = std::max<std::int64_t>(0, -static_cast<std::int64_t>(view.policy.grid.stored_import_w));
            return fixed(view, Action::export_limit, static_cast<std::uint32_t>(exported_w));
        }
        case 3: return success(view, Action::external_slave);
        default: return {Status::illegal_value, {}};
    }
}

SolarBkPreparedWrite external_change(SolarBkControlView view, std::uint16_t address,
    std::span<const std::uint16_t> words) noexcept {
    const bool pair = address == solarbk_target_holding_address && words.size() == 4;
    const bool split = (address == solarbk_target_holding_address || address == pcs_holding) && words.size() == 2;
    if (!view.packed_targets || (!pair && !(split && view.split_targets))) { return {Status::illegal_address, {}}; }
    if (view.policy.mode != Mode::external_slave) { return {Status::unavailable, {}}; }
    const auto pv_w = address == solarbk_target_holding_address ? u32(words, 0) : 0U;
    const auto pcs_w = pair ? std::bit_cast<std::int32_t>(u32(words, 2)) :
        address == pcs_holding ? std::bit_cast<std::int32_t>(u32(words, 0)) : 0;
    constexpr auto max_signed_w = static_cast<std::int32_t>(solarbk_max_wire_power_w);
    if (pv_w > solarbk_max_wire_power_w || pcs_w < -max_signed_w || pcs_w > max_signed_w ||
        (pv_w != 0 && !view.pv_present) || (pcs_w != 0 && !view.pcs_present)) {
        return {Status::illegal_value, {}};
    }
    const auto action = pair ? Action::external_pair : address == pcs_holding ? Action::external_pcs : Action::external_pv;
    return success(view, action, pv_w, pcs_w);
}

}  // namespace

bool read_solarbk_holding_registers(SolarBkControlView view, std::uint16_t address,
    std::span<std::uint16_t> words) noexcept {
    if (words.empty()) { return false; }
    const auto& policy = view.policy;
    const auto effective = policy.mode == Mode::external_slave && policy.external;
    const auto pv_w = effective ? policy.external->pv_ceiling_w.value_or(view.pv_present ? solarbk_max_wire_power_w : 0) : 0U;
    constexpr std::uint16_t core_size = 7;
    if (address < core_size && words.size() <= static_cast<std::size_t>(core_size - address)) {
        const bool off = policy.mode == Mode::fixed_watts && policy.fixed_pv_w == 0;
        const auto mode_target = policy.mode == Mode::external_slave ? pv_w : policy.fixed_pv_w;
        const std::array<std::uint16_t, core_size> core{static_cast<std::uint16_t>(!off), static_cast<std::uint16_t>(off),
            mode_word(policy.mode), low_word(mode_target), high_word(mode_target),
            static_cast<std::uint16_t>(std::min(100U, policy.pv_percent_milli / 1000U)), 0};
        std::ranges::copy(std::span(core).subspan(address, words.size()), words.begin());
        return true;
    }
    if (view.packed_targets && address >= solarbk_target_holding_address && address < solarbk_generator_holding_address &&
        words.size() <= static_cast<std::size_t>(solarbk_generator_holding_address - address)) {
        const auto pcs_w = static_cast<std::uint32_t>(effective ? policy.external->pcs_target_w.value_or(0) : 0);
        const std::array targets{low_word(pv_w), high_word(pv_w), low_word(pcs_w), high_word(pcs_w)};
        std::ranges::copy(std::span(targets).subspan(address - solarbk_target_holding_address, words.size()), words.begin());
        return true;
    }
    if (address == solarbk_generator_holding_address && words.size() == 1) {
        words.front() = static_cast<std::uint16_t>(view.generator_tripped);
        return true;
    }
    return false;
}

SolarBkPreparedWrite decode_solarbk_holding_write(SolarBkControlView view, std::uint16_t address,
    std::span<const std::uint16_t> words) noexcept {
    if (words.empty()) { return {Status::illegal_value, {}}; }
    const auto& policy = view.policy;
    if (address <= 1 && words.size() == 1) {
        if (words.front() != 1) { return {Status::illegal_value, {}}; }
        return success(view, address == 0 ? Action::no_limit : Action::fixed_watts);
    }
    if (address == mode_holding && words.size() == 1) {
        return mode_change(view, words.front(), policy.fixed_pv_w,
            static_cast<std::uint16_t>(std::min(100U, policy.pv_percent_milli / 1000U)), policy.mode == Mode::percent);
    }
    if (address == mode_holding && words.size() == 4) {
        const auto pv_w = u32(words, 1);
        return mode_change(view, words.front(), pv_w, words[3], pv_w == 0);
    }
    if (address == fixed_holding && words.size() == 2) {
        if (policy.external && policy.external->pcs_target_w) { return {Status::unavailable, {}}; }
        const auto action = policy.mode == Mode::external_slave ? Action::external_legacy_pv : Action::fixed_watts;
        return fixed(view, action, u32(words, 0));
    }
    if (address == percent_holding && words.size() == 1) {
        if (words.front() > 100) { return {Status::illegal_value, {}}; }
        return success(view, Action::percent, static_cast<std::uint32_t>(words.front()) * 1000U);
    }
    return external_change(view, address, words);
}

}  // namespace sbk::edge::modbus
