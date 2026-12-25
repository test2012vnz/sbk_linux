#pragma once

#include <sbk_edge/platform/linux/emmc_inactive_install.hpp>
#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/root_job_records.hpp>
#include <sbk_edge/update/root_job_broker.hpp>

namespace sbk::edge::update {

inline constexpr std::string_view horus_emmc_install_intent = "emmc-install-intent";
inline constexpr std::string_view horus_emmc_install_receipt = "emmc-install-receipt";
inline constexpr std::string_view horus_emmc_arm_intent = "emmc-arm-intent";
inline constexpr std::string_view horus_emmc_arm_receipt = "emmc-arm-receipt";
inline constexpr std::string_view horus_emmc_confirm_intent = "emmc-confirm-intent";
inline constexpr std::string_view horus_emmc_confirm_receipt = "emmc-confirm-receipt";
inline constexpr std::string_view horus_emmc_last_good = "emmc-last-good";
inline constexpr std::string_view horus_emmc_source_released = "emmc-source-released";

enum class HorusRootInstallPhase { denied, interrupted, installed, receipt_recorded };

struct HorusRootInstallResult {
    HorusRootInstallPhase phase{HorusRootInstallPhase::denied};
    platform::linux::ReleaseFilesError media_error{platform::linux::ReleaseFilesError::none};
    RootJobRecordError journal_error{RootJobRecordError::none};
    platform::linux::ReleaseVerifyError extraction_error{platform::linux::ReleaseVerifyError::none};
};

// Invoke from the single Root update owner with the Manager-prepared
// reservation, matching journal session, and protected compatibility target.
// The session must declare the install, arm, confirm and last-good records above
// (at least 4096 bytes each).
// A readback receipt is required for a later activation transaction.
[[nodiscard]] HorusRootInstallResult run_horus_root_install(const platform::linux::EmmcBootPolicy&,
    const platform::linux::SignatureVerifiedRelease&, const platform::linux::SignatureVerifiedRelease& retained_archive, const ReleaseTarget&,
    const RootConfigReservation&, RootJobRecordSession&, const std::function<bool()>&, const UpdateWindow&,
    const std::function<bool()>& maintenance = {}) noexcept;

[[nodiscard]] bool with_horus_install_receipt(const platform::linux::EmmcBootPolicy&,
    const platform::linux::SignatureVerifiedRelease&, const RootConfigReservation&, RootJobRecordSession&,
    const std::function<bool(const platform::linux::ObservedLinuxBoot&)>&, const UpdateWindow&) noexcept;

enum class HorusRootTrialPhase { denied, interrupted, armed, confirmed, receipt_recorded };
struct HorusRootTrialResult {
    HorusRootTrialPhase phase{HorusRootTrialPhase::denied};
    platform::linux::ReleaseFilesError media_error{platform::linux::ReleaseFilesError::none};
    RootJobRecordError journal_error{RootJobRecordError::none};
    bool retryable_health{};
};

[[nodiscard]] std::optional<TrialBinding> capture_horus_trial_binding(const platform::linux::EmmcBootPolicy&,
    const platform::linux::SignatureVerifiedRelease&, const RootConfigReservation&, RootJobRecordSession&,
    const UpdateWindow&) noexcept;

[[nodiscard]] HorusRootTrialResult run_horus_root_arm(const platform::linux::EmmcBootPolicy&,
    const platform::linux::SignatureVerifiedRelease&, const RootConfigReservation&, RootJobRecordSession&,
    const UpdateWindow&) noexcept;
[[nodiscard]] HorusRootTrialResult run_horus_root_confirm(const platform::linux::EmmcBootPolicy&,
    const platform::linux::SignatureVerifiedRelease&, const RootConfigReservation&, RootJobRecordSession&,
    TrialHealthGate&, const UpdateWindow&, const std::function<void()>& refresh_health) noexcept;
[[nodiscard]] HorusRootTrialResult recover_horus_root_confirmation(const platform::linux::EmmcBootPolicy&,
    const platform::linux::SignatureVerifiedRelease&, const RootConfigReservation&, RootJobRecordSession&,
    const UpdateWindow&) noexcept;

// Reads the current slot's exact durable confirmation. The running boot ID
// and old trial ticket bytes may differ after a subsequent stable boot.
[[nodiscard]] std::optional<std::string> read_horus_last_good(const platform::linux::EmmcRetainedPair&,
    const platform::linux::SignatureVerifiedRelease&, const storage::ConfigInstalledSlot&, RootJobRecordStore&,
    storage::FileOperation) noexcept;

// Binds a release to live stable media and a completed confirm or exhausted
// trial. Expensive partition reads precede the short Manager broker lease.
class HorusReleaseProofIssuer final {
public:
    [[nodiscard]] static std::shared_ptr<const RootBranchReleaseProof> issue(
        std::shared_ptr<const RootConfigReservation>, std::shared_ptr<RootJobRecordSession>,
        std::shared_ptr<const platform::linux::ObservedLinuxBoot>,
        std::shared_ptr<const platform::linux::HeldEmmcRetainedPair>,
        std::shared_ptr<const platform::linux::SignatureVerifiedRelease>, RootBranchReleaseBoot,
        std::function<bool(const UpdateWindow&)>, const UpdateWindow&) noexcept;
};

} // namespace sbk::edge::update
