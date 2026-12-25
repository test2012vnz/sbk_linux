#pragma once

#include <sbk_edge/manager/config_branch_prepare.hpp>
#include <sbk_edge/storage/config_branch_selection.hpp>
#include <functional>
#include <utility>

namespace sbk::edge::manager {
struct ConfigBranchBootIdentity {
    std::string boot_id,slot,release_sha256;
    std::uint64_t install_generation{};
    std::optional<std::string> install_operation_id,job_id;
    std::string selection_sha256;
};
// Trusted bootstrap issues this only after actual boot, running image and
// committed install context agree. No JSON/RPC implementation or default grant.
class ConfigBranchBootAuthority {
public:
    virtual ~ConfigBranchBootAuthority()=default;
    [[nodiscard]] const ConfigBranchBootIdentity& identity() const noexcept {return identity_;}
    [[nodiscard]] virtual bool valid() const noexcept=0;
protected:
    explicit ConfigBranchBootAuthority(ConfigBranchBootIdentity identity):identity_(std::move(identity)) {}
private:
    const ConfigBranchBootIdentity identity_;
};
struct ConfigBranchStartupOptions {
    std::unique_ptr<storage::ConfigBranchRegistry> registry;
    std::shared_ptr<BranchFilesFactory> factory;
    std::string legacy_branch_id;
    // Fixed trusted bootstrap mapping. Never construct a path from selection.
    std::function<BranchFilesOpen()> open_legacy_existing;
    std::string hardware_profile_sha256;
    storage::StoreLimits anchor_limits,target_limits;
    ConfigBranchPrepare::RecordTarget record_target{};
};
struct ConfigBranchStartupResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::string branch_id{};
    std::optional<storage::ConfigVersion> version{};
    std::unique_ptr<storage::FileConfigStore> store{};
    std::shared_ptr<ConfigBranchPrepare> branches{};
    std::shared_ptr<const ConfigBranchBootAuthority> authority{};
};
// Synchronous bootstrap, before ConfigOwner starts. Opens existing data only;
// caller hands the same store/environment to the owner, checks authority at
// handoff and keeps the trusted factory alive. Does not issue a writer lease.
[[nodiscard]] ConfigBranchStartupResult open_config_branch_startup(
    ConfigBranchStartupOptions,std::shared_ptr<const storage::ConfigBranchSelectionDocument>,
    std::shared_ptr<const ConfigBranchBootAuthority>,storage::FileOperation={}) noexcept;
} // namespace sbk::edge::manager
