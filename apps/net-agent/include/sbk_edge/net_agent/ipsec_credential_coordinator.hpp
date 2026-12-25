#pragma once

#include <sbk_edge/ipc/manager_config/credential_bundle.hpp>
#include <sbk_edge/ipc/manager_config/types.hpp>
#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>

#include <cstdint>
#include <optional>

namespace sbk::edge::net_agent {

// Fetcher abstraction for Manager -> net-agent credential delivery (manager.credentials.delivery.v1).
// Implementations wrap ipc::manager_config::Client with Role::credential_consumer.
class CredentialBundleFetcher {
public:
    virtual ~CredentialBundleFetcher() = default;
    [[nodiscard]] virtual std::optional<ipc::manager_config::CredentialBundleDelivery> fetch(
        const ipc::manager_config::CredentialBundleRequest&, const OperationWindow&) = 0;
    [[nodiscard]] virtual bool ack(
        const ipc::manager_config::CredentialBundleAckRequest&, const OperationWindow&) = 0;
};

// Typed VICI loader abstraction scoped to a single verified daemon socket epoch.
// Views borrow the zeroized CredentialBundleLease only for the duration of load_bundle().
class CredentialViciLoader {
public:
    virtual ~CredentialViciLoader() = default;
    [[nodiscard]] virtual IpsecCommandResult load_bundle(
        std::uint64_t socket_epoch,
        const ipc::manager_config::CredentialBundleView& bundle,
        const std::array<unsigned char, 32>& binding_digest,
        const OperationWindow&) = 0;
    [[nodiscard]] virtual IpsecCommandResult purge_keys(
        std::uint64_t socket_epoch, const OperationWindow&) = 0;
};

enum class CredentialTrialStatus {
    verified,
    guard_close_failed,
    fetch_failed,
    bundle_invalid,
    vici_load_failed,
    configure_failed,
    verify_failed,
    epoch_changed,
    timed_out,
};

struct CredentialTrialResult {
    CredentialTrialStatus status{CredentialTrialStatus::verify_failed};
    bool guard_contained{};
    bool delivery_acked{};
    IpsecObservationStamp verified_stamp{};
    [[nodiscard]] bool ok() const noexcept { return status == CredentialTrialStatus::verified; }
};

enum class CredentialRevokeStatus {
    cleaned_under_guard,
    need_daemon_restart,
    guard_close_failed,
};

// Coordinates credential trial/rotation, revocation cleanup, and post-restart reconciliation
// on top of IpsecBackend, keeping VPN traffic fail-closed whenever proof is absent.
class IpsecCredentialCoordinator final {
public:
    IpsecCredentialCoordinator(
        IpsecBackend& backend,
        CredentialBundleFetcher& fetcher,
        CredentialViciLoader& vici_loader);

    [[nodiscard]] CredentialTrialResult run_trial(
        const NetworkV2Plan& plan,
        const ipc::manager_config::CredentialBundleRequest& request,
        const OperationWindow& window);

    [[nodiscard]] CredentialRevokeStatus handle_revocation(
        const NetworkV2Plan& plan,
        const OperationWindow& window);

    // Must run after reboot/process restart before accepting any trial or active confirmation.
    // Never reuses stamps or leases from a previous boot.
    [[nodiscard]] CredentialRevokeStatus reconcile_after_restart(
        const NetworkV2Plan& plan,
        const OperationWindow& window);

private:
    IpsecBackend& backend_;
    CredentialBundleFetcher& fetcher_;
    CredentialViciLoader& vici_loader_;
};

}  // namespace sbk::edge::net_agent
