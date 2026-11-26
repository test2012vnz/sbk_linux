#pragma once
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/manager/config_owner.hpp>
#include <functional>

namespace sbk::edge::manager {
struct ConfigIpcOptions {
    std::function<std::shared_ptr<ConfigOwner>()> owner;
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::function<std::optional<AuthContext>(std::string_view principal, OwnerAction)> authorize;
};
[[nodiscard]] std::shared_ptr<ipc::manager_config::Handler> make_config_ipc_adapter(ConfigIpcOptions);
}
