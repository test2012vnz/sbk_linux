#pragma once

#include <sbk_edge/domain/hardware_registry.hpp>
#include <sbk_edge/modbus/read_status.hpp>
#include <sbk_edge/platform/resource_resolver.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace sbk::edge::modbus {

struct PtyBinding {
    std::string port_id;
    std::filesystem::path endpoint;
};

// Owns one lab PTY and one libmodbus context per declared serial bus. Callers
// keep the pool alive until all reads finish. A quarantined stream must be
// replaced rather than reused, because RTU does not correlate late responses.
class PtyRtuPool final {
public:
    PtyRtuPool(const domain::HardwareProfile&, std::span<const PtyBinding>);
    ~PtyRtuPool();
    PtyRtuPool(const PtyRtuPool&) = delete;
    PtyRtuPool& operator=(const PtyRtuPool&) = delete;

    // Output is modified only after a complete successful read. Cancellation
    // of an in-flight synchronous read is observed when libmodbus returns.
    [[nodiscard]] ReadStatus read_holding(std::string_view port_id, std::uint8_t unit, std::uint16_t first,
        std::span<std::uint16_t> output, const platform::ResourceOperation&);
    [[nodiscard]] ReadStatus read_input(std::string_view port_id, std::uint8_t unit, std::uint16_t first,
        std::span<std::uint16_t> output, const platform::ResourceOperation&);

private:
    [[nodiscard]] ReadStatus read_registers(bool input, std::string_view port_id, std::uint8_t unit, std::uint16_t first,
        std::span<std::uint16_t> output, const platform::ResourceOperation&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::modbus
