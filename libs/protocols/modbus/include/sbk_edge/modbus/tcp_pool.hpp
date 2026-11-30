#pragma once

#include <sbk_edge/modbus/read_status.hpp>
#include <sbk_edge/platform/resource_resolver.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace sbk::edge::modbus {

struct TcpEndpoint {
    std::string id;
    std::string ipv4;
    std::uint16_t port;
};

struct TcpPoolPolicy {
    std::size_t max_endpoints;
    std::chrono::milliseconds retry_delay;
};

// Lab-only TCP client pool. All operations use the supplied clock domain and
// must finish before destruction. Unsuccessful reads leave output unmodified.
class TcpPool final {
public:
    TcpPool(const platform::MonotonicClock&, std::span<const TcpEndpoint>, TcpPoolPolicy);
    ~TcpPool();
    TcpPool(const TcpPool&) = delete;
    TcpPool& operator=(const TcpPool&) = delete;

    [[nodiscard]] ReadStatus read_holding(std::string_view id, std::uint8_t unit, std::uint16_t first,
        std::span<std::uint16_t> output, const platform::ResourceOperation&);
    [[nodiscard]] ReadStatus read_input(std::string_view id, std::uint8_t unit, std::uint16_t first,
        std::span<std::uint16_t> output, const platform::ResourceOperation&);

private:
    [[nodiscard]] ReadStatus read_registers(bool input, std::string_view id, std::uint8_t unit, std::uint16_t first,
        std::span<std::uint16_t> output, const platform::ResourceOperation&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::modbus
