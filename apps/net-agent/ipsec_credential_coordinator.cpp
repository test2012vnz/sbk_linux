#include <sbk_edge/net_agent/ipsec_credential_coordinator.hpp>

namespace sbk::edge::net_agent {
namespace {

bool is_empty_observation(const IpsecObservation& state) noexcept {
    return !state.connection_present && !state.negotiating && !state.loaded &&
           !state.child && !state.kernel_path;
}

}  // namespace

IpsecCredentialCoordinator::IpsecCredentialCoordinator(
    IpsecBackend& backend,
    CredentialBundleFetcher& fetcher,
    CredentialViciLoader& vici_loader)
    : backend_(backend), fetcher_(fetcher), vici_loader_(vici_loader) {}

CredentialTrialResult IpsecCredentialCoordinator::run_trial(
    const NetworkV2Plan& plan,
    const ipc::manager_config::CredentialBundleRequest& request,
    const OperationWindow& window) {
    CredentialTrialResult result{};
    if (!window.live()) {
        result.status = CredentialTrialStatus::timed_out;
        return result;
    }

    auto contain_fail = [&](CredentialTrialStatus status) {
        result.status = status;
        result.guard_contained = backend_.close_guard(plan, window);
        backend_.cancel_wait();
        result.verified_stamp = {};
        return result;
    };

    // 1. Always close VPN guard first (keeping management LAN reachable per contract).
    if (!backend_.close_guard(plan, window) || !window.live()) {
        result.status = window.live() ? CredentialTrialStatus::guard_close_failed
                                      : CredentialTrialStatus::timed_out;
        backend_.cancel_wait();
        return result;
    }

    // 2. Observe fresh VICI socket epoch and reconcile previous state inside that epoch.
    const auto before = backend_.observe(plan, window);
    if (!window.live()) {
        return contain_fail(CredentialTrialStatus::timed_out);
    }
    if (!before || !before->guard_closed || !before->ownership_verified ||
        before->stamp.socket_epoch == 0 || before->stamp != backend_.current_stamp()) {
        return contain_fail(CredentialTrialStatus::epoch_changed);
    }
    const auto socket_epoch = before->stamp.socket_epoch;

    if (backend_.reconcile(*before, window) != IpsecCommandResult::acknowledged) {
        return contain_fail(CredentialTrialStatus::vici_load_failed);
    }
    if (vici_loader_.purge_keys(socket_epoch, window) != IpsecCommandResult::acknowledged) {
        return contain_fail(CredentialTrialStatus::vici_load_failed);
    }
    if (backend_.current_stamp().socket_epoch != socket_epoch) {
        return contain_fail(CredentialTrialStatus::epoch_changed);
    }

    // 3. Fetch generation-bound zeroized binary bundle over manager.credentials.delivery.v1.
    auto delivery = fetcher_.fetch(request, window);
    if (!window.live()) {
        return contain_fail(CredentialTrialStatus::timed_out);
    }
    if (!delivery || !delivery->bundle ||
        delivery->generation != request.generation ||
        delivery->credential_ref != request.credential_ref ||
        delivery->trust_ref != request.trust_ref) {
        return contain_fail(CredentialTrialStatus::fetch_failed);
    }

    // 4. Parse borrowed binary bundle views (no private key copy into std::string/Protobuf)
    // and load into VICI within the same verified socket epoch.
    {
        const auto parsed = ipc::manager_config::parse_credential_bundle(
            delivery->bundle->bytes(), delivery->descriptor);
        if (!parsed.successful()) {
            return contain_fail(CredentialTrialStatus::bundle_invalid);
        }
        const auto load_res = vici_loader_.load_bundle(
            socket_epoch, *parsed.value, plan.credential_binding_digest, window);
        if (!window.live()) {
            return contain_fail(CredentialTrialStatus::timed_out);
        }
        if (backend_.current_stamp().socket_epoch != socket_epoch) {
            return contain_fail(CredentialTrialStatus::epoch_changed);
        }
        if (load_res != IpsecCommandResult::acknowledged) {
            return contain_fail(CredentialTrialStatus::vici_load_failed);
        }
    }
    // Release & zeroize secret bundle lease immediately after VICI load.
    const auto delivery_id = delivery->delivery_id;
    const auto delivery_gen = delivery->generation;
    delivery.reset();

    result.delivery_acked = fetcher_.ack(
        ipc::manager_config::CredentialBundleAckRequest{delivery_id, delivery_gen}, window);

    // 5. Configure and initiate tunnel under the same socket epoch.
    if (!window.live()) {
        return contain_fail(CredentialTrialStatus::timed_out);
    }
    if (backend_.current_stamp().socket_epoch != socket_epoch) {
        return contain_fail(CredentialTrialStatus::epoch_changed);
    }
    if (backend_.configure(plan, socket_epoch, window) != IpsecCommandResult::acknowledged ||
        backend_.current_stamp().socket_epoch != socket_epoch) {
        return contain_fail(CredentialTrialStatus::configure_failed);
    }
    const bool enabled = plan.policy.ipsec && plan.policy.ipsec->enabled;
    if (enabled && (backend_.initiate(socket_epoch, window) != IpsecCommandResult::acknowledged ||
                    backend_.current_stamp().socket_epoch != socket_epoch)) {
        return contain_fail(CredentialTrialStatus::configure_failed);
    }

    // 6. Full verification: IKE/CHILD SA, XFRM/route, DeliveryKey AND credential binding digest.
    const auto after = backend_.observe(plan, window);
    if (!window.live()) {
        return contain_fail(CredentialTrialStatus::timed_out);
    }
    if (!after || after->stamp.socket_epoch != socket_epoch ||
        after->stamp != backend_.current_stamp()) {
        return contain_fail(CredentialTrialStatus::epoch_changed);
    }

    const bool has_binding = [&] {
        for (const auto b : plan.credential_binding_digest) {
            if (b != 0) {
                return true;
            }
        }
        return false;
    }();
    const bool binding_ok = !has_binding ||
        (after->loaded_credential_binding == plan.credential_binding_digest &&
         after->stamp.credential_binding_digest == plan.credential_binding_digest);

    bool verified = after->guard_closed && after->ownership_verified && after->policy_and_routes_verified;
    if (enabled) {
        verified = verified && after->connection_present && after->loaded == plan.key && binding_ok &&
                   after->child.has_value() && after->peer_and_selectors_verified &&
                   after->child->ike_id != 0 && after->child->child_id != 0 &&
                   after->child->path.interface_id != 0 &&
                   after->child->path.inbound_spi != 0 && after->child->path.outbound_spi != 0 &&
                   after->kernel_path == after->child->path;
    } else {
        verified = verified && is_empty_observation(*after);
    }
    if (!verified) {
        return contain_fail(CredentialTrialStatus::verify_failed);
    }

    result.status = CredentialTrialStatus::verified;
    result.guard_contained = true;
    result.verified_stamp = after->stamp;
    return result;
}

CredentialRevokeStatus IpsecCredentialCoordinator::handle_revocation(
    const NetworkV2Plan& plan, const OperationWindow& window) {
    if (!backend_.close_guard(plan, window)) {
        backend_.cancel_wait();
        return CredentialRevokeStatus::guard_close_failed;
    }
    const auto obs = backend_.observe(plan, window);
    if (!obs || !obs->guard_closed || !obs->ownership_verified || obs->stamp.socket_epoch == 0) {
        backend_.cancel_wait();
        return CredentialRevokeStatus::need_daemon_restart;
    }
    const auto epoch = obs->stamp.socket_epoch;
    if (backend_.reconcile(*obs, window) != IpsecCommandResult::acknowledged ||
        vici_loader_.purge_keys(epoch, window) != IpsecCommandResult::acknowledged) {
        backend_.cancel_wait();
        return CredentialRevokeStatus::need_daemon_restart;
    }
    const auto cleared = backend_.observe(plan, window);
    if (!cleared || cleared->stamp.socket_epoch != epoch || !is_empty_observation(*cleared)) {
        backend_.cancel_wait();
        return CredentialRevokeStatus::need_daemon_restart;
    }
    return CredentialRevokeStatus::cleaned_under_guard;
}

CredentialRevokeStatus IpsecCredentialCoordinator::reconcile_after_restart(
    const NetworkV2Plan& plan, const OperationWindow& window) {
    backend_.cancel_wait();
    return handle_revocation(plan, window);
}

}  // namespace sbk::edge::net_agent
