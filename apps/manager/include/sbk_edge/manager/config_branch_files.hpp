#pragma once

#include <sbk_edge/manager/config_branch_prepare.hpp>
#include <cstddef>
#include <memory>

namespace sbk::edge::manager {
inline constexpr std::size_t config_branch_directory_default_limit=16;
inline constexpr std::size_t config_branch_directory_hard_limit=32;
// Trusted bootstrap provides an already opened private container. One serial
// caller; this factory keeps its owner lock. Logical IDs only, never RPC paths.
// No implicit selection, store initialization, orphan cleanup or mock fallback.
[[nodiscard]] std::shared_ptr<BranchFilesFactory> make_config_branch_directory_factory(
    std::unique_ptr<platform::DurableFiles>,std::size_t maximum_branches=config_branch_directory_default_limit);
} // namespace sbk::edge::manager
