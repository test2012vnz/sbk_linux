#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>

namespace sbk::edge::net_agent {
namespace {

bool empty(const IpsecObservation& state) {
    return !state.connection_present && !state.negotiating && !state.loaded && !state.child && !state.kernel_path;
}

bool has_nonzero_binding(const std::array<unsigned char, 32>& digest) noexcept {
    for (const auto b : digest) {
        if (b != 0) {
            return true;
        }
    }
    return false;
}

bool verified_child(const IpsecObservation& state) {
    if (!state.child) { return !state.kernel_path; }
    const auto& child = *state.child;
    return state.peer_and_selectors_verified && child.ike_id != 0 && child.child_id != 0 &&
        child.path.interface_id != 0 && child.path.inbound_spi != 0 && child.path.outbound_spi != 0 &&
        state.kernel_path == child.path;
}

}  // namespace

std::unique_ptr<IpsecTransaction> IpsecLifecycle::begin(const NetworkV2Plan& plan) {
    auto transaction = std::unique_ptr<IpsecTransaction>(new IpsecTransaction(backend_, plan));
    v2_started_ = true;
    return transaction;
}

IpsecTransaction::IpsecTransaction(IpsecBackend& backend, const NetworkV2Plan& plan) : backend_(backend), plan_(plan) {}

bool IpsecTransaction::close(const OperationWindow& window) {
    return window.live() && backend_.close_guard(plan_, window) && window.live();
}

std::optional<IpsecObservation> IpsecTransaction::observe(const OperationWindow& window) {
    if (!window.live()) { return {}; }
    auto state = backend_.observe(plan_, window);
    if (!window.live() || !state || !state->guard_closed || !state->ownership_verified ||
        state->stamp.socket_epoch == 0 || state->stamp != backend_.current_stamp() ||
        (socket_epoch_ != 0 && state->stamp.socket_epoch != socket_epoch_)) { return {}; }
    return state;
}

bool IpsecTransaction::epoch_live(const OperationWindow& window) const noexcept {
    return window.live() && socket_epoch_ != 0 && backend_.current_stamp().socket_epoch == socket_epoch_;
}

bool IpsecTransaction::reconcile(const OperationWindow& window) {
    const auto before = observe(window);
    if (!before) { return false; }
    socket_epoch_ = before->stamp.socket_epoch;
    if (backend_.reconcile(*before, window) != IpsecCommandResult::acknowledged) { return false; }
    const auto cleared = observe(window);
    return cleared && empty(*cleared);
}

bool IpsecTransaction::configure(const OperationWindow& window) {
    if (!epoch_live(window) || backend_.configure(plan_, socket_epoch_, window) != IpsecCommandResult::acknowledged ||
        !epoch_live(window)) {
        return false;
    }
    const bool enabled = plan_.policy.ipsec && plan_.policy.ipsec->enabled;
    return !enabled || (backend_.initiate(socket_epoch_, window) == IpsecCommandResult::acknowledged && epoch_live(window));
}

bool IpsecTransaction::verify(const OperationWindow& window) {
    verified_ = {};
    if (!epoch_live(window)) { return false; }
    const auto state = observe(window);
    if (!state || !state->policy_and_routes_verified) { return false; }
    const bool enabled = plan_.policy.ipsec && plan_.policy.ipsec->enabled;
    const bool binding_ok = !has_nonzero_binding(plan_.credential_binding_digest) ||
        (state->loaded_credential_binding == plan_.credential_binding_digest &&
         state->stamp.credential_binding_digest == plan_.credential_binding_digest);
    if (enabled ? (!state->connection_present || state->loaded != plan_.key || !binding_ok || !verified_child(*state))
                : !empty(*state)) {
        return false;
    }
    verified_ = state->stamp;
    return true;
}

Clock::time_point IpsecTransaction::report_deadline() const noexcept {
    return verified_.socket_epoch != 0 ? backend_.report_deadline(verified_) : Clock::time_point{};
}

bool IpsecTransaction::contain(const OperationWindow& window) noexcept {
    bool closed{};
    try { closed = close(window); }
    catch (...) {}
    backend_.cancel_wait();
    verified_ = {};
    return closed;
}

void IpsecTransaction::restore_lan(const OperationWindow& window) noexcept {
    try { backend_.restore_lan(window); }
    catch (...) {}
}

}  // namespace sbk::edge::net_agent
