#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::net_agent {

enum class UplinkKind {
    ethernet_wan,
    wifi_sta,
    cellular,
};

[[nodiscard]] constexpr std::string_view to_string(UplinkKind kind) noexcept {
    switch (kind) {
        case UplinkKind::ethernet_wan: return "ethernet_wan";
        case UplinkKind::wifi_sta: return "wifi_sta";
        case UplinkKind::cellular: return "cellular";
    }
    return "unknown";
}

// 5-layer health check classification per section 4.4 of the architecture plan.
enum class HealthFailureLayer {
    none,
    link_down,
    no_ipv4,
    gateway_unreachable,
    dns_failed,
    service_unreachable,
};

[[nodiscard]] constexpr std::string_view to_string(HealthFailureLayer layer) noexcept {
    switch (layer) {
        case HealthFailureLayer::none: return "none";
        case HealthFailureLayer::link_down: return "link_down";
        case HealthFailureLayer::no_ipv4: return "no_ipv4";
        case HealthFailureLayer::gateway_unreachable: return "gateway_unreachable";
        case HealthFailureLayer::dns_failed: return "dns_failed";
        case HealthFailureLayer::service_unreachable: return "service_unreachable";
    }
    return "unknown";
}

enum class UplinkState {
    unavailable,
    degraded,
    recovering,
    healthy,
};

[[nodiscard]] constexpr std::string_view to_string(UplinkState state) noexcept {
    switch (state) {
        case UplinkState::unavailable: return "unavailable";
        case UplinkState::degraded: return "degraded";
        case UplinkState::recovering: return "recovering";
        case UplinkState::healthy: return "healthy";
    }
    return "unknown";
}

enum class NetworkConnectivityMode {
    online,
    degraded_switching,
    local_only,
};

[[nodiscard]] constexpr std::string_view to_string(NetworkConnectivityMode mode) noexcept {
    switch (mode) {
        case NetworkConnectivityMode::online: return "online";
        case NetworkConnectivityMode::degraded_switching: return "degraded_switching";
        case NetworkConnectivityMode::local_only: return "local_only";
    }
    return "unknown";
}

struct UplinkDefinition {
    std::string id;
    UplinkKind kind{UplinkKind::ethernet_wan};
    // Lower numeric value means higher priority (default: ethernet=10, wifi=20, cellular=30).
    std::uint32_t priority{10};
    bool enabled{true};
};

struct UplinkHealthSample {
    std::string uplink_id;
    bool link_up{};
    bool ipv4_ready{};
    bool gateway_reachable{};
    bool dns_ok{};
    bool service_reachable{};
    std::uint64_t sampled_at_ms{};

    [[nodiscard]] HealthFailureLayer failure_layer(bool require_service = true) const noexcept {
        if (!link_up) {
            return HealthFailureLayer::link_down;
        }
        if (!ipv4_ready) {
            return HealthFailureLayer::no_ipv4;
        }
        if (!gateway_reachable) {
            return HealthFailureLayer::gateway_unreachable;
        }
        if (!dns_ok) {
            return HealthFailureLayer::dns_failed;
        }
        if (require_service && !service_reachable) {
            return HealthFailureLayer::service_unreachable;
        }
        return HealthFailureLayer::none;
    }

    [[nodiscard]] bool healthy(bool require_service = true) const noexcept {
        return failure_layer(require_service) == HealthFailureLayer::none;
    }
};

struct FailoverPolicy {
    std::uint64_t fail_confirm_ms{5000};
    std::uint64_t recover_confirm_ms{15000};
    std::uint64_t switch_cooldown_ms{10000};
    std::uint64_t vpn_recovery_target_ms{60000};
    bool preempt_higher_priority{true};
    bool require_service_reachability{true};

    [[nodiscard]] bool valid() const noexcept {
        return fail_confirm_ms > 0 && recover_confirm_ms > 0 && vpn_recovery_target_ms > 0;
    }
};

struct FailoverStageTimings {
    std::uint64_t transition_id{};
    std::uint64_t uplink_epoch{};
    std::string from_uplink_id;
    std::string to_uplink_id;
    HealthFailureLayer trigger_layer{HealthFailureLayer::none};
    std::uint64_t fault_detected_at_ms{};
    std::uint64_t switch_started_at_ms{};
    std::optional<std::uint64_t> detect_ms;
    std::optional<std::uint64_t> uplink_switch_ms;
    std::optional<std::uint64_t> vpn_ready_ms;
    std::optional<std::uint64_t> app_recover_ms;
    std::uint64_t vpn_target_ms{60000};

    [[nodiscard]] bool vpn_within_target() const noexcept {
        return vpn_ready_ms.has_value() && *vpn_ready_ms <= vpn_target_ms;
    }
};

struct UplinkStatusEntry {
    std::string id;
    UplinkKind kind{UplinkKind::ethernet_wan};
    std::uint32_t priority{};
    bool enabled{true};
    bool active{};
    UplinkState state{UplinkState::unavailable};
    HealthFailureLayer failure_layer{HealthFailureLayer::link_down};
    UplinkHealthSample last_sample{};
    std::uint64_t state_since_ms{};
    std::uint64_t transitions{};
};

struct NetworkStatusSnapshot {
    std::uint64_t revision{};
    std::uint64_t uplink_epoch{};
    NetworkConnectivityMode mode{NetworkConnectivityMode::local_only};
    std::optional<std::string> active_uplink_id;
    bool lan_preserved{true};
    std::uint64_t lan_reset_count{};
    bool vpn_guard_closed{};
    bool vpn_ready{};
    bool app_connected{};
    std::vector<UplinkStatusEntry> uplinks;
    std::optional<FailoverStageTimings> last_transition;
};

struct FailoverDecision {
    bool switch_required{};
    bool entered_local_only{};
    bool emergency_failover{};
    std::optional<std::string> from_uplink_id;
    std::optional<std::string> to_uplink_id;
    HealthFailureLayer trigger_layer{HealthFailureLayer::none};
    std::uint64_t fault_started_at_ms{};
    std::uint64_t detect_ms{};
};

// Pure monotonic-clock uplink health & failover state machine.
// Keeps stable logical uplink IDs, applies fail/recover hysteresis and switch cooldown,
// and measures per-stage recovery timings without touching LAN state.
class UplinkFailoverController final {
public:
    UplinkFailoverController(std::vector<UplinkDefinition> uplinks, FailoverPolicy policy = {});

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] const FailoverPolicy& policy() const noexcept { return policy_; }

    [[nodiscard]] FailoverDecision evaluate_sample(const UplinkHealthSample& sample);

    // Records transition lifecycle milestones for accurate 4-stage timing measurement.
    [[nodiscard]] std::uint64_t begin_switch(const FailoverDecision& decision, std::uint64_t now_ms);
    void complete_uplink_switch(
        std::uint64_t uplink_epoch,
        std::optional<std::string_view> new_active_uplink,
        bool route_applied,
        std::uint64_t now_ms);
    void set_vpn_guard_closed(bool closed) noexcept;
    [[nodiscard]] bool record_vpn_ready(std::uint64_t uplink_epoch, std::uint64_t now_ms);
    [[nodiscard]] bool record_app_recovered(std::uint64_t uplink_epoch, std::uint64_t now_ms);

    [[nodiscard]] NetworkStatusSnapshot snapshot() const;

private:
    struct TrackedUplink {
        UplinkDefinition def;
        UplinkState state{UplinkState::unavailable};
        HealthFailureLayer failure_layer{HealthFailureLayer::link_down};
        UplinkHealthSample last_sample{};
        bool has_sample{};
        std::uint64_t state_since_ms{};
        std::optional<std::uint64_t> fault_started_ms;
        std::optional<std::uint64_t> recover_started_ms;
        std::uint64_t transitions{};
    };

    [[nodiscard]] TrackedUplink* find_uplink(std::string_view id) noexcept;
    [[nodiscard]] const TrackedUplink* best_healthy_uplink() const noexcept;

    FailoverPolicy policy_;
    std::vector<TrackedUplink> uplinks_;
    bool valid_{};
    std::uint64_t revision_{1};
    std::uint64_t uplink_epoch_{0};
    std::uint64_t transition_seq_{0};
    std::optional<std::uint64_t> last_switch_completed_ms_;
    std::optional<std::string> active_uplink_id_;
    NetworkConnectivityMode mode_{NetworkConnectivityMode::local_only};
    bool vpn_guard_closed_{false};
    bool vpn_ready_{false};
    bool app_connected_{false};
    std::optional<FailoverStageTimings> last_transition_;
};

}  // namespace sbk::edge::net_agent
