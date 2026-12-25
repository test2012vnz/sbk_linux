#pragma once
#include <sbk_edge/storage/config_install_context.hpp>
#include <sbk_edge/platform/linux/release_files.hpp>
#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include <array>
#include <utility>

namespace sbk::edge::update::development {
struct InstalledArchiveSettings {
    std::filesystem::path stage_root;
    platform::linux::ArtifactIdentity identity;
    platform::linux::ReleaseFilesPolicy files;
};
struct InstalledSlotSettings {
    std::string slot;
    std::filesystem::path component_root, record_root, retained_stage_root;
};
inline constexpr std::size_t retained_installed_archives_per_slot = 2;
struct InstalledTrustSettings {
    std::uint64_t revision{};
    platform::linux::ReleaseVerifierPolicy verifier;
    platform::linux::ProtectedFileLocation platform;
    std::filesystem::path candidate_stage;
    InstalledArchiveSettings current, fallback; // v1 only.
    std::optional<std::array<InstalledSlotSettings, 2>> slots; // v2 physical slots.
    bool compact_horus{};
    platform::linux::StagingLimits staging;
    std::uint64_t maximum_component_bytes{}, maximum_total_component_bytes{};
    std::int64_t prepare_timeout_ms{};
};
struct InstalledSlotPaths {
    std::filesystem::path stage_root;
    platform::linux::ProtectedFileLocation record;
    platform::linux::InstalledSlotFilesPolicy binding;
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
// Caller obtains the row from a protected install context or exact held Root job.
[[nodiscard]] std::optional<InstalledSlotPaths> installed_slot_paths(
    const InstalledTrustSettings&, const storage::ConfigInstalledSlot&) noexcept;
[[nodiscard]] std::optional<InstalledArchiveSettings> resolve_installed_slot_archive(
    const InstalledBootstrap&, const storage::ConfigInstalledSlot&, InstallationRole, const UpdateWindow&) noexcept;
[[nodiscard]] platform::linux::ReleaseVerifyResult verify_retained_slot_archive(const InstalledTrustSettings&,
    const std::filesystem::path&, const platform::linux::ArtifactIdentity&, const UpdateWindow&,
    platform::linux::StagingAccess = platform::linux::StagingAccess::inspect);
// Root install owner only. Existing retained generations remain charged.
class RetainedSlotArchive;
struct RetainedSlotArchiveResult {
    platform::linux::StagingError error{platform::linux::StagingError::none};
    std::unique_ptr<const RetainedSlotArchive> archive;
};
[[nodiscard]] RetainedSlotArchiveResult retain_signed_slot_archive(const InstalledBootstrap&,
    const storage::ConfigInstalledSlot&, const platform::linux::SignatureVerifiedRelease&, const UpdateWindow&) noexcept;
class RetainedSlotArchive final {
public:
    [[nodiscard]] const platform::linux::StagedArtifact& artifact() const noexcept { return *artifact_; }
    [[nodiscard]] const std::shared_ptr<const platform::linux::StagedArtifact>& pin() const noexcept { return artifact_; }
    [[nodiscard]] bool check(const UpdateWindow&) const;
private:
    friend RetainedSlotArchiveResult retain_signed_slot_archive(const InstalledBootstrap&,
        const storage::ConfigInstalledSlot&, const platform::linux::SignatureVerifiedRelease&, const UpdateWindow&) noexcept;
    RetainedSlotArchive(std::unique_ptr<platform::DurableFiles> owner,
        std::shared_ptr<const platform::linux::StagedArtifact> artifact) : owner_(std::move(owner)), artifact_(std::move(artifact)) {}
    const std::unique_ptr<platform::DurableFiles> owner_;
    const std::shared_ptr<const platform::linux::StagedArtifact> artifact_;
};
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
}  // namespace sbk::edge::update::development
