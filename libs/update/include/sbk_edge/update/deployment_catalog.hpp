#pragma once
#include <sbk_edge/update/release_manifest.hpp>

namespace sbk::edge::update {
inline constexpr std::size_t deployment_document_max_bytes = 16U * 1024U;
struct PlatformDeployment {
    std::uint64_t revision{};
    PlatformRequirements requirements; // Declared policy, not observed capability.
    std::uint32_t security_floor{}, minimum_memtotal_kib{};
    std::vector<std::string> components, data_owners, health_services;
};
enum class InstallationRole { current = 1, fallback };
struct ReleaseFileMapping {
    std::string component, path; // Canonical relative path beneath trusted root.
};
struct InstalledReleaseReference {
    std::uint64_t revision{};
    InstallationRole role{};
    std::string slot, release_id;
    Digest manifest{}, bundle{};
    std::vector<ReleaseFileMapping> files;
};
enum class DeploymentParseError { none, size_limit, malformed, invalid_document, hash_failed, capacity };
template<class T> struct DeploymentParseResult {
    std::shared_ptr<const T> document;
    DeploymentParseError error{DeploymentParseError::invalid_document};
};
class PlatformDeploymentDocument;
class InstalledReferenceDocument;
[[nodiscard]] DeploymentParseResult<PlatformDeploymentDocument> parse_platform_deployment(std::string_view) noexcept;
[[nodiscard]] DeploymentParseResult<InstalledReferenceDocument> parse_installed_reference(std::string_view) noexcept;
[[nodiscard]] bool deployment_relative_path(std::string_view) noexcept;
// Parsed content only. Neither class authenticates its file or running slot.
class PlatformDeploymentDocument final {
public:
    [[nodiscard]] const PlatformDeployment& settings() const noexcept { return settings_; }
    [[nodiscard]] const Digest& sha256() const noexcept { return digest_; }
private:
    friend DeploymentParseResult<PlatformDeploymentDocument> parse_platform_deployment(std::string_view) noexcept;
    PlatformDeploymentDocument(PlatformDeployment value, Digest digest) : settings_(std::move(value)), digest_(digest) {}
    const PlatformDeployment settings_;
    const Digest digest_;
};
class InstalledReferenceDocument final {
public:
    [[nodiscard]] const InstalledReleaseReference& reference() const noexcept { return reference_; }
    [[nodiscard]] const Digest& sha256() const noexcept { return digest_; }
private:
    friend DeploymentParseResult<InstalledReferenceDocument> parse_installed_reference(std::string_view) noexcept;
    InstalledReferenceDocument(InstalledReleaseReference value, Digest digest) : reference_(std::move(value)), digest_(digest) {}
    const InstalledReleaseReference reference_;
    const Digest digest_;
};
}  // namespace sbk::edge::update
