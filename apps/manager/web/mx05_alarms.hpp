#pragma once

#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/manager/web/hardware_capabilities.hpp>
#include <nlohmann/json_fwd.hpp>

namespace sbk::edge::manager::web {

class Mx05Alarms final {
public:
    using Clock = std::chrono::steady_clock;
    explicit Mx05Alarms(const nlohmann::json& settings);
    [[nodiscard]] CapabilitiesResponse read(bool can_ack, Clock::time_point deadline);
    [[nodiscard]] CapabilitiesResponse acknowledge(ipc::manager_config::AlarmAckRequest, Clock::time_point deadline);
    void stop() { client_.stop(); }

private:
    ipc::manager_config::Client client_;
};

[[nodiscard]] ipc::manager_config::AlarmAckRequest parse_alarm_ack(std::string_view body);

}
