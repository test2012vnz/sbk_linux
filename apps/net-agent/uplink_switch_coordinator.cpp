#include <sbk_edge/net_agent/uplink_switch_coordinator.hpp>

#include <nlohmann/json.hpp>

#include <utility>

namespace sbk::edge::net_agent {

UplinkSwitchCoordinator::UplinkSwitchCoordinator(
    UplinkFailoverController controller,
    UplinkRouteApplier& route_applier,
    VpnUplinkNotifier& vpn_notifier,
    AppUplinkNotifier& app_notifier)
    : controller_(std::move(controller)),
      route_applier_(route_applier),
      vpn_notifier_(vpn_notifier),
      app_notifier_(app_notifier) {}

SwitchOutcome UplinkSwitchCoordinator::ingest_health(
    const UplinkHealthSample& sample, std::uint64_t switch_complete_at_ms) {
    SwitchOutcome outcome{};
    std::lock_guard<std::mutex> lock(mutex_);

    const auto decision = controller_.evaluate_sample(sample);
    if (!decision.switch_required) {
        const auto snap = controller_.snapshot();
        outcome.uplink_epoch = snap.uplink_epoch;
        outcome.active_uplink_id = snap.active_uplink_id;
        outcome.vpn_guard_closed = snap.vpn_guard_closed;
        return outcome;
    }

    const auto switch_start_ms = sample.sampled_at_ms;
    const auto done_ms = switch_complete_at_ms >= switch_start_ms ? switch_complete_at_ms : switch_start_ms;
    const auto epoch = controller_.begin_switch(decision, switch_start_ms);
    outcome.switched = true;
    outcome.uplink_epoch = epoch;

    // 1. Always close VPN guard BEFORE touching any uplink route (zero plaintext window).
    const bool guard_closed = vpn_notifier_.close_vpn_guard_for_switch(epoch);
    controller_.set_vpn_guard_closed(guard_closed);
    outcome.vpn_guard_closed = guard_closed;
    if (!guard_closed) {
        // Fail closed: do not rewrite routes if VPN guard cannot be confirmed closed.
        controller_.complete_uplink_switch(epoch, std::nullopt, false, done_ms);
        return outcome;
    }

    // 2. Mark previous northbound TCP sessions invalid without touching LAN/polling.
    app_notifier_.invalidate_transport_sessions(epoch);

    // 3. Apply new uplink route/DNS or withdraw uplink routes when entering local-only.
    bool applied = false;
    std::optional<std::string_view> target;
    if (decision.to_uplink_id && !decision.to_uplink_id->empty()) {
        applied = route_applier_.apply_uplink_route_and_dns(*decision.to_uplink_id, epoch);
        if (applied) {
            target = *decision.to_uplink_id;
        } else {
            // Route apply failed: withdraw stale uplink routes and remain in local_only under guard.
            (void)route_applier_.withdraw_uplink_routes(epoch);
        }
    } else {
        (void)route_applier_.withdraw_uplink_routes(epoch);
    }

    controller_.complete_uplink_switch(epoch, target, applied, done_ms);
    vpn_notifier_.notify_uplink_changed(target, epoch);

    outcome.route_applied = applied;
    if (target) {
        outcome.active_uplink_id = std::string(*target);
    }
    return outcome;
}

bool UplinkSwitchCoordinator::on_vpn_ready(std::uint64_t uplink_epoch, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    return controller_.record_vpn_ready(uplink_epoch, now_ms);
}

bool UplinkSwitchCoordinator::on_app_recovered(std::uint64_t uplink_epoch, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    return controller_.record_app_recovered(uplink_epoch, now_ms);
}

NetworkStatusSnapshot UplinkSwitchCoordinator::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return controller_.snapshot();
}

std::string format_network_status_json(const NetworkStatusSnapshot& snapshot) {
    using Json = nlohmann::json;

    Json uplinks = Json::array();
    for (const auto& u : snapshot.uplinks) {
        uplinks.push_back({
            {"id", u.id},
            {"kind", std::string(to_string(u.kind))},
            {"priority", u.priority},
            {"enabled", u.enabled},
            {"active", u.active},
            {"state", std::string(to_string(u.state))},
            {"failure_layer", std::string(to_string(u.failure_layer))},
            {"health", {
                {"link_up", u.last_sample.link_up},
                {"ipv4_ready", u.last_sample.ipv4_ready},
                {"gateway_reachable", u.last_sample.gateway_reachable},
                {"dns_ok", u.last_sample.dns_ok},
                {"service_reachable", u.last_sample.service_reachable},
                {"sampled_at_ms", u.last_sample.sampled_at_ms},
            }},
            {"state_since_ms", u.state_since_ms},
            {"transitions", u.transitions},
        });
    }

    Json last_tx = nullptr;
    if (const auto& tx = snapshot.last_transition) {
        last_tx = {
            {"transition_id", tx->transition_id},
            {"uplink_epoch", tx->uplink_epoch},
            {"from_uplink_id", tx->from_uplink_id},
            {"to_uplink_id", tx->to_uplink_id},
            {"trigger_layer", std::string(to_string(tx->trigger_layer))},
            {"detect_ms", tx->detect_ms ? Json(*tx->detect_ms) : Json(nullptr)},
            {"uplink_switch_ms", tx->uplink_switch_ms ? Json(*tx->uplink_switch_ms) : Json(nullptr)},
            {"vpn_ready_ms", tx->vpn_ready_ms ? Json(*tx->vpn_ready_ms) : Json(nullptr)},
            {"app_recover_ms", tx->app_recover_ms ? Json(*tx->app_recover_ms) : Json(nullptr)},
            {"vpn_target_ms", tx->vpn_target_ms},
            {"vpn_within_target", tx->vpn_within_target()},
        };
    }

    const Json doc{
        {"revision", snapshot.revision},
        {"uplink_epoch", snapshot.uplink_epoch},
        {"mode", std::string(to_string(snapshot.mode))},
        {"active_uplink_id", snapshot.active_uplink_id ? Json(*snapshot.active_uplink_id) : Json(nullptr)},
        {"lan_preserved", snapshot.lan_preserved},
        {"lan_reset_count", snapshot.lan_reset_count},
        {"vpn_guard_closed", snapshot.vpn_guard_closed},
        {"vpn_ready", snapshot.vpn_ready},
        {"app_connected", snapshot.app_connected},
        {"uplinks", std::move(uplinks)},
        {"last_transition", std::move(last_tx)},
    };
    return doc.dump();
}

}  // namespace sbk::edge::net_agent
