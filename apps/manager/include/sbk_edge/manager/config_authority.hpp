#pragma once
#include <sbk_edge/manager/config_apply.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>

namespace sbk::edge::manager {
struct ConfigBranchRegistryFence;
enum class OwnerAction { read_view, take_apply, save, provision, upgrade_metadata, reconcile, query_operation,
                         register_session, revoke_session, start_apply, receive_receipt, confirm, factory_reset, query_reset,
                         recover_network, inspect_storage, prepare_branch, query_branch, reconcile_branches, recover_branch,
                         hold_branch_source, release_branch_source, query_branch_maintenance };
// Opaque in-memory session handle, never persisted or echoed in results.
struct AuthContext { OwnerId session{}; };
class AdmissionLease {
public:
    virtual ~AdmissionLease() = default;
    [[nodiscard]] virtual bool valid() const noexcept = 0;
};
class BranchPreparationLease : public AdmissionLease {
public:
    // Trusted composition must pin actual retained reader/reset/maintenance
    // evidence. There is no client boolean or serialized implementation.
    [[nodiscard]] virtual bool registry_write_allowed() const noexcept=0;
    [[nodiscard]] virtual bool permits(const storage::ConfigBranchForkPlan&) const noexcept=0;
    // Requires actual registry-v2 reader floor and Root job ownership. Ordinary
    // branch-preparation authority cannot freeze or unfreeze configuration.
    [[nodiscard]] virtual bool source_maintenance_allowed(const storage::ConfigBranchForkPlan&) const noexcept { return false; }
    [[nodiscard]] virtual bool source_release_allowed(const storage::ConfigBranchForkPlan&) const noexcept { return false; }
    // Borrowed immutable fence for the life of the lease. The serial worker
    // checks the actual registry after opening it and before mutation.
    [[nodiscard]] virtual const ConfigBranchRegistryFence* registry_fence() const noexcept { return nullptr; }
};
struct AuthorizationScope {
    OwnerAction action;
    const storage::ConfigVersion* target{};  // Borrowed only during authorize().
    OwnerId apply_id{};
    std::span<const ParticipantEvidence> evidence{};
    std::optional<Participant> participant{};
    OwnerId participant_epoch{};
    const storage::ConfigVersion* recovery_source{};  // Borrowed only during authorize().
    const storage::ConfigBranchForkPlan* branch_plan{};
    OwnerId branch_operation{};
    OwnerId branch_trace{};
    std::uint64_t branch_registry_revision{};
    bool restore_site_storage{};
};
struct Authorization {
    std::string actor_id;
    storage::ChangeSource source{storage::ChangeSource::service};
    std::shared_ptr<const AdmissionLease> lease;
    bool audit_read_all{};
    bool metadata_v2_compatible{};  // All active/rollback/recovery readers; trusted proof only.
    bool confirmation_allowed{};
    bool network_v2_compatible{};   // Explicit lab reader/applier floor for v2 writes.
    bool network_recovery_allowed{};
    std::shared_ptr<const BranchPreparationLease> branch_lease{};
};
class OwnerAuthority {
public:
    virtual ~OwnerAuthority() = default;
    // Thread-safe, local, bounded, non-reentrant. A lease pins admission through durable work.
    [[nodiscard]] virtual std::optional<Authorization> authorize(const AuthContext&, const AuthorizationScope&) const { return {}; }
};
class OwnerIdentitySource {
public:
    virtual ~OwnerIdentitySource() = default;
    [[nodiscard]] virtual std::optional<OwnerId> next() = 0;
};
}  // namespace sbk::edge::manager
