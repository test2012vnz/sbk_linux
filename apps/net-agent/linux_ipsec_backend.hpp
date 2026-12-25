#pragma once

#include "dhcp_lab_client.hpp"

#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>
#include <sbk_edge/net_agent/linux_network_backend.hpp>

#include <functional>

namespace sbk::edge::net_agent {

struct VerifiedWanLease {
    int ifindex{};
    platform::linux_net::Ipv4Prefix address;
    dhcp_lab::BootTime deadline;
};

class LinuxIpsecBackend final : public IpsecBackend {
public:
    using WanLeaseReader = std::function<std::optional<VerifiedWanLease>(const platform::linux_net::NetworkState&)>;

    LinuxIpsecBackend(const LabNamespace&, IpsecLabConfig, WanLeaseReader);
    ~LinuxIpsecBackend() override;

    IpsecLifecycle& lifecycle() noexcept { return lifecycle_; }
    bool close_guard(const NetworkV2Plan&, const OperationWindow&) override;
    std::optional<IpsecObservation> observe(const NetworkV2Plan&, const OperationWindow&) override;
    IpsecCommandResult reconcile(const IpsecObservation&, const OperationWindow&) override;
    IpsecCommandResult configure(const NetworkV2Plan&, std::uint64_t, const OperationWindow&) override;
    IpsecCommandResult initiate(std::uint64_t, const OperationWindow&) override;
    void restore_lan(const OperationWindow&) override;
    void cancel_wait() noexcept override;
    [[nodiscard]] IpsecObservationStamp current_stamp() const noexcept override;
    [[nodiscard]] Clock::time_point report_deadline(IpsecObservationStamp) const noexcept override;

    void commit(const ipc::manager_config::Version&) noexcept;
    [[nodiscard]] std::optional<bool> observe_committed(const ipc::manager_config::Version&, const OperationWindow&);
    void maintain(const OperationWindow&);
    [[nodiscard]] bool withdraw_wan(const OperationWindow&);
    [[nodiscard]] dhcp_lab::BootTime report_cutoff() const noexcept;
    [[nodiscard]] Clock::time_point maintenance_deadline() const noexcept;
    [[nodiscard]] bool shutdown(const OperationWindow&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    IpsecLifecycle lifecycle_;
};

}  // namespace sbk::edge::net_agent
