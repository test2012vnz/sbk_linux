#pragma once
#include <sbk_edge/update/trial_health.hpp>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::update {
inline constexpr std::size_t release_manifest_max_bytes = 128U * 1024U;
inline constexpr std::uint32_t release_manifest_reader_minor = 1;
struct SchemaRange { std::uint32_t minimum{}, maximum{}; bool operator==(const SchemaRange&) const = default; };
struct ReleaseVersion { std::uint32_t major{}, minor{}, patch{}; auto operator<=>(const ReleaseVersion&) const = default; };
struct PlatformRequirements {
    std::string compatible, abi, libc, instruction, bootloader_profile, resource_profile;
    Digest layout{};
    std::vector<std::string> kernel_capabilities, update_capabilities;
};
struct ContractFeature { std::string id; std::uint32_t minimum_minor{}; };
struct ProvidedContract {
    std::string id;
    std::uint32_t major{}, minimum_minor{}, maximum_minor{};
    std::vector<ContractFeature> features;
};
struct RequiredContract {
    std::string provider, id;
    std::uint32_t major{}, minimum_minor{}, maximum_minor{};
    std::vector<std::string> features;
};
struct ReleaseComponent {
    std::string id, activation_group;
    ReleaseVersion version;
    Digest sha256{};
    std::vector<ProvidedContract> provides;
    std::vector<RequiredContract> requires_contracts;
};
enum class DataRollbackMode { shared_compatible, copy_on_write };
struct ReleaseDataOwner {
    std::string id, schema_id;
    SchemaRange read;
    std::uint32_t write_schema{};
    DataRollbackMode rollback{};
    std::string migration_id;
    std::vector<std::uint32_t> migration_sources;
};
struct StorageFormatSupport {
    std::string id;
    SchemaRange read, write;
};
struct OwnerStorageSupport {
    std::string owner, component;
    std::vector<StorageFormatSupport> formats;
};
struct StartupReadSupport {
    std::string component, schema_id;
    SchemaRange read;
};
struct StorageSupport {
    std::vector<OwnerStorageSupport> owners;
    std::vector<StartupReadSupport> startup;
};
struct ReleaseManifest {
    std::uint32_t format_minor{}, minimum_reader_minor{};
    std::string release_id, build_id;
    ReleaseVersion version;
    std::uint32_t security_version{};
    Digest sbom{};
    PlatformRequirements platform;
    SchemaRange hardware_schema;
    std::vector<std::string> hardware_capabilities;
    std::vector<ReleaseComponent> components;
    std::vector<ReleaseDataOwner> owners;
    std::vector<std::string> allowed_sources, allowed_fallbacks;
    TrialPolicy trial;
    std::vector<std::string> required_services, required_extensions, optional_extensions;
    std::optional<StorageSupport> storage_support;
};
class ReleaseDocument;
enum class ReleaseParseError { none, size_limit, malformed, invalid_manifest, hash_failed };
struct ReleaseParseResult { std::shared_ptr<const ReleaseDocument> document; ReleaseParseError error{ReleaseParseError::malformed}; };
[[nodiscard]] ReleaseParseResult parse_release_manifest(std::string_view);
// Parsed immutable content, NOT a signature-verified bundle or install permit.
class ReleaseDocument final {
public:
    [[nodiscard]] const ReleaseManifest& manifest() const noexcept { return manifest_; }
    [[nodiscard]] const Digest& sha256() const noexcept { return sha256_; }
private:
    friend ReleaseParseResult parse_release_manifest(std::string_view);
    ReleaseDocument(ReleaseManifest m, Digest h) : manifest_(std::move(m)), sha256_(h) {}
    const ReleaseManifest manifest_;
    const Digest sha256_;
};
struct TargetDataOwner {
    std::string id, schema_id;
    std::uint32_t schema{}, fallback_write_schema{};
    SchemaRange fallback_read;
    Digest generation{};
};
// Trusted typed metadata snapshot supplied by platform/owner integration later.
// No untrusted target JSON loader, migration receipt or signature bool here.
struct ReleaseTarget {
    PlatformRequirements platform;
    std::string current_release, fallback_release;
    ReleaseVersion minimum_version;
    std::uint32_t current_security_version{}, fallback_security_version{}, security_floor{}, hardware_schema{};
    Digest hardware{}, config{}, data{};
    std::vector<std::string> hardware_capabilities, required_components, required_services, available_health_services;
    std::vector<TargetDataOwner> owners;
    std::int64_t minimum_probation_ms{}, maximum_deadline_ms{};
    std::int64_t maximum_health_age_ms{}, maximum_health_gap_ms{}, maximum_suspend_ms{};
    bool require_time{true};
};
enum class CompatibilityDecision { unknown, compatible, incompatible, needs_migration };
enum class CompatibilityReason { invalid_target, reader_version, unsupported_extension, platform, hardware,
    source_release, fallback_release, security_version, release_version, component, contract, data_owner, data_schema, migration, trial_policy };
struct CompatibilityIssue { CompatibilityReason reason{}; std::string subject; };
struct CompatibilityReport { CompatibilityDecision decision{CompatibilityDecision::unknown}; std::vector<CompatibilityIssue> issues; };
// Metadata compatibility only. No file/slot side effects, migration execution,
// authentication or construction of BackendObservation.admitted.
[[nodiscard]] CompatibilityReport assess_release(const ReleaseDocument&, const ReleaseTarget&);
}
