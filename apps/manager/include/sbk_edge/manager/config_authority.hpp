#pragma once
#include <sbk_edge/manager/config_apply.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>

namespace sbk::edge::manager {
enum class OwnerAction { read_view, take_apply, save, provision, upgrade_metadata, reconcile, query_operation,
                         register_session, revoke_session, start_apply, receive_receipt, confirm, factory_reset, query_reset,
                         recover_network, inspect_storage };
// Opaque in-memory session handle, never persisted or echoed in results.
struct AuthContext { OwnerId session{}; };
class AdmissionLease {
public:
    virtual ~AdmissionLease() = default;
    [[nodiscard]] virtual bool valid() const noexcept = 0;
};
struct AuthorizationScope {
    OwnerAction action;
    const storage::ConfigVersion* target{};  // Borrowed only during authorize().
    OwnerId apply_id{};
    std::span<const ParticipantEvidence> evidence{};
    std::optional<Participant> participant{};
    OwnerId participant_epoch{};
    const storage::ConfigVersion* recovery_source{};  // Borrowed only during authorize().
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
