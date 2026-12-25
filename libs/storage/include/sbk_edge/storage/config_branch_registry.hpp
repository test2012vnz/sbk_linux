#pragma once
#include <sbk_edge/storage/config_branch.hpp>
#include <span>

namespace sbk::edge::manager { class ConfigBranchPrepare; }

namespace sbk::edge::storage {
inline constexpr std::size_t config_branch_registry_max_bytes=256U*1024U;
inline constexpr std::size_t config_branch_job_limit=4;
struct ConfigBranchPrepared {
    std::string inventory_sha256;
    std::uint64_t reserved_bytes{};
    StoreLimits limits;
    std::vector<ConfigVersion> versions;
    std::string plan_sha256{};
    bool recovered{};
};
struct ConfigBranchJob {
    std::string reset_epoch;
    ConfigBranchForkPlan plan;
    ChangeContext context;
    std::optional<ConfigBranchPrepared> prepared;
    std::uint64_t reset_generation{1};
};
struct ConfigBranchBarrier {
    std::string branch_id,operation_id;
    ConfigVersion expected;
    ChangeContext context;
};
struct ConfigBranchMaintenanceRelease {
    std::string operation_id;
    ChangeContext context;
};
struct ConfigBranchMaintenance {
    std::string operation_id,job_id,plan_sha256,branch_id;
    ConfigVersion expected;
    ChangeContext context;
    std::string reset_epoch;
    std::uint64_t reset_generation{};
    std::optional<ConfigBranchMaintenanceRelease> release;
};
struct ConfigBranchRetiredDirectory {
    std::string branch_id;
    platform::FileNodeId root, owner_lock;
    bool operator==(const ConfigBranchRetiredDirectory&) const = default;
};
struct ConfigBranchRollover {
    std::string checkpoint_sha256, selection_sha256;
    platform::FileNodeId directory, owner_lock;
    // Charged until the Manager owner confirms durable removal.
    std::vector<ConfigBranchRetiredDirectory> pending;
};
struct ConfigBranchRegistryState {
    std::string registry_id,reset_epoch,source_branch_id;
    ConfigVersion source;
    std::uint64_t revision{1};
    std::optional<ConfigBranchBarrier> barrier;
    std::vector<ConfigBranchJob> jobs;
    std::uint64_t reset_generation{1};
    unsigned format_version{1};
    std::optional<ConfigBranchMaintenance> maintenance{};
    // Exact prepared receipts still live in jobs. Anchors attest the cut in
    // their source ancestry without changing the plans selected for boot.
    std::vector<std::string> lineage_anchors{};
    std::optional<ConfigBranchRollover> rollover{};
};
struct ConfigBranchRetirement {
    std::string job_id;
    ConfigBranchRetiredDirectory directory;
};
class ConfigBranchSelectionDocument;
class BranchAbandonmentIndex;
class BranchAbandonmentPermit;
[[nodiscard]] bool config_branch_can_abandon(const ConfigBranchRegistryState&,const ConfigBranchForkPlan&,
    const ConfigBranchSelectionDocument&,bool close_exact_hold=false) noexcept;
[[nodiscard]] bool config_branch_maintenance_matches(const ConfigBranchMaintenance&,const ConfigBranchForkPlan&) noexcept;
[[nodiscard]] std::optional<std::string> encode_config_branch_registry(const ConfigBranchRegistryState&) noexcept;
[[nodiscard]] std::optional<ConfigBranchRegistryState> decode_config_branch_registry(std::string_view) noexcept;
[[nodiscard]] bool config_branch_job_eligible(const ConfigBranchRegistryState&,const ConfigBranchJob&) noexcept;
struct ConfigBranchRegistryResult {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const ConfigBranchRegistryState> state{};
};
struct ConfigResetRecord;
// One serial owner, separate private root outside FileConfigStore. Records are
// preparation evidence only, never a protected boot selection or reader lease.
class ConfigBranchRegistry {
public:
    explicit ConfigBranchRegistry(std::unique_ptr<platform::DurableFiles>,std::unique_ptr<GenerationIdSource> ids={},
        std::shared_ptr<BranchAbandonmentIndex> abandonment={});
    ~ConfigBranchRegistry();
    ConfigBranchRegistry(const ConfigBranchRegistry&)=delete;
    ConfigBranchRegistry& operator=(const ConfigBranchRegistry&)=delete;
    [[nodiscard]] ConfigBranchRegistryResult initialize(ConfigBranchRegistryState,FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult open(FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult begin(const ConfigBranchForkPlan&,ChangeContext,FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult hold_source(std::uint64_t expected_registry_revision,
        const ConfigBranchForkPlan&,ChangeContext,FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult release_source(const ConfigBranchForkPlan&,
        std::string_view release_operation,ChangeContext,FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult prepared(std::string_view operation_id,const ConfigBranchImportResult&,
                                                    StoreLimits,FileOperation={});
    // Trusted owner under the measured two-slot checkpoint and filesystem
    // leases. Each supplied job is a terminal member of that checkpoint.
    [[nodiscard]] ConfigBranchRegistryResult roll_over(std::uint64_t expected_revision,
        const ConfigBranchSelectionDocument&,std::span<const ConfigBranchRetirement>,ConfigBranchRollover,FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult finish_rollover(std::string_view checkpoint_sha256,FileOperation={});
    [[nodiscard]] std::shared_ptr<BranchAbandonmentIndex> abandonment() const noexcept;
    [[nodiscard]] ConfigBranchRegistryResult fence_reset(ConfigBranchBarrier,FileOperation={});
    [[nodiscard]] ConfigBranchRegistryResult complete_reset(const ConfigResetRecord&,FileOperation={});
    [[nodiscard]] std::shared_ptr<const ConfigBranchRegistryState> view() const noexcept;
private:
    friend class sbk::edge::manager::ConfigBranchPrepare;
    // Called after the directory has been durably reclaimed.
    [[nodiscard]] ConfigBranchRegistryResult retire_abandoned(const BranchAbandonmentPermit&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace sbk::edge::storage
