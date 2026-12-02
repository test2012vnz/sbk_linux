#pragma once
#include <sbk_edge/storage/file_config_store.hpp>
#include <array>

namespace sbk::edge::storage {
inline constexpr std::array<std::string_view, 8> file_config_document_names{
    "access.json", "devices.json", "network.json", "schedules.json", "site.json", "storage.json", "time.json", "vpn.json"};
struct ConfigDocumentSchema {
    std::string name, schema_id, schema_version;
    bool operator==(const ConfigDocumentSchema&) const = default;
};
// Metadata only. No document bodies, context actor, credentials or install proof.
// These format numbers are not a complete storage-contract/read-floor claim.
struct ConfigCatalogMetadata {
    ConfigVersion version;
    std::string hardware_profile_digest, content_digest;
    unsigned generation_metadata_format{}, store_metadata_format{};
    std::vector<ConfigDocumentSchema> documents;
    bool operator==(const ConfigCatalogMetadata&) const = default;
};
[[nodiscard]] std::optional<ConfigCatalogMetadata> describe_config_snapshot(const FileConfigSnapshot&, unsigned store_metadata_format);
}
