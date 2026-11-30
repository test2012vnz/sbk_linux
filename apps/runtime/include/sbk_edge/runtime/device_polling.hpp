#pragma once

#include <sbk_edge/domain/hardware_registry.hpp>
#include <sbk_edge/runtime/evn_telemetry_slot.hpp>

#include <filesystem>
#include <memory>
#include <string_view>

namespace sbk::edge::config { class PollingProfileCatalog; }

namespace sbk::edge::runtime {

// Development composition for the existing PTY RTU and loopback TCP adapters.
// Owns the transport pools until every polling worker has stopped.
class DevicePolling final {
public:
    struct Report {
        std::size_t devices{};
        std::uint64_t reads{}, unsuccessful_reads{}, identity_rejections{}, captures{};
        bool failed{};
    };
    DevicePolling(const domain::HardwareProfile&, domain::RuntimeEpoch, const std::filesystem::path& config);
    DevicePolling(const domain::HardwareProfile&, domain::RuntimeEpoch, std::string_view resolved_config,
        const config::PollingProfileCatalog&);
    ~DevicePolling();
    DevicePolling(const DevicePolling&) = delete;
    DevicePolling& operator=(const DevicePolling&) = delete;
    [[nodiscard]] bool capture(EvnTelemetrySlot&);
    [[nodiscard]] Report report() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::runtime
