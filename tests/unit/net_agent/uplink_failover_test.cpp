#include <sbk_edge/net_agent/uplink_switch_coordinator.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace sbk::edge::net_agent {
namespace {

using Json = nlohmann::json;

UplinkHealthSample make_sample(
    std::string id, std::uint64_t t_ms,
    bool link = true, bool ip = true, bool gw = true, bool dns = true, bool svc = true) {
    return UplinkHealthSample{std::move(id), link, ip, gw, dns, svc, t_ms};
}

class RecordingHooks final : public UplinkRouteApplier,
                             public VpnUplinkNotifier,
                             public AppUplinkNotifier {
public:
    bool fail_guard_close{false};
    bool fail_route_apply{false};
    std::vector<std::string> call_order;
    std::vector<std::uint64_t> invalidated_epochs;
    std::optional<std::string> last_applied_uplink;
    std::uint64_t withdraw_count{};
    // Simulates LAN/RS485 polling state; must remain completely untouched by uplink switches.
    std::uint64_t lan_reset_count{0};
    std::uint64_t active_lan_polling_generation{7};

    bool close_vpn_guard_for_switch(std::uint64_t next_epoch) override {
        call_order.push_back("close_guard:" + std::to_string(next_epoch));
        return !fail_guard_close;
    }

    void invalidate_transport_sessions(std::uint64_t uplink_epoch) override {
        call_order.push_back("invalidate_tcp:" + std::to_string(uplink_epoch));
        invalidated_epochs.push_back(uplink_epoch);
    }

    bool apply_uplink_route_and_dns(std::string_view uplink_id, std::uint64_t uplink_epoch) override {
        call_order.push_back("apply_route:" + std::string(uplink_id) + ":" + std::to_string(uplink_epoch));
        if (fail_route_apply) {
            return false;
        }
        last_applied_uplink = std::string(uplink_id);
        return true;
    }

    bool withdraw_uplink_routes(std::uint64_t uplink_epoch) override {
        call_order.push_back("withdraw_routes:" + std::to_string(uplink_epoch));
        ++withdraw_count;
        last_applied_uplink.reset();
        return true;
    }

    void notify_uplink_changed(
        std::optional<std::string_view> new_uplink_id, std::uint64_t uplink_epoch) override {
        call_order.push_back("notify_vpn:" +
            std::string(new_uplink_id.value_or("none")) + ":" + std::to_string(uplink_epoch));
    }
};

std::vector<UplinkDefinition> default_three_uplinks() {
    return {
        {"lte0", UplinkKind::cellular, 30, true},
        {"eth_wan", UplinkKind::ethernet_wan, 10, true},
        {"wifi0", UplinkKind::wifi_sta, 20, true},
    };
}

TEST(UplinkFailoverTest, ClassifiesAllFiveHealthLayersAndRejectsInvalidConfig) {
    EXPECT_EQ(make_sample("eth_wan", 1, false, true, true, true, true).failure_layer(),
              HealthFailureLayer::link_down);
    EXPECT_EQ(make_sample("eth_wan", 2, true, false, true, true, true).failure_layer(),
              HealthFailureLayer::no_ipv4);
    EXPECT_EQ(make_sample("eth_wan", 3, true, true, false, true, true).failure_layer(),
              HealthFailureLayer::gateway_unreachable);
    EXPECT_EQ(make_sample("eth_wan", 4, true, true, true, false, true).failure_layer(),
              HealthFailureLayer::dns_failed);
    EXPECT_EQ(make_sample("eth_wan", 5, true, true, true, true, false).failure_layer(true),
              HealthFailureLayer::service_unreachable);
    EXPECT_EQ(make_sample("eth_wan", 5, true, true, true, true, false).failure_layer(false),
              HealthFailureLayer::none);

    // Duplicate IDs or empty list are rejected.
    UplinkFailoverController dup({{"wan0", UplinkKind::ethernet_wan, 10, true},
                                  {"wan0", UplinkKind::cellular, 20, true}});
    EXPECT_FALSE(dup.valid());
    UplinkFailoverController empty({});
    EXPECT_FALSE(empty.valid());
}

TEST(UplinkFailoverTest, HysteresisPreventsFlapAndRespectsPriorityAndCooldown) {
    FailoverPolicy policy{};
    policy.fail_confirm_ms = 5000;
    policy.recover_confirm_ms = 10000;
    policy.switch_cooldown_ms = 15000;
    policy.preempt_higher_priority = true;

    RecordingHooks hooks;
    UplinkSwitchCoordinator coord(UplinkFailoverController(default_three_uplinks(), policy),
                                  hooks, hooks, hooks);

    // Bring both eth_wan (prio 10) and wifi0 (prio 20) healthy after recover_confirm_ms.
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 1000)).switched);
    EXPECT_FALSE(coord.ingest_health(make_sample("wifi0", 1000)).switched);
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 9000)).switched);
    const auto init_eth = coord.ingest_health(make_sample("eth_wan", 11000), 11050);
    ASSERT_TRUE(init_eth.switched);
    EXPECT_EQ(init_eth.active_uplink_id, "eth_wan");
    // wifi0 also becomes healthy at t=11000, but eth_wan has higher priority -> no switch.
    EXPECT_FALSE(coord.ingest_health(make_sample("wifi0", 11000)).switched);

    // Short DNS glitch on eth_wan (3s < 5s fail_confirm_ms) must NOT trigger failover.
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 20000, true, true, true, false, true)).switched);
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 23000, true, true, true, false, true)).switched);
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 24000, true, true, true, true, true)).switched);
    EXPECT_EQ(coord.status().active_uplink_id, "eth_wan");

    // Sustained gateway loss on eth_wan for 5000ms triggers emergency failover to wifi0.
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 30000, true, true, false, false, false)).switched);
    const auto sw = coord.ingest_health(
        make_sample("eth_wan", 35000, true, true, false, false, false), 35120);
    ASSERT_TRUE(sw.switched);
    EXPECT_EQ(sw.active_uplink_id, "wifi0");
    EXPECT_EQ(coord.status().last_transition->trigger_layer, HealthFailureLayer::gateway_unreachable);
    EXPECT_EQ(*coord.status().last_transition->detect_ms, 5000U);
    EXPECT_EQ(*coord.status().last_transition->uplink_switch_ms, 120U);

    // eth_wan flaps during recovery (6s < 10s recover_confirm_ms) -> must NOT preempt.
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 36000)).switched);
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 42000, false, false, false, false, false)).switched);
    EXPECT_EQ(coord.status().active_uplink_id, "wifi0");

    // eth_wan recovers cleanly for 10s (45000 -> 55000); cooldown (15s since 35120 = 50120) elapsed -> preempts!
    EXPECT_FALSE(coord.ingest_health(make_sample("eth_wan", 45000)).switched);
    const auto failback = coord.ingest_health(make_sample("eth_wan", 55000), 55080);
    ASSERT_TRUE(failback.switched);
    EXPECT_EQ(failback.active_uplink_id, "eth_wan");
}

TEST(UplinkFailoverTest, EnforcesGuardBeforeRoutePreservesLanAndMeasuresAllFourStages) {
    FailoverPolicy policy{};
    policy.fail_confirm_ms = 2000;
    policy.recover_confirm_ms = 2000;
    policy.vpn_recovery_target_ms = 60000;

    RecordingHooks hooks;
    UplinkSwitchCoordinator coord(UplinkFailoverController(default_three_uplinks(), policy),
                                  hooks, hooks, hooks);

    // Bring eth_wan and lte0 healthy.
    (void)coord.ingest_health(make_sample("eth_wan", 1000));
    (void)coord.ingest_health(make_sample("lte0", 1000));
    const auto up1 = coord.ingest_health(make_sample("eth_wan", 3000), 3100);
    ASSERT_TRUE(up1.switched);
    (void)coord.ingest_health(make_sample("lte0", 3000));
    EXPECT_TRUE(coord.on_vpn_ready(up1.uplink_epoch, 5100));
    EXPECT_TRUE(coord.on_app_recovered(up1.uplink_epoch, 5600));

    hooks.call_order.clear();
    // Fail eth_wan at service reachability layer -> switch to lte0.
    (void)coord.ingest_health(make_sample("eth_wan", 10000, true, true, true, true, false));
    const auto sw = coord.ingest_health(
        make_sample("eth_wan", 12000, true, true, true, true, false), 12250);
    ASSERT_TRUE(sw.switched);
    ASSERT_TRUE(sw.route_applied);
    EXPECT_EQ(sw.active_uplink_id, "lte0");
    EXPECT_GT(sw.uplink_epoch, up1.uplink_epoch);

    // Verify exact safety ordering: close VPN guard -> invalidate old TCP -> apply new route -> notify VPN.
    ASSERT_EQ(hooks.call_order.size(), 4U);
    EXPECT_EQ(hooks.call_order[0], "close_guard:2");
    EXPECT_EQ(hooks.call_order[1], "invalidate_tcp:2");
    EXPECT_EQ(hooks.call_order[2], "apply_route:lte0:2");
    EXPECT_EQ(hooks.call_order[3], "notify_vpn:lte0:2");

    // Stale VPN/app callbacks from previous epoch MUST be rejected.
    EXPECT_FALSE(coord.on_vpn_ready(up1.uplink_epoch, 15000));
    EXPECT_FALSE(coord.on_app_recovered(up1.uplink_epoch, 15000));

    // Fresh callbacks on epoch 2 complete all 4 stage measurements.
    EXPECT_TRUE(coord.on_vpn_ready(sw.uplink_epoch, 18250));
    EXPECT_TRUE(coord.on_app_recovered(sw.uplink_epoch, 19500));

    const auto snap = coord.status();
    EXPECT_TRUE(snap.lan_preserved);
    EXPECT_EQ(snap.lan_reset_count, 0U);
    EXPECT_EQ(hooks.lan_reset_count, 0U);
    EXPECT_EQ(hooks.active_lan_polling_generation, 7U);
    ASSERT_TRUE(snap.last_transition.has_value());
    EXPECT_EQ(*snap.last_transition->detect_ms, 2000U);
    EXPECT_EQ(*snap.last_transition->uplink_switch_ms, 250U);
    EXPECT_EQ(*snap.last_transition->vpn_ready_ms, 6000U);
    EXPECT_EQ(*snap.last_transition->app_recover_ms, 7500U);
    EXPECT_TRUE(snap.last_transition->vpn_within_target());

    // JSON output matches status contract cleanly.
    const auto parsed = Json::parse(format_network_status_json(snap));
    EXPECT_EQ(parsed.at("mode"), "online");
    EXPECT_EQ(parsed.at("active_uplink_id"), "lte0");
    EXPECT_TRUE(parsed.at("lan_preserved").get<bool>());
    EXPECT_EQ(parsed.at("lan_reset_count").get<std::uint64_t>(), 0U);
    EXPECT_EQ(parsed.at("last_transition").at("detect_ms").get<std::uint64_t>(), 2000U);
    EXPECT_EQ(parsed.at("last_transition").at("vpn_ready_ms").get<std::uint64_t>(), 6000U);
    EXPECT_TRUE(parsed.at("last_transition").at("vpn_within_target").get<bool>());
}

TEST(UplinkFailoverTest, EntersLocalOnlyWhenAllUplinksDownOrGuardCloseFails) {
    FailoverPolicy policy{};
    policy.fail_confirm_ms = 1000;
    policy.recover_confirm_ms = 1000;

    RecordingHooks hooks;
    UplinkSwitchCoordinator coord(
        UplinkFailoverController({{"eth_wan", UplinkKind::ethernet_wan, 10, true}}, policy),
        hooks, hooks, hooks);

    (void)coord.ingest_health(make_sample("eth_wan", 1000));
    const auto up = coord.ingest_health(make_sample("eth_wan", 2000), 2050);
    ASSERT_TRUE(up.switched);
    EXPECT_EQ(coord.status().mode, NetworkConnectivityMode::online);

    // Lose the only uplink -> enter local_only, withdraw uplink routes, LAN still preserved.
    (void)coord.ingest_health(make_sample("eth_wan", 5000, false, false, false, false, false));
    const auto down = coord.ingest_health(make_sample("eth_wan", 6000, false, false, false, false, false), 6050);
    ASSERT_TRUE(down.switched);
    EXPECT_FALSE(down.active_uplink_id.has_value());
    EXPECT_EQ(coord.status().mode, NetworkConnectivityMode::local_only);
    EXPECT_TRUE(coord.status().vpn_guard_closed);
    EXPECT_TRUE(coord.status().lan_preserved);
    EXPECT_EQ(hooks.withdraw_count, 1U);

    // If VPN guard fails to close on next switch, route MUST NOT be applied (fail-closed).
    hooks.fail_guard_close = true;
    hooks.call_order.clear();
    (void)coord.ingest_health(make_sample("eth_wan", 10000));
    const auto blocked = coord.ingest_health(make_sample("eth_wan", 11000), 11050);
    EXPECT_TRUE(blocked.switched);
    EXPECT_FALSE(blocked.route_applied);
    EXPECT_EQ(coord.status().mode, NetworkConnectivityMode::local_only);
    ASSERT_EQ(hooks.call_order.size(), 1U);
    EXPECT_EQ(hooks.call_order[0], "close_guard:3");
}

TEST(UplinkFailoverTest, CustomSitePriorityAndRouteApplyFailureFallbackToLocalOnly) {
    FailoverPolicy policy{};
    policy.fail_confirm_ms = 1000;
    policy.recover_confirm_ms = 1000;

    // Site overrides priority: cellular (5) preferred over ethernet (20).
    RecordingHooks hooks;
    UplinkSwitchCoordinator coord(
        UplinkFailoverController({
            {"eth_wan", UplinkKind::ethernet_wan, 20, true},
            {"lte0", UplinkKind::cellular, 5, true},
        }, policy),
        hooks, hooks, hooks);

    (void)coord.ingest_health(make_sample("eth_wan", 1000));
    (void)coord.ingest_health(make_sample("lte0", 1000));
    const auto up_eth = coord.ingest_health(make_sample("eth_wan", 2000), 2010);
    ASSERT_EQ(up_eth.active_uplink_id, "eth_wan");

    // Route apply failure on lte0 leaves gateway safely in local_only with withdrawn routes & closed guard.
    hooks.fail_route_apply = true;
    const auto failed_sw = coord.ingest_health(make_sample("lte0", 20000), 20050);
    EXPECT_TRUE(failed_sw.switched);
    EXPECT_FALSE(failed_sw.route_applied);
    EXPECT_EQ(coord.status().mode, NetworkConnectivityMode::local_only);
    EXPECT_EQ(hooks.withdraw_count, 1U);
}

TEST(UplinkFailoverTest, ConcurrentStatusReadsAndHealthIngestionAreRaceFree) {
    FailoverPolicy policy{};
    policy.fail_confirm_ms = 500;
    policy.recover_confirm_ms = 500;
    policy.switch_cooldown_ms = 500;

    RecordingHooks hooks;
    UplinkSwitchCoordinator coord(UplinkFailoverController(default_three_uplinks(), policy),
                                  hooks, hooks, hooks);

    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (std::uint64_t t = 1000; t <= 20000; t += 500) {
            const bool eth_ok = ((t / 2000) % 2) == 0;
            const auto res = coord.ingest_health(make_sample("eth_wan", t, eth_ok, eth_ok, eth_ok, eth_ok, eth_ok), t + 10);
            (void)coord.ingest_health(make_sample("wifi0", t), t + 10);
            if (res.switched && res.route_applied) {
                (void)coord.on_vpn_ready(res.uplink_epoch, t + 50);
                (void)coord.on_app_recovered(res.uplink_epoch, t + 100);
            }
        }
        done.store(true);
    });

    std::vector<std::thread> readers;
    for (int i = 0; i < 3; ++i) {
        readers.emplace_back([&] {
            while (!done.load()) {
                const auto snap = coord.status();
                const auto json = format_network_status_json(snap);
                EXPECT_FALSE(json.empty());
                EXPECT_TRUE(snap.lan_preserved);
                EXPECT_EQ(snap.lan_reset_count, 0U);
            }
        });
    }
    writer.join();
    for (auto& r : readers) {
        r.join();
    }
}

}  // namespace
}  // namespace sbk::edge::net_agent
