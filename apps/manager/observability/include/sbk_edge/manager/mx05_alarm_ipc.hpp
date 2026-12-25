#pragma once

#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/manager/mx05_alarm_service.hpp>

#include <map>
#include <vector>

namespace sbk::edge::manager {

inline constexpr std::string_view mx05_web_principal = "mx05-web";

[[nodiscard]] Mx05AlarmService::Poll make_mx05_telemetry_poll(ipc::QueryClientOptions);

class Mx05AlarmIpc final : public ipc::manager_config::Handler {
public:
    using Actors = std::map<std::string, observability::AlarmActorId, std::less<>>;
    Mx05AlarmIpc(std::shared_ptr<Mx05AlarmService>, Actors);

    std::optional<ipc::manager_config::Payload> handle(const ipc::manager_config::RequestContext&,
        const ipc::manager_config::Payload&) override;
    void tick(std::int64_t now) override;
    void closed() noexcept override;

private:
    struct Pending {
        ipc::Uuid session, request;
        std::int64_t deadline_ns;
        std::future<Mx05CommandResult> result;
    };
    std::shared_ptr<Mx05AlarmService> service_;
    const Actors actors_;
    std::vector<Pending> pending_;
};

}  // namespace sbk::edge::manager
