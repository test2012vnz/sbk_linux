#pragma once
#include <sbk_edge/manager/config_authority.hpp>
#include <sbk_edge/manager/factory_reset.hpp>
#include <sbk_edge/manager/config_catalog.hpp>
#include <sbk_edge/config/site_config_loader.hpp>
#include <sbk_edge/manager/config_branch_prepare.hpp>

#include <cstddef>
#include <memory>
#include <span>

namespace sbk::edge::manager {
enum class OwnerLifecycle { created, starting, running, stopping, stopped, failed };
enum class ConfigReadiness { uninitialized, ready, metadata_upgrade_required, unsupported, profile_mismatch,
                             reconcile_required, recovery_required, maintenance };
enum class OwnerOutcome { accepted, loaded, saved, no_change, denied, busy, invalid, unsupported, conflict,
                          unavailable, capacity, cancelled, indeterminate, not_committed, operation_unknown,
                          internal_error, revision_exhausted, reset_pending, reset_completed, recovery_required };
struct OwnerResult {
    OwnerAction action{OwnerAction::read_view};
    OwnerOutcome outcome{OwnerOutcome::internal_error};
    std::optional<storage::StoreOutcome> store_outcome;
    platform::FileError file_error{platform::FileError::none};
    storage::StoreState store_state{storage::StoreState::closed};
    ConfigReadiness readiness{ConfigReadiness::uninitialized};
    std::optional<storage::ConfigVersion> version;
    std::optional<storage::ChangeContext> change_context; // Authorized operation query only.
    OwnerId apply_id{};
    FactoryResetStatus reset;
    std::shared_ptr<const ConfigCatalogSample> catalog{}; // Only inspect_storage; no raw document bytes.
    std::shared_ptr<const storage::ConfigBranchJob> branch{};
    bool branch_verified{};
    bool branch_eligible{};
    OwnerId branch_producer{};
    std::chrono::steady_clock::time_point branch_sampled_at{};
    // In-process final authorization only, never serialized as authority.
    std::shared_ptr<const AdmissionLease> branch_admission{};
    std::optional<storage::ConfigBranchMaintenance> branch_maintenance{};
    std::uint64_t branch_registry_revision{};
    std::string branch_active_id{};
    std::optional<storage::ConfigVersion> branch_active_version{};
    bool branch_source_verified{};
};
// Optional projection hook. Called on the Owner worker after the final store
// result is known, outside its state lock. Implementations must be nonblocking.
class OwnerCompletionObserver {
public:
    virtual ~OwnerCompletionObserver() = default;
    virtual void observe(const OwnerResult&) noexcept = 0;
};
struct OwnerStatus {
    OwnerId instance{};
    std::uint64_t revision{};
    OwnerLifecycle lifecycle{OwnerLifecycle::created};
    ConfigReadiness readiness{ConfigReadiness::uninitialized};
    ApplyPhase apply_phase{ApplyPhase::unknown};
    ApplyReason apply_reason{ApplyReason::none};
    OwnerId apply_id{};
    std::array<ParticipantEvidence, 2> participants{{{Participant::site}, {Participant::network}}};
    std::chrono::steady_clock::time_point published_at{};
    OwnerOutcome primary_error{OwnerOutcome::loaded};
    bool worker_exited{};
    FactoryResetStatus reset;
    bool source_maintenance{};
    std::string held_source_plan_sha256;
};
class OwnerView final {
public:
    OwnerView(const OwnerView&) = delete;
    OwnerView& operator=(const OwnerView&) = delete;
    [[nodiscard]] const OwnerStatus& status() const noexcept { return status_; }
    [[nodiscard]] const storage::ConfigVersion* version() const noexcept { return snapshot_ ? &snapshot_->version : nullptr; }
    [[nodiscard]] const storage::ConfigVersion* confirmed_version() const noexcept { return retention_ && retention_->confirmed ? &*retention_->confirmed : nullptr; }
    [[nodiscard]] const config::SiteConfig* site() const noexcept { return bundle_ ? &bundle_->site() : nullptr; }
    [[nodiscard]] const config::NetworkConfig* network() const noexcept { return bundle_ ? &bundle_->network() : nullptr; }
    [[nodiscard]] const config::StorageConfig* storage() const noexcept { return bundle_ ? &bundle_->storage() : nullptr; }
    [[nodiscard]] std::span<const config::SiteConfigDocument> documents() const noexcept {
        return bundle_ ? std::span<const config::SiteConfigDocument>{bundle_->documents()} : std::span<const config::SiteConfigDocument>{};
    }
    [[nodiscard]] unsigned metadata_format() const noexcept { return retention_ ? retention_->metadata_format : 0; }
    [[nodiscard]] bool authoritative() const noexcept { return retention_ && snapshot_ && bundle_; }
private:
    OwnerView() = default;
    OwnerStatus status_;
    std::shared_ptr<const storage::FileConfigSnapshot> snapshot_;
    std::shared_ptr<const config::ValidatedSiteBundle> bundle_;
    std::shared_ptr<const storage::StoreRetentionView> retention_;
    friend class ConfigOwner;
};
class OwnerResources final {
public:
    OwnerResources();
    ~OwnerResources();
    OwnerResources(const OwnerResources&) = delete;
    OwnerResources& operator=(const OwnerResources&) = delete;
private:
    struct State;
    std::shared_ptr<State> state_;
    friend class ConfigOwner;
    friend class OperationHandle;
    friend class ViewLease;
};
class OperationHandle final {
public:
    OperationHandle() = default;
    [[nodiscard]] explicit operator bool() const noexcept { return state_ != nullptr; }
    [[nodiscard]] bool wait_until(std::chrono::steady_clock::time_point deadline) const;
    // Borrowed immutable result, valid while this handle is retained; null while pending.
    [[nodiscard]] const OwnerResult* result() const noexcept;
private:
    struct State;
    std::shared_ptr<State> state_;
    friend class ConfigOwner;
};
class ViewLease final {
public:
    ViewLease() = default;
    ~ViewLease();
    ViewLease(ViewLease&&) noexcept;
    ViewLease& operator=(ViewLease&&) noexcept;
    ViewLease(const ViewLease&) = delete;
    ViewLease& operator=(const ViewLease&) = delete;
    [[nodiscard]] explicit operator bool() const noexcept { return view_ != nullptr; }
    [[nodiscard]] const OwnerView& view() const { return *view_; }
private:
    std::shared_ptr<OwnerResources::State> pool_;
    std::shared_ptr<const OwnerView> view_;
    friend class ConfigOwner;
};
struct Submission { OwnerOutcome outcome{OwnerOutcome::internal_error}; OperationHandle handle; };
struct ViewResult { OwnerOutcome outcome{OwnerOutcome::internal_error}; ViewLease lease; };
struct OwnerDiagnostics {
    OwnerLifecycle lifecycle;
    OwnerOutcome primary_error;
    bool worker_exited;
    std::size_t queued_mutations;
    std::size_t queued_controls;
    std::size_t candidate_bytes;
    std::size_t completion_objects;
    std::size_t view_leases;
    OwnerId instance{}; // Identity from the last immutable published view.
};
struct OwnerRequest {
    OwnerAction action{OwnerAction::query_operation};
    AuthContext auth;
    OwnerId operation_id{};
    OwnerId trace_id{};
    // Payload references are borrowed during submit(); accepted requests own copies.
    const storage::ConfigVersion* expected{};
    std::span<const config::SiteConfigInput> documents{};
    OwnerId apply_id{};
    const ParticipantSession* session{};
    const ApplyReceipt* receipt{};
    std::chrono::steady_clock::time_point deadline{};
    // Trusted in-process bridge. A registration carrying this lease expires with its transport.
    std::shared_ptr<const detail::ParticipantLifetime> session_lifetime{};
    // Explicit confirmed version for an in-process recover_network operation.
    const storage::ConfigVersion* recovery_source{};
    bool storage_inventory{}; // inspect_storage only; read actual files on owner worker.
    const storage::ConfigBranchForkPlan* branch_plan{}; // Borrowed during submit only.
    std::uint64_t branch_registry_revision{}; // New hold CAS; exact retry may use original revision.
    bool restore_site_storage{}; // In-process OP03 save. Network bytes must match the durable active generation.
};
// In-process handoff. The Root issuer must verify confirmed boot and tie lease
// validity to that boot and registry fence. Every write still uses full CAS.
struct CowWanWriteAdmission {
    std::string branch_id, store_id, binding_id, config_epoch;
    std::shared_ptr<const AdmissionLease> lease;
};
struct OwnerOptions {
    std::string binding_id{"local"};
    std::shared_ptr<const ResetEnvironment> reset_environment;
    bool allow_network_v2_lab{};
    std::shared_ptr<ConfigBranchPrepare> branches{};
    std::shared_ptr<OwnerCompletionObserver> completion_observer{};
    std::optional<CowWanWriteAdmission> cow_wan_write{};
};
class ConfigOwner final {
public:
    ConfigOwner(std::unique_ptr<storage::FileConfigStore> store,
        std::shared_ptr<const domain::HardwareProfile> hardware,
        std::shared_ptr<const OwnerAuthority> authority, std::shared_ptr<OwnerResources> resources,
        OwnerOptions options = {}, std::unique_ptr<OwnerIdentitySource> identities = {});
    ~ConfigOwner();
    ConfigOwner(const ConfigOwner&) = delete;
    ConfigOwner& operator=(const ConfigOwner&) = delete;
    [[nodiscard]] OwnerOutcome start();
    void request_stop() noexcept;
    [[nodiscard]] bool wait_stopped(std::chrono::steady_clock::time_point deadline) const;
    [[nodiscard]] Submission submit(const OwnerRequest& request);
    [[nodiscard]] Submission factory_reset(const FactoryResetContext& context);
    [[nodiscard]] ViewResult acquire_view(const AuthContext& auth) const;
    [[nodiscard]] ApplyLease take_apply(const AuthContext& auth, ParticipantSession session);
    [[nodiscard]] OwnerDiagnostics diagnostics() const;
private:
    [[nodiscard]] Submission submit_request(const OwnerRequest&, bool reset_entry);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::manager
