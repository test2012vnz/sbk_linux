#pragma once
#include <sbk_edge/ipc/manager_config/types.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <chrono>
#include <filesystem>
#include <memory>

namespace sbk::edge::ipc::manager_config {
struct ClientOptions {
    std::filesystem::path directory, secret_key, public_key, server_key;
    std::shared_ptr<const platform::linux::HostClockSource> clock;
    std::vector<std::string> required_features;
    // Callers opt in only when their consumer can handle the v2 policy.
    bool offer_network_v2{};
    // Raises the pre-connect receive cap and offers credential delivery. The
    // server still requires the peer's credential_consumer role.
    bool offer_credential_delivery{};
    bool offer_polling{};
    bool offer_time{};
    bool offer_config_catalog{};
    bool offer_archive_catalog{};
    bool offer_time_policy_catalog{};
    bool offer_storage_inventory{};
    bool offer_config_branches{};
    bool offer_source_maintenance{};
    bool offer_polling_v2{};
    bool offer_mx05_alarms{};
    bool offer_network_observation{};
    bool offer_wan_operation{};
    bool offer_network_policy_proof{};
};
class Client final {
public:
    explicit Client(ClientOptions);
    ~Client();
    [[nodiscard]] Result<Message> call(Payload, std::chrono::steady_clock::time_point deadline, bool liveness = false);
    [[nodiscard]] CredentialBundleCall get_credential_bundle(
        CredentialBundleRequest, std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] Result<Message> acknowledge_credential_bundle(
        CredentialBundleDelivery&, std::chrono::steady_clock::time_point deadline);
    void stop() noexcept;
    [[nodiscard]] ClockFailure clock_failure() const noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
