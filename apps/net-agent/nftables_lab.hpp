#pragma once

#include <sbk_edge/net_agent/linux_network_backend.hpp>

#include "dhcp_lab_client.hpp"
#include "firewall_policy.hpp"

namespace sbk::edge::net_agent {

enum class FirewallCheck { ok, unavailable, mismatch };

// Only called on the Linux backend executor. All kernel operations recheck the pinned lab namespace.
class NftablesLab final {
public:
    NftablesLab(const LabNamespace&, const FirewallLabConfig&);
    ~NftablesLab();

    const FirewallPolicy& policy() const noexcept;
    bool preflight(const OperationWindow&);
    bool fits(const CompiledFirewallPolicy&) const;
    bool stage(const CompiledFirewallPolicy&, const OperationWindow&);
    bool install(const CompiledFirewallPolicy&, std::optional<dhcp_lab::BootTime>, const OperationWindow&, bool provisional = true);
    FirewallCheck close(const OperationWindow&);
    bool remove_closed(const OperationWindow&);
    bool verify(const OperationWindow&, bool live_gate = true);
    FirewallCheck refresh(std::optional<dhcp_lab::BootTime>, const OperationWindow&);
    bool has_rules() const noexcept;
    Clock::time_point refresh_due() const noexcept;
    dhcp_lab::BootTime report_cutoff() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::net_agent
