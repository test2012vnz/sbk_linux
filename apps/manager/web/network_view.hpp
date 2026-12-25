#pragma once

#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/manager/web/hardware_capabilities.hpp>
#include <nlohmann/json.hpp>

namespace sbk::edge::manager::web {

[[nodiscard]] CapabilitiesResponse network_error(int status, const char* reason, unsigned version = 1);

class NetworkView final {
public:
    explicit NetworkView(const nlohmann::json& settings);
    [[nodiscard]] CapabilitiesResponse read(HardwareCapabilities& hardware,
        std::chrono::steady_clock::time_point deadline, unsigned version);
    void stop() noexcept { client_.stop(); }

private:
    ipc::manager_config::Client client_;
};

}
