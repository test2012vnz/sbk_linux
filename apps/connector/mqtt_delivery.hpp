#pragma once

#include <sbk_edge/mqtt/mqtt_publisher.hpp>
#include <sbk_edge/northbound/evn_telemetry.hpp>

#include "telemetry_outbox.hpp"

namespace sbk::edge::connector {

struct MqttDestination {
    std::string id, topic;
    mqtt::ClientConfig client;
    std::uint32_t period_seconds{120};
};

struct MqttDeliveryStatus {
    std::uint64_t queued{}, broker_acked{}, unavailable{}, full{}, dropped{}, faults{};
};

class MqttDelivery final {
public:
    MqttDelivery(platform::linux::VolumeLocation, std::vector<MqttDestination>);
    ~MqttDelivery();
    MqttDelivery(const MqttDelivery&) = delete;
    MqttDelivery& operator=(const MqttDelivery&) = delete;
    void offer(const northbound::EvnProjection&, std::uint64_t trusted_utc_ms) noexcept;
    [[nodiscard]] MqttDeliveryStatus status() const noexcept;

private:
    class Worker;
    std::unique_ptr<Worker> worker_;
};

}  // namespace sbk::edge::connector
