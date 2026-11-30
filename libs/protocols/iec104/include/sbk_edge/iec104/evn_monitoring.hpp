#pragma once

#include <sbk_edge/northbound/evn_telemetry.hpp>

#include <iec60870_common.h>

#include <cstdint>
#include <optional>

namespace sbk::edge::iec104 {

enum class EvnProfile { legacy_v1, evn_2026_v1 };
enum class MonitoringCause { periodic, station_interrogation };

inline constexpr int evn_first_telemetry_ioa = 1;
inline constexpr int evn_export_limit_ioa = 501;
inline constexpr int evn_enable_applied_ioa = 101;
inline constexpr int evn_device_status_ioa = 102;

struct EvnStationTime {
    std::optional<std::uint64_t> utc_milliseconds;
    std::int16_t offset_minutes{};
};

// A batch owns its fixed lib60870 buffers. Handles are borrowed until the next
// encode or destruction and are for immediate send or a transport-owned copy.
class EvnMonitoringAsdus final {
public:
    EvnMonitoringAsdus() = default;
    EvnMonitoringAsdus(const EvnMonitoringAsdus&) = delete;
    EvnMonitoringAsdus& operator=(const EvnMonitoringAsdus&) = delete;

    // The caller captures a single current projection before publishing.
    // A failed encode invalidates both handles.
    [[nodiscard]] bool encode(EvnProfile, MonitoringCause, std::uint16_t common_address,
        const northbound::EvnProjection&, EvnStationTime = {}) noexcept;
    [[nodiscard]] CS101_ASDU measurements() const noexcept { return measurements_; }
    [[nodiscard]] CS101_ASDU status() const noexcept { return status_; }

private:
    sCS101_AppLayerParameters parameters_{1, 1, 2, 0, 2, 3, 249};
    sCS101_StaticASDU measurement_storage_{};
    sCS101_StaticASDU status_storage_{};
    CS101_ASDU measurements_{};
    CS101_ASDU status_{};
};

}  // namespace sbk::edge::iec104
