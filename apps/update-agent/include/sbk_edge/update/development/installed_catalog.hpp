#pragma once
#include <sbk_edge/update/development/installed_bootstrap.hpp>
#include <sbk_edge/update/development/source_catalog.hpp>

namespace sbk::edge::update::development {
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
