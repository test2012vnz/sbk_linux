#pragma once
#include <sbk_edge/manager/polling_owner.hpp>
#include <sbk_edge/manager/time_owner.hpp>
#include <functional>

namespace sbk::edge::manager {
struct ConfigCatalogIpcOptions {
    // Providers/policy run locally on the socket-owner thread, bounded,
    // non-reentrant and without I/O.
    // Deployment owns service lifetime: stop/drain before destroying an owner.
    std::function<std::shared_ptr<ConfigOwner>()> primary;
    std::function<std::shared_ptr<PollingConfigOwner>()> polling;
    std::function<std::optional<AuthContext>(std::string_view, ipc::manager_config::CatalogOwner)> authorize;
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::shared_ptr<ipc::manager_config::Handler> fallback{};
    std::function<std::shared_ptr<development::TimeOwner>()> time{};
    // Resolver runs on the socket thread; the owned lease is queried by the
    // worker and must be thread-safe/bounded, without calling this resolver.
    std::function<std::shared_ptr<const AdmissionLease>(std::string_view)> authorize_time{};
};
[[nodiscard]] std::shared_ptr<ipc::manager_config::Handler> make_config_catalog_ipc_adapter(ConfigCatalogIpcOptions);
}
