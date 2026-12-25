#pragma once

#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <filesystem>

namespace sbk::edge::manager {

struct WanWorkflowFence {
    std::shared_ptr<const AdmissionLease> lease;
    std::chrono::steady_clock::time_point expires;
    std::optional<std::string> factory_network_sha256{};
};

// The composition owns the site participant and opens a private journal directory.
class WanWorkflow final {
public:
    WanWorkflow(const std::filesystem::path&, std::shared_ptr<const OwnerAuthority>,
        std::shared_ptr<const domain::HardwareProfile>, AuthContext read_context, AuthContext site_context, bool schema2,
        std::optional<WanWorkflowFence> = {});
    ~WanWorkflow();
    [[nodiscard]] std::shared_ptr<const OwnerAuthority> authority() const;
    void start(std::shared_ptr<ConfigOwner>, ParticipantSession site);
    void stop() noexcept;
    void observe(std::shared_ptr<const ipc::manager_config::NetworkObservation>) noexcept;
    [[nodiscard]] bool baseline_verified(const OwnerView&) const;
    [[nodiscard]] std::optional<ipc::manager_config::Payload> request(
        const ipc::manager_config::WanOperationRequest&, std::chrono::steady_clock::time_point);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}
