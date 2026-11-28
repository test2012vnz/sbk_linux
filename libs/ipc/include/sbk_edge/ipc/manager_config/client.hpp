#pragma once
#include <sbk_edge/ipc/manager_config/types.hpp>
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
};
class Client final {
public:
    explicit Client(ClientOptions);
    ~Client();
    [[nodiscard]] Result<Message> call(Payload, std::chrono::steady_clock::time_point deadline, bool liveness = false);
    void stop() noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
