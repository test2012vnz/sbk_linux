#pragma once

#include <sbk_edge/domain/hardware_registry.hpp>
#include <sbk_edge/ipc/manager_config/types.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <vector>

namespace sbk::edge::net_agent {

using Clock = std::chrono::steady_clock;

struct PortState {
    ipc::manager_config::EthernetRole role{ipc::manager_config::EthernetRole::disabled};
    decltype(ipc::manager_config::Ethernet::ipv4) ipv4;

    [[nodiscard]] bool operator==(const PortState&) const;
};

struct PortIntent {
    domain::EthernetPort binding;
    PortState desired;
};

using NetworkPlan = std::vector<PortIntent>;

[[nodiscard]] std::optional<NetworkPlan> build_network_plan(
    const domain::HardwareProfile&, const ipc::manager_config::Projection&);

struct NetworkV2Plan {
    NetworkPlan ethernet;
    ipc::manager_config::DeliveryKey key;
    config::NetworkPolicyV2 policy;
    std::array<unsigned char, 32> credential_binding_digest{};
};

[[nodiscard]] std::optional<NetworkV2Plan> build_network_v2_plan(
    const domain::HardwareProfile&, const ipc::manager_config::Delivery&);

struct OperationWindow {
    std::stop_token stop;
    Clock::time_point deadline;
    // Borrowed for this synchronous backend call. Null during rollback.
    const std::atomic<Clock::time_point>* lease_until{};
    std::stop_token shutdown;

    [[nodiscard]] bool live() const noexcept;
};

class NetworkChange {
public:
    virtual ~NetworkChange() = default;
    virtual bool write(const OperationWindow&) = 0;
    virtual bool verify(const OperationWindow&) = 0;
    // Restore the captured baseline and verify it. A failed write may have changed state.
    virtual bool restore(const OperationWindow&) = 0;
    [[nodiscard]] virtual std::chrono::milliseconds restore_budget() const noexcept { return std::chrono::seconds(1); }
};

using NetworkChanges = std::vector<std::unique_ptr<NetworkChange>>;

class IpsecLifecycle;
class IpsecTransaction;

class NetworkBackend {
public:
    virtual ~NetworkBackend() = default;
    // Capture and preflight the entire plan before any write. Calls obey the supplied window.
    virtual std::optional<NetworkChanges> prepare(const NetworkPlan&, const OperationWindow&) = 0;
    // A backend may compose the prepared ports into one topology-wide journal entry.
    virtual std::optional<NetworkChanges> assemble(const NetworkPlan&, NetworkChanges&&, const OperationWindow&);
    virtual bool verify(const NetworkChanges&, const OperationWindow&);
    // Immutable opt-in for a backend that can enforce the complete v2 policy.
    [[nodiscard]] virtual IpsecLifecycle* ipsec_lifecycle() noexcept { return nullptr; }
    // Mutable callbacks run on the same executor as prepare/write/restore.
    virtual void maintain(const OperationWindow&) {}
    // Bounded readback on the apply executor. The coordinator attaches the acknowledged version and sequence.
    [[nodiscard]] virtual bool observes_ipv4() const noexcept { return false; }
    virtual ipc::manager_config::NetworkObservation observe_ipv4(const OperationWindow&) { return {}; }
    // True for a verified open tunnel, false for a verified disabled tunnel.
    virtual std::optional<bool> observe_policy(const ipc::manager_config::Version&, const OperationWindow&) { return {}; }
    [[nodiscard]] virtual Clock::time_point maintenance_deadline() const noexcept { return Clock::time_point::max(); }
    virtual bool shutdown(const OperationWindow&) { return true; }
    [[nodiscard]] virtual std::chrono::milliseconds shutdown_budget() const noexcept { return std::chrono::seconds(1); }
    virtual void commit(const ipc::manager_config::Version&) noexcept {}
    // Run on the backend executor before each attempt to send an applied receipt.
    [[nodiscard]] virtual bool may_report_applied(const OperationWindow&) { return true; }
    // Concurrent veto for expiration or a new event observed after executor admission.
    [[nodiscard]] virtual bool report_is_current() const noexcept { return true; }
};

enum class ApplyStatus { applied, preflight_failed, write_failed, readback_failed, cancelled };
enum class RestoreStatus { not_needed, restored, failed, contained };

struct ApplyResult {
    ApplyResult();
    ~ApplyResult();
    ApplyResult(ApplyResult&&) noexcept;
    ApplyResult& operator=(ApplyResult&&) noexcept;

    ApplyStatus status{ApplyStatus::cancelled};
    RestoreStatus restore{RestoreStatus::not_needed};
    // Retained only until Manager acknowledges a successful terminal receipt.
    NetworkChanges undo;
    std::unique_ptr<IpsecTransaction> ipsec_undo;
};

[[nodiscard]] ApplyResult apply_network(const NetworkPlan&, NetworkBackend&, const OperationWindow&);
[[nodiscard]] ApplyResult apply_network(const NetworkV2Plan&, NetworkBackend&, const OperationWindow&);
[[nodiscard]] RestoreStatus restore_apply(ApplyResult&) noexcept;
[[nodiscard]] RestoreStatus restore_network(const NetworkChanges&) noexcept;

}  // namespace sbk::edge::net_agent
