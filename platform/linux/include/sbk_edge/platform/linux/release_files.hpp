#pragma once
#include <sbk_edge/platform/linux/release_verifier.hpp>
#include <sbk_edge/update/deployment_catalog.hpp>
#include <sbk_edge/update/storage_readers.hpp>
#include <array>

namespace sbk::edge::platform::linux {
// Trusted bootstrap only. Never take root/path/authority UID from a bundle/API.
// Production provisioner and updater use distinct UIDs; root is the default.
struct ProtectedFileLocation {
    std::filesystem::path root;
    std::string path;
    std::uint32_t authority_uid{};
};
// Binding selected by the privileged caller from the install context or job.
// Paths and the expected identity cannot come from the installed document.
struct InstalledSlotFilesPolicy {
    std::filesystem::path component_root;
    std::string slot;
    update::Digest manifest{};
    update::InstalledSlotLineage lineage;
    std::optional<update::Digest> record_sha256{};
};
struct ReleaseFilesPolicy {
    ProtectedFileLocation record;
    update::InstallationRole expected_role{update::InstallationRole::current};
    std::uint64_t maximum_component_bytes{128U * 1024U * 1024U};
    std::uint64_t maximum_total_bytes{512U * 1024U * 1024U};
    std::int64_t maximum_wall_ms{30000};
    std::optional<InstalledSlotFilesPolicy> installed_slot;
};
enum class ReleaseFilesError { none, invalid_policy, unsafe, io, changed, window_closed,
    invalid_document, manifest_mismatch, bundle_mismatch, component_set, component_hash, limit, signature_unavailable, capacity, installation_pair, startup_mismatch,
    process_unavailable, process_identity_mismatch, reader_unsupported };
struct ExecutableFileIdentity {
    std::uint64_t device{}, inode{}, bytes{};
    std::uint32_t uid{}, gid{}, mode{}, links{};
    std::int64_t modified_seconds{}, changed_seconds{};
    std::uint32_t modified_nanoseconds{}, changed_nanoseconds{};
    bool operator==(const ExecutableFileIdentity&) const = default;
};
class ProtectedPlatformDeployment;
class VerifiedReleaseFiles;
class VerifiedInstalledPair;
struct InstalledPairResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const VerifiedInstalledPair> pair;
};
struct ProtectedPlatformResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const ProtectedPlatformDeployment> platform;
};
struct ReleaseFilesResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::shared_ptr<const VerifiedReleaseFiles> files;
};
struct ConfigBranchSlotDevice {
    std::uint32_t major{}, minor{};
    bool operator==(const ConfigBranchSlotDevice&) const = default;
};
struct ConfigBranchSlotReaderResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::optional<ConfigBranchSlotDevice> device;
};
[[nodiscard]] ProtectedPlatformResult load_platform_deployment(const ProtectedFileLocation&, const update::UpdateWindow&) noexcept;
[[nodiscard]] ReleaseFilesResult verify_release_files(const ReleaseFilesPolicy&,
    std::shared_ptr<const SignatureVerifiedRelease>, const update::UpdateWindow&) noexcept;
// Both captures complete before either freshness period begins. Labels/files
// remain evidence of installed trees, not actual running or booted slots.
[[nodiscard]] InstalledPairResult verify_installed_pair(const ReleaseFilesPolicy& current,
    std::shared_ptr<const SignatureVerifiedRelease> current_release, const ReleaseFilesPolicy& fallback,
    std::shared_ptr<const SignatureVerifiedRelease> fallback_release, const update::UpdateWindow&) noexcept;
// Same serial owner for capture/check. Clock source must outlive the view.
// Protected declared policy is NOT observed ABI/layout/boot capabilities.
class ProtectedPlatformDeployment final {
public:
    ~ProtectedPlatformDeployment();
    ProtectedPlatformDeployment(const ProtectedPlatformDeployment&) = delete;
    ProtectedPlatformDeployment& operator=(const ProtectedPlatformDeployment&) = delete;
    [[nodiscard]] const update::PlatformDeploymentDocument& document() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend ProtectedPlatformResult load_platform_deployment(const ProtectedFileLocation&, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit ProtectedPlatformDeployment(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
// Authenticated manifest + matching protected reference + actual pinned file
// hashes. Does NOT establish running PIDs, slot activation, dm-verity or A/B.
class VerifiedReleaseFiles final {
public:
    ~VerifiedReleaseFiles();
    VerifiedReleaseFiles(const VerifiedReleaseFiles&) = delete;
    VerifiedReleaseFiles& operator=(const VerifiedReleaseFiles&) = delete;
    [[nodiscard]] const update::InstalledReferenceDocument& reference() const noexcept;
    [[nodiscard]] update::InstallationRole role() const noexcept;
    [[nodiscard]] const std::shared_ptr<const SignatureVerifiedRelease>& release() const noexcept;
    [[nodiscard]] update::ClockPair sampled() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
    // Identity comparison only. The process stamp must come from authenticated
    // Supervisor evidence; a caller DTO alone never proves a running image.
    [[nodiscard]] ReleaseFilesError match_executable(std::string_view component, const ExecutableFileIdentity&,
        const update::UpdateWindow&) const noexcept;
    // Reads the requested Manager PT_NOTE capabilities from its signed, pinned executable.
    [[nodiscard]] ReleaseFilesError check_config_branch_reader(const update::UpdateWindow&,bool require_registry_v3=false,
        bool require_abandonment=false) const noexcept;
    // Requires the complete read-only slot filesystem and the fixed signed
    // Manager path for the selected platform profile.
    [[nodiscard]] ConfigBranchSlotReaderResult config_branch_slot_reader(const update::UpdateWindow&) const noexcept;
private:
    friend ReleaseFilesResult verify_release_files(const ReleaseFilesPolicy&, std::shared_ptr<const SignatureVerifiedRelease>, const update::UpdateWindow&) noexcept;
    friend InstalledPairResult verify_installed_pair(const ReleaseFilesPolicy&, std::shared_ptr<const SignatureVerifiedRelease>,
        const ReleaseFilesPolicy&, std::shared_ptr<const SignatureVerifiedRelease>, const update::UpdateWindow&) noexcept;
    struct Impl;
    static std::unique_ptr<Impl> capture(const ReleaseFilesPolicy&, std::shared_ptr<const SignatureVerifiedRelease>, const update::UpdateWindow&);
    static void recheck(Impl&, const update::UpdateWindow&);
    explicit VerifiedReleaseFiles(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
class VerifiedInstalledPair final {
public:
    VerifiedInstalledPair(const VerifiedInstalledPair&) = delete;
    VerifiedInstalledPair& operator=(const VerifiedInstalledPair&) = delete;
    [[nodiscard]] const VerifiedReleaseFiles& current() const noexcept { return *files_[0]; }
    [[nodiscard]] const VerifiedReleaseFiles& fallback() const noexcept { return *files_[1]; }
    [[nodiscard]] std::shared_ptr<const VerifiedReleaseFiles> retain_current() const noexcept { return files_[0]; }
    [[nodiscard]] std::int64_t valid_until_ms() const noexcept;
    [[nodiscard]] ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend InstalledPairResult verify_installed_pair(const ReleaseFilesPolicy&, std::shared_ptr<const SignatureVerifiedRelease>,
        const ReleaseFilesPolicy&, std::shared_ptr<const SignatureVerifiedRelease>, const update::UpdateWindow&) noexcept;
    explicit VerifiedInstalledPair(std::array<std::shared_ptr<const VerifiedReleaseFiles>, 2> files) : files_(std::move(files)) {}
    const std::array<std::shared_ptr<const VerifiedReleaseFiles>, 2> files_;
    mutable ReleaseFilesError fenced_{ReleaseFilesError::none};
};
struct InstalledStorageAssessment {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::optional<update::StorageReaderReport> readers;
};
// Requirements must come from actual owner captures. This checks reader metadata
// only; source provenance, startup bytes, running image and boot proof remain
// mandatory at target assembly. Required owners always come from protected policy.
[[nodiscard]] InstalledStorageAssessment assess_installed_storage(const ProtectedPlatformDeployment&,
    const VerifiedInstalledPair&, const SignatureVerifiedRelease& candidate,
    std::span<const update::OwnerStorageRequirement>, std::span<const update::StartupConfigRequirement>,
    const update::UpdateWindow&) noexcept;
}  // namespace sbk::edge::platform::linux
