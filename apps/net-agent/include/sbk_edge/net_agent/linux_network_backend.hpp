#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>
#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <functional>
#include <string_view>

namespace sbk::edge::net_agent {

namespace production { class PhysicalEthernet; }

enum class LabLinkMode { veth, qemu_virtio };

struct LabNamespace {
    platform::linux_net::NamespaceId target, supervisor;
    std::string tag;
    LabLinkMode link_mode{LabLinkMode::veth};
    std::shared_ptr<const production::PhysicalEthernet> physical{};
};

struct LinuxLabHooks {
    std::function<void(std::string_view)> preflight_rejected;
    // Optional fixture fault point after a kernel ACK, with undo already recorded.
    std::function<bool(const OperationWindow&)> after_ack;
    std::function<void(std::string_view, std::uint64_t, int)> lease_event{};
    std::function<bool(const OperationWindow&)> after_dns{};
    std::function<void()> snapshot_read{};
    std::function<bool()> reap_ready{};
    std::function<bool()> cleanup_ready{};
    std::function<void(const OperationWindow&)> after_verify{};
    std::function<bool(std::string_view, std::string_view, const OperationWindow&)> after_firewall{};
};

struct DhcpLabConfig {
    int upstream_namespace_fd{-1};
    int upstream_link_index{};
    std::filesystem::path client, hook, resolver_directory;
};

struct FirewallLabConfig {
    std::filesystem::path policy, binary, library_directory;
};

enum class IpsecLabCheck { vici_readback, vici_connection, vpn_rules_replaced, vpn_rules_activated };

struct IpsecLabConfig {
    std::filesystem::path socket, nft, nft_library_directory;
    std::string credential_ref, trust_ref;
    std::filesystem::path certificate, authority;
    std::uint32_t interface_id{};
    std::function<void(std::string_view)> fault{};
    // Fixture fault points. The default path checks the real kernel and daemon.
    std::function<bool(IpsecLabCheck)> allow_check{};
    int managed_daemon_pid{}, managed_daemon_pidfd{-1};
    // Owner transition after the replacement closed policy has been read back.
    std::function<bool(const OperationWindow&)> hand_over_boot_guard{};
    std::function<bool(nlohmann::json)> verify_boot_guard{};
};

class LinuxNetworkBackend final : public NetworkBackend {
public:
    explicit LinuxNetworkBackend(LabNamespace, LinuxLabHooks = {}, std::optional<DhcpLabConfig> = {},
                                 std::optional<FirewallLabConfig> = {}, std::optional<IpsecLabConfig> = {});
    ~LinuxNetworkBackend() override;
    std::optional<NetworkChanges> prepare(const NetworkPlan&, const OperationWindow&) override;
    std::optional<NetworkChanges> assemble(const NetworkPlan&, NetworkChanges&&, const OperationWindow&) override;
    bool verify(const NetworkChanges&, const OperationWindow&) override;
    [[nodiscard]] IpsecLifecycle* ipsec_lifecycle() noexcept override;
    void maintain(const OperationWindow&) override;
    [[nodiscard]] bool observes_ipv4() const noexcept override { return true; }
    ipc::manager_config::NetworkObservation observe_ipv4(const OperationWindow&) override;
    std::optional<bool> observe_policy(const ipc::manager_config::Version&, const OperationWindow&) override;
    [[nodiscard]] Clock::time_point maintenance_deadline() const noexcept override;
    bool shutdown(const OperationWindow&) override;
    [[nodiscard]] std::chrono::milliseconds shutdown_budget() const noexcept override;
    void commit(const ipc::manager_config::Version&) noexcept override;
    [[nodiscard]] bool may_report_applied(const OperationWindow&) override;
    [[nodiscard]] bool report_is_current() const noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::net_agent
