#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>

#include <array>
#include <cstdint>

namespace sbk::edge::net_agent {

struct IpsecObservationStamp {
    std::uint64_t socket_epoch{};
    std::uint64_t generation{};
    std::array<unsigned char, 32> credential_binding_digest{};
    bool operator==(const IpsecObservationStamp&) const = default;
};

struct IpsecPath {
    std::uint32_t interface_id{}, inbound_spi{}, outbound_spi{};
    bool operator==(const IpsecPath&) const = default;
};

struct IpsecChild {
    std::uint64_t ike_id{}, child_id{};
    IpsecPath path;
};

struct IpsecObservation {
    IpsecObservationStamp stamp;
    bool guard_closed{};
    // Complete view of this agent's scope, including objects of uncertain origin.
    bool ownership_verified{};
    bool connection_present{}, negotiating{};
    std::optional<ipc::manager_config::DeliveryKey> loaded;
    std::optional<IpsecChild> child;
    std::optional<IpsecPath> kernel_path;
    // Match against the supplied plan, including policy and peer underlay.
    bool policy_and_routes_verified{}, peer_and_selectors_verified{};
    // Verified credential binding digest for VP03 credential-only rotation.
    std::array<unsigned char, 32> loaded_credential_binding{};
};

enum class IpsecCommandResult { acknowledged, rejected, indeterminate };

class IpsecBackend {
public:
    virtual ~IpsecBackend() = default;

    // Run only on the network executor, with at most one command outstanding.
    // Verify closed VPN admission and keep the union of previous and candidate
    // protected prefixes blocked against plaintext. No VICI dependency.
    virtual bool close_guard(const NetworkV2Plan&, const OperationWindow&) = 0;
    virtual std::optional<IpsecObservation> observe(const NetworkV2Plan&, const OperationWindow&) = 0;
    // Use only freshly observed, owned IDs in this socket epoch. Success is a
    // barrier against earlier attempts, even if the first observation was empty.
    virtual IpsecCommandResult reconcile(const IpsecObservation&, const OperationWindow&) = 0;
    // Apply the complete v2 policy under guard, including route/XFRM and (when
    // enabled) load. The loaded key in observe requires an ACK in this epoch.
    virtual IpsecCommandResult configure(const NetworkV2Plan&, std::uint64_t socket_epoch,
                                          const OperationWindow&) = 0;
    virtual IpsecCommandResult initiate(std::uint64_t socket_epoch, const OperationWindow&) = 0;
    // Called after the closed guard and restored port journal have been verified.
    virtual void restore_lan(const OperationWindow&) {}
    // Drop the client wait and invalidate the socket epoch. Daemon work may continue.
    virtual void cancel_wait() noexcept = 0;
    // Coherent and safe for concurrent receipt veto. Invalidate on any observed
    // input change that can invalidate the readback, including a disconnected socket.
    [[nodiscard]] virtual IpsecObservationStamp current_stamp() const noexcept = 0;
    [[nodiscard]] virtual Clock::time_point report_deadline(IpsecObservationStamp stamp) const noexcept {
        return current_stamp() == stamp ? Clock::time_point::max() : Clock::time_point{};
    }
};

class IpsecTransaction;

class IpsecLifecycle final {
public:
    explicit IpsecLifecycle(IpsecBackend& backend, bool require_v2 = false) : backend_(backend), v2_started_(require_v2) {}

    [[nodiscard]] bool permits_legacy() const noexcept { return !v2_started_; }
    [[nodiscard]] std::unique_ptr<IpsecTransaction> begin(const NetworkV2Plan&);

private:
    IpsecBackend& backend_;
    bool v2_started_{};
};

class IpsecTransaction final {
public:
    [[nodiscard]] bool close(const OperationWindow&);
    [[nodiscard]] bool reconcile(const OperationWindow&);
    [[nodiscard]] bool configure(const OperationWindow&);
    [[nodiscard]] bool verify(const OperationWindow&);
    [[nodiscard]] Clock::time_point report_deadline() const noexcept;
    [[nodiscard]] bool contain(const OperationWindow&) noexcept;
    void restore_lan(const OperationWindow&) noexcept;

private:
    friend class IpsecLifecycle;
    IpsecTransaction(IpsecBackend&, const NetworkV2Plan&);

    [[nodiscard]] std::optional<IpsecObservation> observe(const OperationWindow&);
    [[nodiscard]] bool epoch_live(const OperationWindow&) const noexcept;

    IpsecBackend& backend_;
    const NetworkV2Plan plan_;
    std::uint64_t socket_epoch_{};
    IpsecObservationStamp verified_{};
};

}  // namespace sbk::edge::net_agent
