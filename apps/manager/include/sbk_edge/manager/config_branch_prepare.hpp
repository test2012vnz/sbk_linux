#pragma once
#include <sbk_edge/storage/config_branch_registry.hpp>
#include <sbk_edge/storage/config_branch_abandonment.hpp>
#include <atomic>
#include <functional>

namespace sbk::edge::manager {
inline constexpr std::size_t config_branch_result_limit=8;
enum class BranchFilesMode { create, existing };
struct BranchFilesOpen {
    platform::FileError error{platform::FileError::none};
    std::unique_ptr<platform::DurableFiles> files{};
};
struct BranchDirectoryRetirement {
    platform::FileError error{platform::FileError::unsupported};
    platform::FileNodeId container, container_lock;
    storage::ConfigBranchRetiredDirectory branch;
};
class BranchFilesFactory {
public:
    virtual ~BranchFilesFactory()=default;
    // Composition owns the private root mapping. No caller-provided path.
    // Existing mode must not create the root or owner.lock, even on failure.
    [[nodiscard]] virtual BranchFilesOpen open(std::string_view branch_id,BranchFilesMode)=0;
    [[nodiscard]] virtual BranchDirectoryRetirement measure_retirement(std::string_view,platform::DurableFiles&) { return {}; }
    [[nodiscard]] virtual platform::FileResult reclaim_retired(const storage::ConfigBranchRollover&,
        const storage::ConfigBranchRetiredDirectory&,storage::FileOperation) { return {platform::FileError::unsupported}; }
    [[nodiscard]] virtual platform::FileResult reclaim_abandoned(std::string_view,
        const std::optional<storage::BranchAbandonmentTarget>&,storage::FileOperation) { return {platform::FileError::unsupported}; }
};
struct BranchPrepareResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const storage::ConfigBranchJob> job{};
    bool actual_target_verified{};
    bool eligible{};
    bool consumer_capacity{};
};
struct ConfigBranchRegistryFence {
    std::string registry_id, reset_epoch, active_branch_id;
    std::uint64_t reset_generation{}, revision{};
};
// Trusted owner-only synchronous pipeline. ConfigOwner dispatches this on its
// serial worker; RPC callers never supply a destination or call these directly.
class ConfigBranchPrepare {
public:
    // Private LAB composition only. The callback obtains a durable Root
    // acknowledgement while the serial Manager still owns both directory locks.
    using RecordTarget = std::function<storage::StoreOutcome(const storage::BranchAbandonmentTarget&,bool,storage::FileOperation)>;
    ConfigBranchPrepare(std::unique_ptr<storage::ConfigBranchRegistry>,std::shared_ptr<BranchFilesFactory>,
                        storage::ConfigBranchRegistryState bootstrap,storage::StoreLimits target_limits,RecordTarget={});
    [[nodiscard]] BranchPrepareResult prepare(storage::FileConfigStore& source,const storage::ConfigBranchForkPlan&,
        storage::ChangeContext,storage::FileOperation,const ConfigBranchRegistryFence* = nullptr);
    [[nodiscard]] BranchPrepareResult recover(storage::FileConfigStore&,const storage::ConfigBranchForkPlan&,
        storage::ChangeContext,storage::FileOperation,const ConfigBranchRegistryFence* = nullptr);
    [[nodiscard]] BranchPrepareResult query(std::string_view operation,storage::FileOperation);
    [[nodiscard]] BranchPrepareResult record(std::string_view operation,storage::FileOperation);
    [[nodiscard]] storage::ConfigBranchRegistryResult fence_reset(storage::ConfigBranchBarrier,storage::FileOperation);
    [[nodiscard]] storage::ConfigBranchRegistryResult complete_reset(const storage::ConfigResetRecord&,storage::FileOperation);
    [[nodiscard]] storage::ConfigBranchRegistryResult inspect(storage::FileOperation op) { return load(op,false); }
    [[nodiscard]] storage::ConfigBranchRegistryResult hold_source(storage::FileConfigStore&,std::uint64_t registry_revision,
        const storage::ConfigBranchForkPlan&,storage::ChangeContext,storage::FileOperation,const ConfigBranchRegistryFence* = nullptr);
    [[nodiscard]] storage::ConfigBranchRegistryResult release_source(storage::FileConfigStore&,const storage::ConfigBranchForkPlan&,
        std::string_view release_operation,storage::ChangeContext,storage::FileOperation,const ConfigBranchRegistryFence* = nullptr);
    // Offline maintenance owner. Caller pins both slot readers and supplies
    // job IDs from the currently committed Root checkpoint, under its lease.
    [[nodiscard]] storage::ConfigBranchRegistryResult roll_over(std::uint64_t registry_revision,
        const storage::ConfigBranchSelectionDocument&,std::string_view checkpoint_sha256,
        std::span<const std::string> confirmed_retirements,storage::FileOperation);
    [[nodiscard]] storage::ConfigBranchRegistryResult retire_abandoned(const storage::BranchAbandonmentPermit&);
    [[nodiscard]] bool source_allowed(const storage::ConfigBranchRegistryState&,const storage::ConfigVersion&) const noexcept;
    [[nodiscard]] const std::string& active_branch_id() const noexcept { return bootstrap_.source_branch_id; }
    [[nodiscard]] bool attach() noexcept { bool expected=false;return attached_.compare_exchange_strong(expected,true); }
    void detach() noexcept { attached_.store(false); }
private:
    friend class sbk::edge::rauc_config_branch_abandonment::ManagerWorker;
    [[nodiscard]] storage::ConfigBranchRegistryResult apply_abandonment(const storage::BranchAbandonmentPermit&);
    [[nodiscard]] BranchPrepareResult prepare_impl(storage::FileConfigStore&,const storage::ConfigBranchForkPlan&,
        storage::ChangeContext,storage::FileOperation,bool recover,const ConfigBranchRegistryFence*);
    struct ResultPool;
    struct ResultCredit;
    [[nodiscard]] std::shared_ptr<ResultCredit> reserve_result();
    [[nodiscard]] BranchPrepareResult export_result(BranchPrepareResult,std::shared_ptr<ResultCredit>);
    [[nodiscard]] storage::ConfigBranchRegistryResult load(storage::FileOperation,bool initialize);
    [[nodiscard]] BranchPrepareResult verify(const storage::ConfigBranchRegistryResult&,std::string_view,storage::FileOperation);
    std::unique_ptr<storage::ConfigBranchRegistry> registry_;
    std::shared_ptr<BranchFilesFactory> factory_;
    storage::ConfigBranchRegistryState bootstrap_;
    storage::StoreLimits limits_;
    const RecordTarget record_target_;
    std::atomic<bool> attached_{};
    std::shared_ptr<ResultPool> result_pool_;
};
} // namespace sbk::edge::manager
