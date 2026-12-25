#pragma once

#include <sbk_edge/platform/linux/boot_source.hpp>
#include <functional>

namespace sbk::edge::platform::linux {

struct EmmcInstallDispatch {
    update::Identity boot;
    std::string cid, source_slot, target_slot;
    std::uint32_t stable_generation{};
    update::Digest misc_sha256;
    ConfigBranchSlotDevice fit, rootfs;
    std::optional<EmmcSlotLayout> layout{};
};

[[nodiscard]] bool matches_emmc_install_target(const LinuxBootFacts&, EmmcBootSlot,
    const EmmcInstallDispatch&) noexcept;

struct EmmcInstallReceipt {
    EmmcInstallDispatch dispatch;
    update::Digest fit_partition_sha256, rootfs_partition_sha256;
};

struct EmmcInactiveInstallResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    bool effect_possible{};
    std::optional<EmmcInstallReceipt> receipt;
    ReleaseVerifyError extraction_error{ReleaseVerifyError::none};
};

struct EmmcBootEffect {
    update::Identity boot;
    update::Digest before, after;
    EmmcBootSlot target{};
    std::uint32_t generation{};
    bool operator==(const EmmcBootEffect&) const = default;
};

struct EmmcBootEffectResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    bool effect_possible{};
    std::optional<EmmcBootEffect> readback;
    bool retryable_health{};
};

struct EmmcRetainedSlot {
    std::string slot;
    update::Digest release_sha256, fit_partition_sha256, rootfs_partition_sha256;
};

struct EmmcRetainedPair {
    update::Identity boot;
    std::string cid, running_slot;
    std::uint32_t stable_generation{};
    update::Digest misc_sha256;
    std::array<EmmcRetainedSlot, 2> slots;
    std::optional<update::Digest> consumed_trial_arm;
};

class HeldEmmcRetainedPair;
struct EmmcRetainedResult {
    ReleaseFilesError error{ReleaseFilesError::none};
    std::unique_ptr<const HeldEmmcRetainedPair> media;
};

class HeldEmmcRetainedPair final {
public:
    ~HeldEmmcRetainedPair();
    HeldEmmcRetainedPair(const HeldEmmcRetainedPair&) = delete;
    HeldEmmcRetainedPair& operator=(const HeldEmmcRetainedPair&) = delete;
    [[nodiscard]] const EmmcRetainedPair& facts() const noexcept;
    [[nodiscard]] bool check(const update::UpdateWindow&) const noexcept;
private:
    friend EmmcRetainedResult measure_emmc_retained_pair(const EmmcBootPolicy&,
        const SignatureVerifiedRelease&, const SignatureVerifiedRelease&, const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit HeldEmmcRetainedPair(std::unique_ptr<Impl>);
    const std::unique_ptr<Impl> impl_;
};

// Trusted serial Root composition. persist_dispatch must durably record this
// exact dispatch against the already reserved job and return only on success.
// Both signed members are checked before dispatch. Extract and write one sealed
// member at a time. This operation cannot arm a boot ticket.
[[nodiscard]] EmmcInactiveInstallResult install_emmc_inactive_pair(const EmmcBootPolicy&,
    const SignatureVerifiedRelease&, const update::ReleaseTarget&,
    const std::function<bool(const EmmcInstallDispatch&)>& persist_dispatch,
    const update::UpdateWindow&, const std::function<bool()>& maintenance = {}) noexcept;

// The Root caller reopens the exact installed receipt and proves committed
// selection before arming. persist_effect reserves the exact misc transition.
[[nodiscard]] EmmcBootEffectResult arm_emmc_installed_pair(const EmmcBootPolicy&,
    const SignatureVerifiedRelease&, const EmmcInstallReceipt&,
    const std::function<bool(const EmmcBootEffect&)>& persist_effect, const update::UpdateWindow&) noexcept;

// The Root caller supplies the durable arm readback and the gate fed by its
// authenticated health source. Refresh reads that same source during readback
// and before dispatch. A wait for fresh health cannot write boot sectors.
[[nodiscard]] EmmcBootEffectResult confirm_emmc_installed_pair(const EmmcBootPolicy&,
    const SignatureVerifiedRelease&, const EmmcInstallReceipt&, const EmmcBootEffect& armed, update::TrialHealthGate&,
    const std::function<bool(const EmmcBootEffect&)>& persist_effect, const update::UpdateWindow&,
    const std::function<void()>& refresh_health) noexcept;

// Reconcile a lost confirm receipt after reboot by observing an already stable
// target under the recorded postimage. This operation makes no device writes.
[[nodiscard]] bool readback_emmc_confirmed_pair(const EmmcBootPolicy&, const SignatureVerifiedRelease&,
    const EmmcInstallReceipt&, const EmmcBootEffect&, const update::UpdateWindow&) noexcept;

// Checks the inactive media against the install receipt and holds the misc
// lease across the caller's metadata publication.
[[nodiscard]] bool with_emmc_install_readback(const EmmcBootPolicy&, const SignatureVerifiedRelease&,
    const EmmcInstallReceipt&, const std::function<bool(const ObservedLinuxBoot&)>&,
    const update::UpdateWindow&) noexcept;

// Stable eMMC preimage for Root retention. Every raw FIT/rootfs pair is checked
// against its own verified signed archive. The result retains the misc owner
// lease until the caller finishes the retention transaction.
[[nodiscard]] EmmcRetainedResult measure_emmc_retained_pair(const EmmcBootPolicy&,
    const SignatureVerifiedRelease& slot_a, const SignatureVerifiedRelease& slot_b, const update::UpdateWindow&) noexcept;

// The maintenance owner supplies the pinned B last-good preimage. Recovery
// does not create an install receipt or change either signed image. A confirm
// requires the exact arm readback, a different boot, and a fresh health check.
[[nodiscard]] EmmcBootEffectResult change_emmc_factory_recovery(const EmmcBootPolicy&,
    const SignatureVerifiedRelease& slot_a, const SignatureVerifiedRelease& slot_b,
    const EmmcRetainedPair& source, const std::optional<EmmcBootEffect>& armed,
    const std::function<bool()>& admit_current, const std::function<bool(const EmmcBootEffect&)>& persist_intent,
    const update::UpdateWindow&) noexcept;

} // namespace sbk::edge::platform::linux
