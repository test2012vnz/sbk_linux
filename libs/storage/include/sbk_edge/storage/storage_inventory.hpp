#pragma once

#include <sbk_edge/storage/config_catalog.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace sbk::edge::storage {
inline constexpr auto config_inventory_max_window = std::chrono::milliseconds(500);

struct ConfigControlMetadata {
    std::string schema_id;
    unsigned format_version{};
    std::string raw_sha256;
};
struct ConfigBindingMetadata {
    std::string binding_id, raw_sha256;
    unsigned metadata_format{};
    ConfigVersion active;
    std::optional<ConfigVersion> confirmed;
    std::vector<ConfigVersion> pins;
};
struct ConfigGenerationMetadata {
    std::string generation_id;
    std::uint64_t revision{};
    unsigned metadata_format{};
    std::string manifest_sha256, hardware_profile_digest, content_digest;
    std::vector<ConfigDocumentSchema> documents;
};
// Owned metadata only. Includes every on-disk generation, even one no longer
// referenced by a binding. No document bytes, audit actor, or install authority.
struct ConfigStorageInventory {
    ConfigVersion active;
    ConfigControlMetadata control, operations;
    std::optional<ConfigControlMetadata> reset;
    std::optional<unsigned> reset_protocol;
    std::vector<ConfigBindingMetadata> bindings;
    std::vector<ConfigGenerationMetadata> generations;
    // Version-1 metadata fingerprint, distinct from persistent record formats.
    std::string inventory_sha256;
    std::chrono::steady_clock::time_point began_at, sampled_at, valid_until;
};
struct ConfigInventoryResult {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::optional<ConfigStorageInventory> inventory;
};
struct ConfigFormatRange {
    unsigned minimum{}, maximum{};
    bool operator==(const ConfigFormatRange&) const = default;
};
struct ConfigFormatInventory {
    std::string id;
    // No instance was present in the completed scan. This is not missing proof.
    std::optional<ConfigFormatRange> observed;
    bool operator==(const ConfigFormatInventory&) const = default;
};
struct ConfigInventorySummary {
    std::string inventory_sha256;
    unsigned binding_count{}, generation_count{};
    std::chrono::steady_clock::time_point began_at, sampled_at, valid_until;
    std::vector<ConfigFormatInventory> formats;
    bool operator==(const ConfigInventorySummary&) const = default;
};
// Projects a trusted actual scan, not arbitrary caller declarations or cached
// active metadata. Unsupported schema/version/count is never silently dropped.
[[nodiscard]] std::optional<ConfigInventorySummary> summarize_config_inventory(const ConfigStorageInventory&);
}  // namespace sbk::edge::storage
