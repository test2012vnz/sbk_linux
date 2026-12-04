#pragma once

#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/manager/config_owner.hpp>
#include <chrono>
#include <cstddef>
#include <functional>

namespace sbk::edge::manager {
inline constexpr std::size_t config_branch_ipc_write_limit=4;
inline constexpr std::size_t config_branch_ipc_query_limit=8;
struct ConfigBranchIpcOptions {
    // Socket-thread callbacks: local, bounded, non-reentrant, without I/O.
    // Composition must stop/drain owners outside this thread before destroying
    // providers. The serial owner still authorizes every native operation.
    std::function<std::shared_ptr<ConfigOwner>()> owner;
    std::function<std::optional<AuthContext>(std::string_view,OwnerAction)> authorize;
    std::shared_ptr<ipc::manager_config::Handler> fallback{};
    std::chrono::milliseconds execution_window{storage::config_branch_prepare_max_window};
};
// One socket-owner thread per handler; closed() is not native-job cancellation.
[[nodiscard]] std::shared_ptr<ipc::manager_config::Handler> make_config_branch_ipc_adapter(ConfigBranchIpcOptions);
} // namespace sbk::edge::manager
