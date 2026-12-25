#pragma once

#include <sbk_edge/platform/durable_files.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::storage {

enum class ChangeSource { local_cli, web, cloud, provisioner, service };
struct ChangeContext {
    std::string actor_id;
    ChangeSource source{ChangeSource::service};
    std::string trace_id;
    bool operator==(const ChangeContext&) const = default;
};
[[nodiscard]] bool valid_change_context(const ChangeContext& context) noexcept;

struct ConfigVersion {
    std::string store_id;
    std::string binding_id;
    std::string config_epoch;
    std::uint64_t revision{};
    std::string generation_id;
    bool operator==(const ConfigVersion&) const = default;
};
struct ConfigFile {
    std::string name;
    std::string schema_id;
    std::string schema_version;
    std::string bytes;
    bool operator==(const ConfigFile&) const = default;
};
// Trusted composition supplies business-validated documents. This backend
// checks bounded JSON/integrity only, never claims schema/business admission.
struct FileConfigCandidate {
    std::string hardware_profile_digest;
    std::vector<ConfigFile> files;
};
struct FileConfigSnapshot {
    ConfigVersion version;
    std::string hardware_profile_digest;
    std::string content_digest;
    std::vector<ConfigFile> files;
    unsigned metadata_format{1};
    std::optional<ChangeContext> change_context{};
};
struct StoreRetentionView {
    unsigned metadata_format{1};
    std::optional<ChangeContext> format_context;
    ConfigVersion active;
    std::optional<ConfigVersion> confirmed;
    std::vector<ConfigVersion> pins;
};
enum class OperationPhase { intent, saved, not_committed };
struct StoreOperationInfo {
    ConfigVersion target;
    OperationPhase phase{OperationPhase::intent};
    std::optional<ChangeContext> change_context;
};
enum class StoreState { closed, ready, reconcile_required, recovery_required };
enum class StoreOutcome {
    loaded, saved, no_change, not_initialized, not_committed, commit_indeterminate,
    conflict, invalid_input, unsupported, capacity, io_failed, recovery_required, maintenance, cancelled, revision_exhausted
};
struct StoreResult {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    // The operation's version, possibly historical on an idempotent retry.
    std::optional<ConfigVersion> version;
    // Always the current snapshot, never relabelled as a historical result.
    std::shared_ptr<const FileConfigSnapshot> snapshot;
};
struct ConfirmedConfigRead {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const FileConfigSnapshot> confirmed;
};
inline constexpr std::size_t file_config_max_generations = 16;
struct StoreLimits {
    std::size_t document_bytes{1024U * 1024U};
    std::size_t generation_bytes{8U * 1024U * 1024U};
    std::size_t manifest_bytes{64U * 1024U};
    std::size_t record_bytes{16U * 1024U};
    std::size_t journal_bytes{128U * 1024U};
    std::size_t retained_generations{8};
    std::size_t operation_records{64};
    std::uint64_t quota_bytes{128U * 1024U * 1024U};
    std::uint64_t free_space_floor_bytes{16U * 1024U * 1024U};
};
struct FileOperation {
    std::chrono::steady_clock::time_point deadline{std::chrono::steady_clock::time_point::max()};
    std::stop_token stop;
    // Borrowed for the call. A guard may inspect in-memory admission only.
    bool (*admitted)(const void*) noexcept{};
    const void* admission_context{};
};
struct ConfigResetPlan;
struct ConfigResetReceipt;
struct ConfigResetState;
struct ConfigResetResult;
struct ConfigInventoryResult;
struct ConfigBranchForkPlan;
struct ConfigBranchImportResult;
class GenerationIdSource {
public:
    virtual ~GenerationIdSource() = default;
    [[nodiscard]] virtual std::optional<std::string> next() = 0;
};

// Single serial caller. The platform adapter owns the process lock. No worker,
// apply receipt, reset engine, IPC endpoint or production bootstrap is created.
class FileConfigStore {
public:
    explicit FileConfigStore(std::unique_ptr<platform::DurableFiles> files,
                             StoreLimits limits = {}, std::unique_ptr<GenerationIdSource> ids = {});
    ~FileConfigStore();
    FileConfigStore(const FileConfigStore&) = delete;
    FileConfigStore& operator=(const FileConfigStore&) = delete;

    [[nodiscard]] StoreResult initialize(std::string binding_id, std::string store_id,
                                         std::string config_epoch, FileConfigCandidate candidate,
                                         std::string operation_id, FileOperation operation = {});
    [[nodiscard]] StoreResult open(std::string binding_id);
    [[nodiscard]] StoreResult reconcile();
    [[nodiscard]] StoreResult commit(FileConfigCandidate candidate, const ConfigVersion& expected,
                                    std::string operation_id, FileOperation operation = {});
    [[nodiscard]] StoreResult initialize_audited(std::string binding_id, std::string store_id,
        std::string config_epoch, FileConfigCandidate candidate, std::string operation_id,
        ChangeContext context, FileOperation operation = {});
    [[nodiscard]] StoreResult commit_audited(FileConfigCandidate candidate, const ConfigVersion& expected,
        std::string operation_id, ChangeContext context, FileOperation operation = {});
    // Caller supplies maintenance/reader-floor authority; storage checks integrity/CAS.
    [[nodiscard]] StoreResult upgrade_metadata_v2(const ConfigVersion& expected,
        ChangeContext context, FileOperation operation = {});
    [[nodiscard]] std::shared_ptr<const StoreRetentionView> retention_view() const noexcept;
    [[nodiscard]] std::optional<StoreOperationInfo> operation_info(std::string_view operation_id) const;
    // Retention metadata only. Caller must verify apply receipts before using
    // mark_confirmed; this storage operation is not evidence of physical apply.
    [[nodiscard]] StoreResult mark_confirmed(const ConfigVersion& expected);
    [[nodiscard]] StoreResult mark_confirmed(const ConfigVersion& expected, FileOperation operation);
    // Trusted serial owner read. Both references must still match this binding.
    [[nodiscard]] ConfirmedConfigRead load_confirmed(const ConfigVersion& active, const ConfigVersion& confirmed,
                                                    FileOperation operation = {});
    [[nodiscard]] StoreResult pin(const ConfigVersion& version);
    [[nodiscard]] StoreResult unpin(const ConfigVersion& version);
    [[nodiscard]] StoreResult collect_garbage();
    // Generation-only collection under the serial owner. Optionally retains a
    // live caller's applied version in addition to all durable references.
    [[nodiscard]] StoreResult collect_unreferenced_generations(const ConfigVersion& expected,
        const ConfigVersion* applied, FileOperation operation);
    [[nodiscard]] StoreResult operation_status(std::string_view operation_id) const;
    // Same serial owner/lock. Reset authority and participant safety belong to Manager.
    [[nodiscard]] ConfigResetResult prepare_reset(ConfigResetPlan plan, FileOperation operation = {});
    [[nodiscard]] ConfigResetResult advance_reset(std::string_view operation_id,
        const ConfigResetReceipt* receipt = nullptr, FileOperation operation = {});
    // Candidate state can keep the fence active after an uncertain rename.
    [[nodiscard]] std::shared_ptr<const ConfigResetState> reset_state() const noexcept;
    // State verified against the store control record and its durability boundary.
    [[nodiscard]] std::shared_ptr<const ConfigResetState> verified_reset_state() const noexcept;
    // Trusted owner recovery only: reads the recorded factory target, never old site payload.
    [[nodiscard]] StoreResult load_reset_defaults();
    // Include storage_inventory.hpp for the owned result. Same serial owner;
    // reads/checks actual files without recovery, cleanup, sync or migration.
    [[nodiscard]] ConfigInventoryResult inspect_storage(const ConfigVersion& expected, FileOperation operation = {});
    // Trusted serial owner under maintenance, both roots held for this call.
    // Prepares a fresh, unselected physical store; no registry/boot authority.
    [[nodiscard]] ConfigBranchImportResult prepare_branch(FileConfigStore& destination,
        const ConfigBranchForkPlan&, ChangeContext, FileOperation operation = {});
    [[nodiscard]] ConfigBranchImportResult recover_prepared_branch(FileConfigStore& destination,
        const ConfigBranchForkPlan&,ChangeContext,FileOperation operation = {});
    // Fresh owner of an unselected prepared root only. No open/reconcile/fsync
    // repair; returns actual bounded inventory with the operation's deadline.
    [[nodiscard]] ConfigInventoryResult inspect_prepared_branch(const ConfigVersion&,FileOperation operation = {});
    // Also binds actual generation operation/request/context to the fork plan.
    [[nodiscard]] ConfigInventoryResult verify_prepared_branch(const ConfigBranchForkPlan&,ChangeContext,FileOperation operation = {});
    [[nodiscard]] StoreState state() const noexcept;
    [[nodiscard]] std::shared_ptr<const FileConfigSnapshot> current() const noexcept;
private:
    ConfigBranchImportResult prepare_branch_impl(FileConfigStore&,const ConfigBranchForkPlan&,ChangeContext,FileOperation,bool recover);
    StoreResult initialize_impl(std::string binding_id, std::string store_id, std::string config_epoch,
        FileConfigCandidate candidate, std::string operation_id, FileOperation operation,
        std::optional<ChangeContext> context);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::storage
