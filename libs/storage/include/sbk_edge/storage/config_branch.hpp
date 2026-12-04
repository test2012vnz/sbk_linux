#pragma once

#include <sbk_edge/storage/file_config_store.hpp>
#include <sbk_edge/storage/storage_inventory.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::storage {
inline constexpr std::size_t config_branch_plan_max_bytes = 16U*1024U;
inline constexpr std::size_t config_branch_binding_limit = 8;
inline constexpr auto config_branch_prepare_max_window = std::chrono::minutes(2);

struct ConfigBranchResetAnchor {
    std::string operation_id;
    std::string record_sha256;
    unsigned protocol{1};
    bool operator==(const ConfigBranchResetAnchor&) const = default;
};
struct ConfigBranchBindingFork {
    std::string binding_id;
    std::uint64_t source_revision{};
    std::string source_generation_id;
    std::string target_generation_id;
    std::string hardware_sha256;
    std::string content_sha256;
    bool operator==(const ConfigBranchBindingFork&) const = default;
};
// A plan is metadata, never a source lease, physical reservation or prepared
// receipt. Only the serial owner may turn a verified plan into durable state.
struct ConfigBranchForkPlan {
    std::string operation_id, job_id, owner_id, migration_id, target_release_sha256;
    std::string source_branch_id;
    ConfigVersion expected_source;
    std::string source_inventory_sha256;
    unsigned source_store_format{};
    std::optional<ConfigBranchResetAnchor> completed_reset;
    std::string target_branch_id, target_store_id, target_config_epoch;
    std::vector<ConfigBranchBindingFork> bindings;
    bool operator==(const ConfigBranchForkPlan&) const = default;
};

// saved means private physical destination prepared, never source saved/applied
// or permission to select it for boot. The outer registry must bind this actual
// result to retained readers, reset barrier and selection before activation.
struct ConfigBranchImportResult {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::optional<ConfigStorageInventory> destination;
    std::string plan_sha256;
    platform::FileNodeId source_root, target_root;
    std::uint64_t reserved_bytes{};
    bool recovered{};
};

[[nodiscard]] bool valid_config_branch_plan(const ConfigBranchForkPlan&) noexcept;
[[nodiscard]] std::optional<std::string> encode_config_branch_plan(const ConfigBranchForkPlan&) noexcept;
[[nodiscard]] std::optional<ConfigBranchForkPlan> decode_config_branch_plan(std::string_view) noexcept;
[[nodiscard]] std::optional<ConfigVersion> config_branch_target_version(const ConfigBranchForkPlan&, std::string_view binding_id) noexcept;
}  // namespace sbk::edge::storage
