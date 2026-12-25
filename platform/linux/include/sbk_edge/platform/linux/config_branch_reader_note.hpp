#pragma once

#include <sbk_edge/platform/linux/elf_notes.hpp>
#include <utility>

namespace sbk::edge::platform::linux {
inline constexpr std::uint32_t config_branch_reader_note_type = 0x53424b43;
inline constexpr char config_branch_reader_formats[] =
    "sbk.config.branch-registry:1-2;sbk.config.boot-selection:1;sbk.update.committed-install-context:1";
inline constexpr std::uint32_t installed_slot_reader_note_type = 0x53424b49;
inline constexpr char installed_slot_reader_formats[] = "sbk.edge.installed-trust:1-2;sbk.edge.installed-release:1-2";
inline constexpr std::uint32_t config_branch_registry_v3_note_type = 0x53424b4d;
inline constexpr char config_branch_registry_v3_format[] = "sbk.config.branch-registry:3";
inline constexpr std::uint32_t branch_abandonment_reader_note_type = 0x53424b42;
inline constexpr char branch_abandonment_reader_format[] = "sbk.config.branch-abandonment:1";
inline constexpr std::uint32_t compact_horus_reader_note_type = 0x53424b48;
inline constexpr char compact_horus_reader_format[] = "sbk.edge.installed-trust:3;sbk.edge.horus-retained-evidence:1";

// A byte-level reader capability check. Only the caller can bind these bytes
// to a signature, an actual executable and the physical slot.
template<class ReadAt>
bool has_config_branch_reader_note(std::uint64_t bytes, ReadAt&& read_at, bool require_installed_v2 = false,
                                   bool require_registry_v3 = false,bool require_abandonment = false,
                                   bool require_compact_horus = false) {
    bool found{}, installed_v2{}, registry_v3{}, abandonment{}, compact_horus{};
    const bool valid = visit_elf64_notes(bytes, std::forward<ReadAt>(read_at),
        [&](std::uint32_t type, std::string_view name, std::string_view body) {
            if (name != std::string_view("SBKEDGE\0", 8)) { return true; }
            if (type == config_branch_reader_note_type) {
                if (found || body != config_branch_reader_formats) { return false; }
                found = true;
            } else if (require_installed_v2 && type == installed_slot_reader_note_type) {
                if (installed_v2 || body != installed_slot_reader_formats) { return false; }
                installed_v2 = true;
            } else if (require_registry_v3 && type == config_branch_registry_v3_note_type) {
                if (registry_v3 || body != config_branch_registry_v3_format) { return false; }
                registry_v3 = true;
            } else if (require_abandonment && type == branch_abandonment_reader_note_type) {
                if (abandonment || body != branch_abandonment_reader_format) { return false; }
                abandonment = true;
            } else if (require_compact_horus && type == compact_horus_reader_note_type) {
                if (compact_horus || body != compact_horus_reader_format) { return false; }
                compact_horus = true;
            }
            return true;
        });
    return valid && found && (!require_installed_v2 || installed_v2) && (!require_registry_v3 || registry_v3) &&
        (!require_abandonment || abandonment) && (!require_compact_horus || compact_horus);
}
} // namespace sbk::edge::platform::linux
