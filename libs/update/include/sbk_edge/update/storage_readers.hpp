#pragma once
#include <sbk_edge/update/release_manifest.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sbk::edge::update {
struct StoredFormat {
    std::string id;
    std::uint32_t version{};
    std::optional<SchemaRange> observed_range{};
    bool known_absent{};
};
struct OwnerStorageRequirement {
    std::string owner, component, schema_id;
    std::uint32_t schema{};
    std::vector<StoredFormat> formats;
};
struct StartupConfigRequirement {
    std::string component, schema_id;
    std::uint32_t version{};
};
enum class StorageReaderSide { candidate, current, fallback };
enum class StorageReaderDecision { unknown, shared_compatible, incompatible };
enum class StorageReaderReason { invalid_requirements, reader_version, unsupported_extension, missing_declaration,
    missing_owner, owner_component, owner_schema, missing_format, stored_format, writer_floor, startup_format, branch_proof_required };
struct StorageReaderIssue {
    StorageReaderSide side{};
    StorageReaderReason reason{};
    std::string owner, format;
};
struct StorageReaderReport {
    StorageReaderDecision decision{StorageReaderDecision::unknown};
    // In StorageReaderSide order. These hashes authenticate nothing by themselves.
    std::array<Digest, 3> manifests{};
    std::vector<StorageReaderIssue> issues;
};
// Metadata assessment of the stated shared-storage requirements, not signature,
// platform/installed-release proof, whole-catalog completeness, migration/pin or
// install authority. The actual-target owner supplies the complete required set
// and captures facts from their real owners; it must revalidate CAS/lifetimes.
// COW requires branch/prepare evidence outside this shared-storage assessment.
[[nodiscard]] StorageReaderReport assess_storage_readers(const ReleaseDocument& candidate, const ReleaseDocument& current,
    const ReleaseDocument& fallback, std::span<const std::string> required_owners,
    std::span<const OwnerStorageRequirement> observed, std::span<const StartupConfigRequirement> startup) noexcept;
}
