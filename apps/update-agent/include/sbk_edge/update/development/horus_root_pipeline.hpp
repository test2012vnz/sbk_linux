#pragma once

#include <sbk_edge/update/development/installed_catalog.hpp>
#include <sbk_edge/update/development/service_health.hpp>
#include <sbk_edge/update/config_branch_abandonment.hpp>
#include <sbk_edge/update/horus_root_install.hpp>

namespace sbk::edge::update::development {

struct HorusStoragePolicy {
    platform::linux::EmmcBootPolicy boot;
    platform::linux::EmmcStorageVolume stage, archive;
    std::string archive_uuid{};
};

[[nodiscard]] std::shared_ptr<const platform::linux::ObservedLinuxBoot> capture_horus_storage(
    const HorusStoragePolicy&, const InstalledTrustSettings&, const UpdateWindow&);

struct PinnedRootBranchPlan;
// Runs the eMMC pre-effect B8 cut or retries the same cut. The Root owner keeps
// all media leases while calling the credential-bound Manager retirement.
[[nodiscard]] storage::ConfigBranchRegistryResult run_horus_pre_effect_abandonment(const HorusStoragePolicy&,
    const InstalledBootstrap&, RootConfigPublisher&, RootJobRecordStore&, const storage::ConfigBranchRegistryState&,
    const PinnedRootBranchPlan&, const BranchPreEffectRequest&, const platform::linux::ArtifactIdentity&, const UpdateWindow&,
    storage::FileOperation, const RootBranchAbandonment::ManagerApply&);

struct HorusStagedInstallResult {
    platform::linux::StagingError storage{platform::linux::StagingError::none};
    platform::linux::ReleaseVerifyError signature{platform::linux::ReleaseVerifyError::none};
    HorusRootInstallResult install;
};

// Runs under the Root metadata owner. The callback rechecks the Manager
// prepare result and exact source hold while the installed media is pinned.
[[nodiscard]] bool publish_horus_installed_reference(const HorusStoragePolicy&, const InstalledBootstrap&,
    const platform::linux::ArtifactIdentity&, RootConfigPublisher&, const RootConfigReservation&,
    RootJobRecordSession&, const std::function<bool()>&, const UpdateWindow&) noexcept;

// Trusted Root composition supplies the existing prepared reservation,
// compatibility target and exact accepted stage identity.
[[nodiscard]] HorusStagedInstallResult install_horus_staged_job(const HorusStoragePolicy&,
    const InstalledBootstrap&, const platform::linux::ArtifactIdentity&, const ReleaseTarget&,
    const RootConfigReservation&, RootJobRecordSession&, const std::function<bool()>&, const UpdateWindow&,
    const std::function<bool()>& maintenance = {}) noexcept;
[[nodiscard]] HorusRootTrialResult arm_horus_retained_job(const HorusStoragePolicy&, const InstalledBootstrap&,
    const platform::linux::ArtifactIdentity&, const RootConfigReservation&, RootJobRecordSession&, const UpdateWindow&) noexcept;
[[nodiscard]] HorusRootTrialResult recover_horus_retained_confirmation(const HorusStoragePolicy&, const InstalledBootstrap&,
    const platform::linux::VerifiedReleaseFiles&, const RootConfigReservation&, RootJobRecordSession&, const UpdateWindow&) noexcept;

class HorusRecoveryIdentity;
class HorusSupervisorHealth final {
public:
    HorusSupervisorHealth(TrialBinding, const ReleaseDocument&, ClockPair start);
    HorusSupervisorHealth(const HorusSupervisorHealth&) = delete;
    HorusSupervisorHealth& operator=(const HorusSupervisorHealth&) = delete;

    // Applies only a protected publication backed by live Supervisor and
    // service processes in the current signed Horus root filesystem.
    [[nodiscard]] TrialAssessment observe(const platform::linux::EmmcBootPolicy&, const StartupFilePaths&,
        const platform::linux::VerifiedReleaseFiles&, const UpdateWindow&, bool diagnose = false);
    [[nodiscard]] TrialAssessment observe_recovery(const platform::linux::EmmcBootPolicy&, const StartupFilePaths&,
        const platform::linux::VerifiedReleaseFiles&, const HorusRecoveryIdentity&, const storage::ConfigVersion&,
        const UpdateWindow&);
    [[nodiscard]] HorusRootTrialResult confirm(const HorusStoragePolicy&, const InstalledBootstrap&, const StartupFilePaths&,
        const platform::linux::ReleaseFilesPolicy&, const platform::linux::VerifiedReleaseFiles&,
        const RootConfigReservation&, RootJobRecordSession&,
        const UpdateWindow&);

private:
    [[nodiscard]] TrialAssessment observe_verified(const platform::linux::EmmcBootPolicy&, const StartupFilePaths&,
        const platform::linux::VerifiedReleaseFiles&, const UpdateWindow&, bool diagnose,
        const HorusRecoveryIdentity*, const storage::ConfigVersion*);
    [[nodiscard]] TrialAssessment reject(const UpdateWindow&);
    TrialHealthGate gate_;
    ServiceHealthAdapter projection_;
};

} // namespace sbk::edge::update::development
