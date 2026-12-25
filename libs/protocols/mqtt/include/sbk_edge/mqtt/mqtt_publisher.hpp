#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace sbk::edge::mqtt {

struct ClientConfig {
    std::string host;
    std::uint16_t port{8883};
    std::string client_id;
    std::filesystem::path ca, certificate, key;
};

// The application keeps the durable message and its sequence. libmosquitto
// owns only the current MQTT session and its in-flight QoS 1 packet.
class Publisher final {
public:
    explicit Publisher(const ClientConfig&);
    ~Publisher();
    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;
    [[nodiscard]] bool connected() const noexcept;
    [[nodiscard]] std::optional<int> publish(const std::string& topic, std::span<const std::uint8_t>) noexcept;
    [[nodiscard]] int take_puback() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::mqtt
