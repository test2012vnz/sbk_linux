#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>

#include <functional>

namespace sbk::edge::net_agent {

using NetworkRpc = std::function<ipc::Result<ipc::manager_config::Message>(
    ipc::manager_config::Payload, Clock::time_point deadline, bool liveness)>;

enum class ParticipantEventKind { registered, accepted, applied, failed, fenced };

struct ParticipantEvent {
    ParticipantEventKind kind;
    std::optional<ipc::manager_config::DeliveryKey> key;
    RestoreStatus restore{RestoreStatus::not_needed};
};

using ParticipantObserver = std::function<void(const ParticipantEvent&)>;

// A single coordinator owns protocol state. Backend reads and writes for an active apply run on
// one separate worker. The caller owns the profile, backend, and the Manager IPC client.
void run_network_participant(const domain::HardwareProfile&, NetworkBackend&, const NetworkRpc&,
                             std::stop_token, const ParticipantObserver& = {});

}  // namespace sbk::edge::net_agent
