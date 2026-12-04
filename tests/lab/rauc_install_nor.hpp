#pragma once

#include "rauc_install_support.hpp"
#include "rauc_fallback_record.hpp"
#include "rauc_health_plan_record.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::rauc_install_nor {
namespace install = rauc_install_record;
namespace layout = rauc_install_support;
namespace effect = boot_effect_lab;
using effect::need;

enum class Phase { install, activation, health_preimage };

namespace detail {
inline std::string stable_digest(const effect::Map& state, std::string_view tail,
                                 const layout::SlotRoles& slots, Phase phase) {
    std::string stable;
    stable.reserve(SBK_LAB_ENV_BYTES - 4 + tail.size());
    for (const auto& [key, value] : state) {
        stable += key;
        stable += '=';
        stable += (key == slots.source().counter || (phase != Phase::install && key == slots.target().counter)) ? "0" : value;
        stable += '\0';
    }
    need(stable.size() < SBK_LAB_ENV_BYTES - 4, "install NOR canonical bound");
    stable.resize(SBK_LAB_ENV_BYTES - 4, '\0');
    stable.append(tail);
    return install::record::sha(stable);
}
} // namespace detail

inline install::NorStamp measure(std::string_view sector, const layout::SlotRoles& slots, Phase phase) {
    need(sector.size() == SBK_LAB_ERASE_BYTES && install::valid_slot(slots.running), "install NOR sector/layout");
    const auto state = effect::variables(sector);
    const auto order = phase == Phase::activation ? std::string(slots.target().name) + ' ' + slots.source().name :
                                    std::string(slots.source().name) + ' ' + slots.target().name;
    need(phase == Phase::health_preimage || state.at("BOOT_ORDER") == order, "install NOR primary scope");
    const auto attempts = [&](const char* key) {
        const auto& count = state.at(key);
        constexpr auto max_digit = static_cast<char>('0' + install::max_boot_attempts);
        need(count.size() == 1 && count.front() >= '0' && count.front() <= max_digit,
             "install NOR counter");
        return static_cast<std::uint32_t>(count.front() - '0');
    };
    const auto source = attempts(slots.source().counter), target = attempts(slots.target().counter);
    return {install::record::sha(sector), detail::stable_digest(state, sector.substr(SBK_LAB_ENV_BYTES), slots, phase), source, target};
}

// fw_setenv moves edited keys. U-Boot sorts keys on saveenv. CRC and zero
// padding are validated before canonical hashing. The raw hash includes all
// bytes. Recovery normalizes only the known consumed boot counter(s).
inline install::NorStamp stamp(std::string_view sector, const layout::SlotRoles& slots) {
    return measure(sector, slots, Phase::install);
}

inline install::NorStamp activation_stamp(std::string_view sector, const layout::SlotRoles& slots) {
    return measure(sector, slots, Phase::activation);
}

// A fallback may still carry the candidate-first boot order before health.
// Preserve that order in the hash; only bootloader consumption of counters
// is normalized. This stamp alone does not prove a completed health effect.
inline install::NorStamp health_preimage_stamp(std::string_view sector, const layout::SlotRoles& running) {
    return measure(sector, running, Phase::health_preimage);
}

// This verifies the exact NOR observation only. A native caller must separately
// verify the live boot, both images, health and reader floors before publication.
inline std::optional<rauc_fallback_record::Record> observe_fallback(
    const rauc_fallback_record::Evidence& evidence, std::string_view sector, std::string boot, install::Slot running) noexcept {
    try {
        const auto previous = rauc_last_good_record::decode(evidence.previous_good);
        const auto installed = install::decode_intent(evidence.previous_health.install_intent);
        if (!previous || !installed || !install::valid_slot(running) || running != installed->source ||
            previous->running != installed->target || sector.size() != SBK_LAB_ERASE_BYTES) { return {}; }
        const layout::SlotRoles original{previous->running};
        const auto before = health_preimage_stamp(sector, {running});
        auto restored = effect::variables(sector); // Includes CRC, layout and padding validation.
        if (restored.at("BOOT_ORDER") != std::string(original.source().name) + ' ' + original.target().name) { return {}; }
        restored.at(original.target().counter) = std::to_string(previous->nor.target_attempts);
        const auto stable = detail::stable_digest(restored, sector.substr(SBK_LAB_ENV_BYTES), original, Phase::install);
        return rauc_fallback_record::describe(evidence, std::move(boot), running, before, stable);
    } catch (...) { return {}; }
}

// Readback for a completed historical effect whose receipt/proof is pending.
// The failed planned slot and the other slot both consumed boot attempts. Do
// not mask arbitrary variables or pretend the currently running slot is healthy.
inline std::optional<install::NorStamp> historical_health_stamp(const rauc_health_plan_record::Plan& plan,
    std::string_view sector, std::string_view boot, install::Slot running) noexcept {
    try {
        namespace plans = rauc_health_plan_record;
        if (!plans::valid(plan) || !install::record::uuid(boot) || boot == plan.expected.boot ||
            !install::valid_slot(running) || running == plan.expected.running || sector.size() != SBK_LAB_ERASE_BYTES) { return {}; }
        const layout::SlotRoles planned{plan.expected.running};
        auto restored = effect::variables(sector);
        const auto actual = stamp(sector, planned);
        if (actual.source_attempts != 0 || actual.target_attempts >= plan.expected.nor.target_attempts ||
            restored.at("SBK_HEALTH_OP") != plan.expected.operation || restored.at("SBK_HEALTH_BOOT") != plan.expected.boot) { return {}; }
        restored.at(planned.target().counter) = std::to_string(plan.expected.nor.target_attempts);
        const auto stable = detail::stable_digest(restored, sector.substr(SBK_LAB_ENV_BYTES), planned, Phase::install);
        if (stable != plan.expected.nor.stable_sha256) { return {}; }
        return install::NorStamp{actual.sector_sha256, stable, actual.source_attempts, actual.target_attempts};
    } catch (...) { return {}; }
}

struct Proposal {
    install::NorStamp before, after;
    std::string after_sector;
};

inline Proposal verify_proposal(std::string_view current, std::string_view proposed_environment,
                                const layout::SlotRoles& slots) {
    const auto before = stamp(current, slots);
    need(before.source_attempts > 0 && before.target_attempts > 0 && proposed_environment.size() == SBK_LAB_ENV_BYTES,
         "install NOR proposal scope");
    auto expected = effect::variables(current);
    expected.at(slots.target().counter) = "0";
    need(effect::variables(proposed_environment) == expected, "install NOR proposal changed unrelated variables");
    std::string sector(current);
    sector.replace(0, SBK_LAB_ENV_BYTES, proposed_environment);
    const auto after = stamp(sector, slots);
    need(after.source_attempts == before.source_attempts && after.target_attempts == 0,
         "install NOR proposal counters");
    return {before, after, std::move(sector)};
}

}  // namespace sbk::edge::rauc_install_nor
