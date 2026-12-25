#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace sbk::edge::platform::linux {

inline constexpr std::size_t emmc_boot_sector_bytes = 512;
inline constexpr std::uint64_t emmc_boot_record_spacing = 64U * 1024U;
inline constexpr std::size_t emmc_boot_record_count = 4;
inline constexpr std::uint32_t emmc_boot_max_generation = 0x7fffffffU;

using EmmcBootSector = std::array<std::byte, emmc_boot_sector_bytes>;
using EmmcBootJournal = std::array<EmmcBootSector, emmc_boot_record_count>;

enum class EmmcBootSlot { a, b };
enum class EmmcBootRecordKind { stable, trial };

struct EmmcBootRecord {
    EmmcBootSlot slot{};
    std::uint32_t generation{};
    bool operator==(const EmmcBootRecord&) const = default;
};

struct EmmcBootState {
    EmmcBootRecord stable;
    std::size_t stable_record{};
    std::uint32_t remaining_trials{};
    bool operator==(const EmmcBootState&) const = default;
};

struct EmmcBootSelection {
    EmmcBootSlot slot{};
    bool trial{};
    bool operator==(const EmmcBootSelection&) const = default;
};

struct EmmcBootSectorChange {
    std::size_t index{};
    EmmcBootSector value{};
};

using EmmcTrialTickets = std::array<EmmcBootSectorChange, 2>;

[[nodiscard]] constexpr std::string_view emmc_boot_name(EmmcBootSlot slot) noexcept {
    return slot == EmmcBootSlot::a ? "A" : "B";
}
[[nodiscard]] constexpr EmmcBootSlot emmc_other_slot(EmmcBootSlot slot) noexcept {
    return slot == EmmcBootSlot::a ? EmmcBootSlot::b : EmmcBootSlot::a;
}

// The existing Horus U-Boot ABI places four independently CRC-protected
// 512-byte sectors in misc, beginning at the first 64 KiB boundary.
[[nodiscard]] std::optional<EmmcBootSector> encode_emmc_boot_record(EmmcBootRecordKind,
                                                                    EmmcBootRecord) noexcept;
[[nodiscard]] std::optional<EmmcBootRecord> decode_emmc_boot_record(EmmcBootRecordKind,
                                                                    const EmmcBootSector&) noexcept;
[[nodiscard]] std::optional<EmmcBootState> decode_emmc_boot_journal(const EmmcBootJournal&) noexcept;
[[nodiscard]] std::optional<EmmcBootSelection> parse_emmc_boot_selection(std::string_view) noexcept;
[[nodiscard]] bool emmc_boot_selection_matches(EmmcBootSelection, EmmcBootState) noexcept;

// Describe the exact sector changes for an authorized owner. These pure
// functions do not authorize a job or write its boot journal.
[[nodiscard]] std::optional<EmmcTrialTickets> plan_emmc_trial_arm(const EmmcBootJournal&,
    EmmcBootSelection, EmmcBootSlot target) noexcept;
[[nodiscard]] std::optional<EmmcBootSectorChange> plan_emmc_trial_confirm(const EmmcBootJournal&,
    EmmcBootSelection) noexcept;

} // namespace sbk::edge::platform::linux
