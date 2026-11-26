#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>
#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <filesystem>
#include <string_view>

namespace sbk::edge::net_agent {

struct LabNamespace {
    platform::linux_net::NamespaceId target, supervisor;
    std::string tag;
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

class LinuxNetworkBackend final : public NetworkBackend {
public:
    explicit LinuxNetworkBackend(LabNamespace, LinuxLabHooks = {}, std::optional<DhcpLabConfig> = {},
                                 std::optional<FirewallLabConfig> = {});
    ~LinuxNetworkBackend() override;
    std::optional<NetworkChanges> prepare(const NetworkPlan&, const OperationWindow&) override;
    std::optional<NetworkChanges> assemble(const NetworkPlan&, NetworkChanges&&, const OperationWindow&) override;
    bool verify(const NetworkChanges&, const OperationWindow&) override;
    void maintain(const OperationWindow&) override;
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
