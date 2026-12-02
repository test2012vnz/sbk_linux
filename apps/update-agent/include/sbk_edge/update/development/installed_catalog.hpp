#pragma once
#include <sbk_edge/update/development/source_catalog.hpp>
#include <utility>

namespace sbk::edge::update::development {
struct InstalledArchiveSettings {
    std::filesystem::path stage_root;
    platform::linux::ArtifactIdentity identity;
    platform::linux::ReleaseFilesPolicy files;
};
struct InstalledTrustSettings {
    std::uint64_t revision{};
    platform::linux::ReleaseVerifierPolicy verifier;
    platform::linux::ProtectedFileLocation platform;
    std::filesystem::path candidate_stage;
    InstalledArchiveSettings current, fallback;
    platform::linux::StagingLimits staging;
    std::int64_t prepare_timeout_ms{};
};
// Parsed content only. Cannot construct InstalledBootstrap or authorization.
[[nodiscard]] std::optional<InstalledTrustSettings> parse_installed_trust(std::string_view) noexcept;
[[nodiscard]] std::optional<platform::linux::ArtifactIdentity> parse_installed_request(std::string_view) noexcept;
enum class InstalledCatalogError { none, invalid_request, bootstrap, staging, signature, files, source, context, expired, capacity, io, busy };
class InstalledBootstrap;
struct InstalledBootstrapResult {
    InstalledCatalogError error{InstalledCatalogError::bootstrap};
    std::shared_ptr<const InstalledBootstrap> bootstrap;
};
[[nodiscard]] InstalledBootstrapResult load_installed_bootstrap(const std::filesystem::path&, const UpdateWindow&) noexcept;
class InstalledBootstrap final {
public:
    [[nodiscard]] const InstalledTrustSettings& settings() const noexcept { return settings_; }
    [[nodiscard]] const Digest& sha256() const noexcept { return digest_; }
    [[nodiscard]] platform::linux::ReleaseFilesError check(const UpdateWindow& window) const noexcept { return configuration_->check(window); }
private:
    friend InstalledBootstrapResult load_installed_bootstrap(const std::filesystem::path&, const UpdateWindow&) noexcept;
    InstalledBootstrap(InstalledTrustSettings settings, Digest digest, std::shared_ptr<const platform::linux::PinnedConfiguration> configuration)
        : settings_(std::move(settings)), digest_(digest), configuration_(std::move(configuration)) {}
    const InstalledTrustSettings settings_;
    const Digest digest_;
    const std::shared_ptr<const platform::linux::PinnedConfiguration> configuration_;
};
struct InstalledAssessment {
    std::shared_ptr<const InstalledBootstrap> bootstrap;
    std::shared_ptr<const platform::linux::SignatureVerifiedRelease> candidate;
    std::shared_ptr<const platform::linux::VerifiedInstalledPair> installed;
    std::shared_ptr<const platform::linux::ProtectedPlatformDeployment> platform;
    StorageSourceCapture source;
    StorageReaderReport readers;
    bool abi_matches{}, libc_matches{}, memory_meets_minimum{}, platform_declarations_match{}, required_components_present{};
    bool source_release_allowed{}, fallback_release_allowed{}, security_policy_met{};
    std::int64_t valid_until_ms{};
    std::vector<StartupConfigRequirement> startup{};
};
struct InstalledCatalogResult {
    InstalledCatalogError error{InstalledCatalogError::invalid_request};
    std::optional<InstalledAssessment> assessment;
    int detail{};
    platform::linux::ReleaseFilesError source_native_error{platform::linux::ReleaseFilesError::none};
    std::string_view source_stage{};
};
// One serial updater owner and one existing Manager client. Acquire only; never
// import/discard/install. Instances and the clock outlive returned assessment.
class InstalledCatalog final {
public:
    InstalledCatalog(std::shared_ptr<const InstalledBootstrap>, StorageSourceCollector&);
    ~InstalledCatalog();
    InstalledCatalog(const InstalledCatalog&) = delete;
    InstalledCatalog& operator=(const InstalledCatalog&) = delete;
    [[nodiscard]] InstalledCatalogResult assess(const platform::linux::ArtifactIdentity&, const UpdateWindow&) noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::update::development
