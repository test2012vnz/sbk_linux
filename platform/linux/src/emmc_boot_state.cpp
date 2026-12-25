#include <sbk_edge/platform/linux/emmc_boot_state.hpp>

#include <algorithm>
#include <charconv>
#include <span>

namespace sbk::edge::platform::linux {
namespace {
constexpr std::size_t crc_bytes = 4;
constexpr std::string_view slot_prefix = "sbk_slot=";
constexpr std::string_view sequence_prefix = "sbk_seq=";
constexpr std::string_view kind_prefix = "sbk_kind=";

constexpr std::string_view kind_name(EmmcBootRecordKind kind) noexcept {
    return kind == EmmcBootRecordKind::stable ? "stable" : "trial";
}

std::uint32_t crc32(std::span<const std::byte> bytes) noexcept {
    std::uint32_t value = 0xffffffffU;
    for (const auto byte : bytes) {
        value ^= std::to_integer<std::uint32_t>(byte);
        for (unsigned bit = 0; bit < 8; ++bit) {
            value = (value >> 1U) ^ (0xedb88320U & (0U - (value & 1U)));
        }
    }
    return ~value;
}

std::optional<EmmcBootSlot> parse_slot(std::string_view text) noexcept {
    if (text == "A") { return EmmcBootSlot::a; }
    if (text == "B") { return EmmcBootSlot::b; }
    return {};
}

bool consume(std::string_view& text, std::string_view prefix) noexcept {
    if (!text.starts_with(prefix)) { return false; }
    text.remove_prefix(prefix.size());
    return true;
}

std::optional<std::string_view> entry(std::string_view& text) noexcept {
    const auto end = text.find('\0');
    if (end == text.npos) { return {}; }
    const auto item = text.substr(0, end);
    text.remove_prefix(end + 1);
    return item;
}
} // namespace

std::optional<EmmcBootSector> encode_emmc_boot_record(EmmcBootRecordKind kind, EmmcBootRecord record) noexcept {
    if (record.generation == 0 || record.generation > emmc_boot_max_generation) { return {}; }
    EmmcBootSector sector{};
    auto* cursor = reinterpret_cast<char*>(sector.data() + crc_bytes);
    const auto append = [&cursor](std::string_view value) {
        std::copy(value.begin(), value.end(), cursor);
        cursor += value.size();
    };
    append(kind_prefix);
    append(kind_name(kind));
    ++cursor;
    append(slot_prefix);
    append(emmc_boot_name(record.slot));
    ++cursor;
    append(sequence_prefix);
    const auto end = reinterpret_cast<char*>(sector.data() + sector.size() - 2);
    if (std::to_chars(cursor, end, record.generation).ec != std::errc{}) { return {}; }
    const auto crc = crc32(std::span<const std::byte>(sector).subspan(crc_bytes));
    for (unsigned index = 0; index < crc_bytes; ++index) {
        sector[index] = static_cast<std::byte>((crc >> (8U * index)) & 0xffU);
    }
    return sector;
}

std::optional<EmmcBootRecord> decode_emmc_boot_record(EmmcBootRecordKind kind,
                                                       const EmmcBootSector& sector) noexcept {
    std::string_view remaining(reinterpret_cast<const char*>(sector.data() + crc_bytes), sector.size() - crc_bytes);
    auto first = entry(remaining);
    auto second = entry(remaining);
    auto third = entry(remaining);
    if (!first || !second || !third || !consume(*first, kind_prefix) || *first != kind_name(kind) ||
        !consume(*second, slot_prefix) || !consume(*third, sequence_prefix)) { return {}; }
    const auto slot = parse_slot(*second);
    std::uint32_t sequence{};
    const auto parsed = std::from_chars(third->data(), third->data() + third->size(), sequence);
    if (!slot || parsed.ec != std::errc{} || parsed.ptr != third->data() + third->size()) { return {}; }
    const EmmcBootRecord record{*slot, sequence};
    const auto expected = encode_emmc_boot_record(kind, record);
    if (expected != sector) { return {}; }
    return record;
}

std::optional<EmmcBootState> decode_emmc_boot_journal(const EmmcBootJournal& journal) noexcept {
    const auto first = decode_emmc_boot_record(EmmcBootRecordKind::stable, journal[0]);
    const auto second = decode_emmc_boot_record(EmmcBootRecordKind::stable, journal[1]);
    if (!first && !second) { return {}; }
    if (first && second && first->generation == second->generation && first->slot != second->slot) { return {}; }
    const bool use_second = second && (!first || second->generation > first->generation);
    EmmcBootState state{use_second ? *second : *first, use_second ? 1U : 0U, 0};
    for (std::size_t index = 2; index < journal.size(); ++index) {
        const auto ticket = decode_emmc_boot_record(EmmcBootRecordKind::trial, journal[index]);
        if (ticket && ticket->generation == state.stable.generation && ticket->slot != state.stable.slot) {
            ++state.remaining_trials;
        }
    }
    return state;
}

std::optional<EmmcBootSelection> parse_emmc_boot_selection(std::string_view cmdline) noexcept {
    if (cmdline.size() > 8192 || cmdline.find('\0') != cmdline.npos) { return {}; }
    std::optional<EmmcBootSlot> slot;
    std::optional<bool> trial;
    constexpr std::string_view whitespace = " \t\r\n";
    while (true) {
        const auto first = cmdline.find_first_not_of(whitespace);
        if (first == cmdline.npos) { break; }
        cmdline.remove_prefix(first);
        const auto last = cmdline.find_first_of(whitespace);
        auto token = cmdline.substr(0, last);
        if (consume(token, "sbk.slot=")) {
            if (slot || !(slot = parse_slot(token))) { return {}; }
        } else if (consume(token, "sbk.trial=")) {
            if (trial || (token != "0" && token != "1")) { return {}; }
            trial = token == "1";
        }
        cmdline = last == cmdline.npos ? std::string_view{} : cmdline.substr(last);
    }
    if (!slot || !trial) { return {}; }
    return EmmcBootSelection{*slot, *trial};
}

bool emmc_boot_selection_matches(EmmcBootSelection selection, EmmcBootState state) noexcept {
    if (!selection.trial) { return selection.slot == state.stable.slot; }
    // U-Boot consumes one of the two tickets before it announces a trial.
    return selection.slot != state.stable.slot && state.remaining_trials < 2;
}

std::optional<EmmcTrialTickets> plan_emmc_trial_arm(const EmmcBootJournal& journal, EmmcBootSelection running,
                                                   EmmcBootSlot target) noexcept {
    const auto state = decode_emmc_boot_journal(journal);
    if (!state || running.trial || running.slot != state->stable.slot || target != emmc_other_slot(running.slot) ||
        state->remaining_trials != 0 || state->stable.generation == emmc_boot_max_generation) { return {}; }
    const auto value = encode_emmc_boot_record(EmmcBootRecordKind::trial, {target, state->stable.generation});
    if (!value) { return {}; }
    return EmmcTrialTickets{{{2, *value}, {3, *value}}};
}

std::optional<EmmcBootSectorChange> plan_emmc_trial_confirm(const EmmcBootJournal& journal,
                                                            EmmcBootSelection running) noexcept {
    const auto state = decode_emmc_boot_journal(journal);
    if (!state || !running.trial || !emmc_boot_selection_matches(running, *state) ||
        state->stable.generation == emmc_boot_max_generation) { return {}; }
    const auto value = encode_emmc_boot_record(EmmcBootRecordKind::stable, {running.slot, state->stable.generation + 1});
    if (!value) { return {}; }
    return EmmcBootSectorChange{1 - state->stable_record, *value};
}
} // namespace sbk::edge::platform::linux
