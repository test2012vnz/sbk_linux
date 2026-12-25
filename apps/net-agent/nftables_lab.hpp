#pragma once

#include <sbk_edge/net_agent/linux_network_backend.hpp>

#include "dhcp_lab_client.hpp"
#include "firewall_policy.hpp"

#include <functional>

namespace sbk::edge::net_agent {

enum class FirewallCheck { ok, unavailable, mismatch };
inline constexpr std::string_view wan_boot_guard_table = "sbk_wan_boot_guard";
using VerifyBootGuard = std::function<bool(nlohmann::json)>;

struct FirewallGateTiming {
    std::chrono::seconds ttl;
    dhcp_lab::BootTime write_budget;
};

[[nodiscard]] std::optional<FirewallGateTiming> firewall_gate_timing(dhcp_lab::BootTime remaining) noexcept;

// Only called on the Linux backend executor. All kernel operations recheck the pinned lab namespace.
class NftablesLab final {
public:
    NftablesLab(const LabNamespace&, const FirewallLabConfig&);
    NftablesLab(const LabNamespace&, const std::filesystem::path& executable,
                const std::filesystem::path& library_directory, std::string_view xfrm_link = {},
                VerifyBootGuard = {});
    ~NftablesLab();

    const FirewallPolicy& policy() const noexcept;
    bool preflight(const OperationWindow&);
    bool fits(const CompiledFirewallPolicy&) const;
    bool stage(const CompiledFirewallPolicy&, const OperationWindow&);
    // A restarted lab owner may reclaim only the exact marker-owned closed guard.
    std::optional<std::vector<FirewallCidr>> adopt_closed_guard(const OperationWindow&);
    // Only for the lab supervisor after it has joined the old exclusive owner.
    [[nodiscard]] bool contain_crashed_owner(const OperationWindow&);
    bool install(const CompiledFirewallPolicy&, std::optional<dhcp_lab::BootTime>, const OperationWindow&,
                 bool provisional = true, const std::function<bool()>& after_replace = {});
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
