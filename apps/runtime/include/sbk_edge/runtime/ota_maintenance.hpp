#pragma once

#include <sbk_edge/control/command_arbitration.hpp>
#include <nlohmann/json_fwd.hpp>
#include <string>

namespace sbk::edge::runtime {

// Opt-in development composition with separate Root and LAB adapter channels.
class LabOtaMaintenance final {
public:
    LabOtaMaintenance(const nlohmann::json& config, domain::RuntimeEpoch epoch, int owner, int adapter);
    ~LabOtaMaintenance();
    LabOtaMaintenance(const LabOtaMaintenance&) = delete;
    LabOtaMaintenance& operator=(const LabOtaMaintenance&) = delete;

    void tick();

private:
    struct Hold {
        std::string job, operation;
        std::int64_t deadline_ms{};
        bool operator==(const Hold&) const = default;
    };

    void accept_hold(const nlohmann::json&);
    void drive_adapter(const nlohmann::json&);

    int owner_, adapter_;
    std::string boot_;
    control::CommandLease lease_;
    control::CommandArbiter arbiter_;
    std::optional<Hold> hold_;
    std::optional<control::PowerIntent> dispatched_;
    bool closed_{};
};

}  // namespace sbk::edge::runtime
