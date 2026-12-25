#pragma once

#include <sbk_edge/domain/hardware_registry.hpp>
#include <sbk_edge/domain/device_snapshot.hpp>
#include <sbk_edge/runtime/evn_telemetry_slot.hpp>
#include <sbk_edge/config/polling_config.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace sbk::edge::runtime {

// Owns the read-only polling transports until every polling worker has stopped.
// PTY RTU is available only in the development composition.
class DevicePolling final {
public:
    using SnapshotSink = std::function<void(const domain::DeviceSnapshot&)>;
    struct Report {
        std::size_t devices{};
        std::uint64_t reads{}, unsuccessful_reads{}, identity_rejections{}, captures{};
        bool failed{};
    };
    struct Observation {
        std::uint32_t id{};
        std::uint8_t unit{};
        std::uint64_t sequence{};
        domain::PointQuality quality{};
        std::optional<double> power_w;
        std::optional<std::int64_t> age_ms;
    };
    DevicePolling(const domain::HardwareProfile&, domain::RuntimeEpoch, const std::filesystem::path& config);
    DevicePolling(const domain::HardwareProfile&, domain::RuntimeEpoch, std::string_view resolved_config,
        const config::PollingProfileCatalog&, config::PollingFormat = config::PollingFormat::v1, SnapshotSink = {});
    ~DevicePolling();
    DevicePolling(const DevicePolling&) = delete;
    DevicePolling& operator=(const DevicePolling&) = delete;
    [[nodiscard]] bool capture(EvnTelemetrySlot&);
    [[nodiscard]] Report report() const noexcept;
    [[nodiscard]] std::vector<Observation> lab_observations() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::runtime
