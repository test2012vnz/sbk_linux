#pragma once

#include <sbk_edge/iec104/evn_monitoring.hpp>

#include <array>
#include <compare>
#include <cstdint>
#include <optional>

namespace sbk::edge::iec104 {

struct EvnArchiveStation {
    // Stable provisioned identity. It must survive process and board reboot.
    std::array<std::uint8_t, 16> identity{};
    std::uint16_t common_address{};
    auto operator<=>(const EvnArchiveStation&) const = default;
};

struct EvnArchiveSample {
    EvnArchiveStation station;
    std::uint64_t sequence{};
    std::uint64_t utc_milliseconds{};
    std::int16_t offset_minutes{};
    std::uint16_t valid_bitmap{};
    std::array<float, northbound::evn_metric_count> values{};
};

[[nodiscard]] bool valid_evn_archive_station(EvnArchiveStation) noexcept;
[[nodiscard]] bool valid_evn_archive_sample(const EvnArchiveSample&, EvnArchiveStation expected) noexcept;

// The archive owner assigns durable sequences. The record keeps only current
// capture IOA 1..12 and the calendar context at capture time.
[[nodiscard]] std::optional<EvnArchiveSample> capture_evn_archive(EvnArchiveStation, std::uint64_t sequence,
    const northbound::EvnProjection&, EvnStationTime) noexcept;

class EvnArchiveAsdu final {
public:
    EvnArchiveAsdu() = default;
    EvnArchiveAsdu(const EvnArchiveAsdu&) = delete;
    EvnArchiveAsdu& operator=(const EvnArchiveAsdu&) = delete;

    // The returned handle borrows this buffer until the next call or destruction.
    [[nodiscard]] CS101_ASDU encode(const EvnArchiveSample&, EvnArchiveStation expected) noexcept;

private:
    sCS101_AppLayerParameters parameters_{1, 1, 2, 0, 2, 3, 249};
    sCS101_StaticASDU storage_{};
};

}  // namespace sbk::edge::iec104
