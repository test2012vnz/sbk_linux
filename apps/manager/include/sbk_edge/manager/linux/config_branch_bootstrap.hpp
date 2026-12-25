#pragma once

#include <sbk_edge/manager/config_branch_startup.hpp>
#include <sbk_edge/storage/config_install_context.hpp>
#include <sbk_edge/platform/linux/boot_source.hpp>
#include <span>
#include <sys/types.h>

namespace sbk::edge::manager::linux {
using RootInstalledSlot=storage::ConfigInstalledSlot;
class RootInstallContext;
struct RootInstallContextResult {
    platform::linux::ReleaseFilesError error{platform::linux::ReleaseFilesError::none};
    std::shared_ptr<const RootInstallContext> context{};
};
// Privileged bootstrap only. Locks strict existing root; never creates/repairs.
// Root install owner must publish committed context under the same owner.lock.
[[nodiscard]] RootInstallContextResult capture_root_install_context(
    const platform::linux::ProtectedFileLocation&,const update::UpdateWindow&) noexcept;
class RootInstallContext final {
public:
    ~RootInstallContext();
    RootInstallContext(const RootInstallContext&)=delete;
    RootInstallContext& operator=(const RootInstallContext&)=delete;
    [[nodiscard]] std::string_view context_id() const noexcept;
    [[nodiscard]] std::uint64_t revision() const noexcept;
    [[nodiscard]] std::span<const RootInstalledSlot> slots() const noexcept;
    [[nodiscard]] platform::linux::ReleaseFilesError check(const update::UpdateWindow&) const noexcept;
private:
    friend RootInstallContextResult capture_root_install_context(const platform::linux::ProtectedFileLocation&,const update::UpdateWindow&) noexcept;
    struct Impl;
    explicit RootInstallContext(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
struct ConfigBranchNativeBootPaths {
    platform::linux::ProtectedFileLocation install_context,selection;
};
struct ConfigBranchNativeBootResult {
    platform::linux::ReleaseFilesError error{platform::linux::ReleaseFilesError::none};
    std::shared_ptr<const ConfigBranchBootAuthority> authority{};
    std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection{};
};
// Actual NOR boot and signature-verified current files only. Captures self and
// matches the Manager executable. Privileged pre-drop bootstrap; serial caller,
// clock outlives grant, operation <=30s. No caller DTO can construct these proofs.
// Grant retains exclusive metadata locks until caller releases it after handoff.
[[nodiscard]] ConfigBranchNativeBootResult capture_config_branch_native_boot(
    const ConfigBranchNativeBootPaths&,std::shared_ptr<const platform::linux::ObservedLinuxBoot>,
    std::shared_ptr<const platform::linux::VerifiedReleaseFiles>,const update::UpdateWindow&) noexcept;

// Terminal transition for the single-threaded privileged bootstrap. A failure
// may occur after a partial drop, so the caller exits before starting services.
[[nodiscard]] bool drop_config_branch_privileges(uid_t service_uid, gid_t service_gid) noexcept;
} // namespace sbk::edge::manager::linux
