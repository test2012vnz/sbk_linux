#pragma once

#include <sbk_edge/net_agent/uplink_failover.hpp>

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::net_agent {

// Platform adapter applying default route/DNS strictly on the selected uplink.
// Contract: must NEVER reset or reconfigure LAN interfaces or RS485/Modbus polling paths.
class UplinkRouteApplier {
public:
    virtual ~UplinkRouteApplier() = default;
    [[nodiscard]] virtual bool apply_uplink_route_and_dns(
        std::string_view uplink_id, std::uint64_t uplink_epoch) = 0;
    [[nodiscard]] virtual bool withdraw_uplink_routes(std::uint64_t uplink_epoch) = 0;
};

// VPN coordinator hook: closes VPN guard before route change (zero plaintext window)
// and notifies strongSwan/IpsecLifecycle of the new uplink epoch.
class VpnUplinkNotifier {
public:
    virtual ~VpnUplinkNotifier() = default;
    [[nodiscard]] virtual bool close_vpn_guard_for_switch(std::uint64_t next_epoch) = 0;
    virtual void notify_uplink_changed(
        std::optional<std::string_view> new_uplink_id, std::uint64_t uplink_epoch) = 0;
};

// Northbound app hook: marks previous TCP sessions (MQTT/SCADA) invalid on uplink switch.
class AppUplinkNotifier {
public:
    virtual ~AppUplinkNotifier() = default;
    virtual void invalidate_transport_sessions(std::uint64_t uplink_epoch) = 0;
};

struct SwitchOutcome {
    bool switched{};
    bool route_applied{};
    bool vpn_guard_closed{};
    std::uint64_t uplink_epoch{};
    std::optional<std::string> active_uplink_id;
};

// Thread-safe coordinator combining UplinkFailoverController with route/VPN/app hooks.
class UplinkSwitchCoordinator final {
public:
    UplinkSwitchCoordinator(
        UplinkFailoverController controller,
        UplinkRouteApplier& route_applier,
        VpnUplinkNotifier& vpn_notifier,
        AppUplinkNotifier& app_notifier);

    [[nodiscard]] SwitchOutcome ingest_health(
        const UplinkHealthSample& sample,
        std::uint64_t switch_complete_at_ms = 0);

    [[nodiscard]] bool on_vpn_ready(std::uint64_t uplink_epoch, std::uint64_t now_ms);
    [[nodiscard]] bool on_app_recovered(std::uint64_t uplink_epoch, std::uint64_t now_ms);
    [[nodiscard]] NetworkStatusSnapshot status() const;

private:
    mutable std::mutex mutex_;
    UplinkFailoverController controller_;
    UplinkRouteApplier& route_applier_;
    VpnUplinkNotifier& vpn_notifier_;
    AppUplinkNotifier& app_notifier_;
};

// Formats a secret-free JSON status payload suitable for Manager/Web/diagnostics.
[[nodiscard]] std::string format_network_status_json(const NetworkStatusSnapshot& snapshot);

}  // namespace sbk::edge::net_agent
