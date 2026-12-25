#pragma once

#include <sbk_edge/manager/journal_reset_participant.hpp>

namespace sbk::edge::manager::development {
[[nodiscard]] std::shared_ptr<JournalResetParticipant> make_journal_reset_lab(
    const std::filesystem::path& directory, const std::filesystem::path& cut_directory);
}  // namespace sbk::edge::manager::development
