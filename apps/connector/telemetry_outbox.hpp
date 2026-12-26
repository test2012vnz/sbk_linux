#pragma once

#include <sbk_edge/platform/linux/storage_volume.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct sqlite3;

namespace sbk::edge::connector {

enum class OutboxResult { ok, empty, unavailable, full, conflict, io, control_forbidden };

// Control commands never enter telemetry replay (AGENTS.md section 7).
enum class OutboxRecordKind { telemetry, control_command };

// Durable fields come from SQLite; the three counters live in memory for the life of this object.
struct OutboxStreamStats {
    std::uint64_t pending_records{};
    std::uint64_t pending_bytes{};
    std::uint64_t acknowledged_sequence{};
    std::uint64_t last_capture{};
    std::uint64_t next_sequence{};
    std::uint64_t duplicate_replays{};
    std::uint64_t dropped_full{};
    std::uint64_t control_rejected{};
};

struct OutboxMessage {
    std::uint64_t sequence{};
    std::uint64_t capture{};
    std::vector<std::uint8_t> payload;
    std::uint64_t mount_id{};
};

struct OutboxLimits {
    std::uint32_t pages{14'848};
    std::uint32_t stream_bytes{24 * 1024 * 1024};
    std::uint32_t stream_records{4096};
};

// This object has a single serial Connector owner. A stream identifies one
// destination and its delivery contract. Acknowledgments may advance that
// stream only by consuming its oldest durable record.
class TelemetryOutbox {
public:
    explicit TelemetryOutbox(platform::linux::VolumeLocation, OutboxLimits = {});
    ~TelemetryOutbox();
    TelemetryOutbox(const TelemetryOutbox&) = delete;
    TelemetryOutbox& operator=(const TelemetryOutbox&) = delete;
    [[nodiscard]] OutboxResult put(std::string_view stream, std::uint64_t capture, std::span<const std::uint8_t>);
    [[nodiscard]] OutboxResult peek(std::string_view stream, OutboxMessage&);
    [[nodiscard]] OutboxResult ack(std::string_view stream, std::uint64_t sequence);
    [[nodiscard]] OutboxResult ack(std::string_view stream, const OutboxMessage&);
    // Control commands are refused before SQLite is touched and counted in control_rejected.
    [[nodiscard]] OutboxResult put_record(std::string_view stream, OutboxRecordKind kind, std::uint64_t capture,
        std::span<const std::uint8_t> bytes);
    [[nodiscard]] std::pair<OutboxStreamStats, OutboxResult> stream_stats(std::string_view stream);

private:
    struct Counters {
        std::uint64_t duplicate_replays{}, dropped_full{}, control_rejected{};
    };
    [[nodiscard]] OutboxResult store(std::string_view, std::uint64_t, std::span<const std::uint8_t>, bool& duplicate);
    [[nodiscard]] Counters* counters(std::string_view stream);
    [[nodiscard]] OutboxResult ready();
    [[nodiscard]] OutboxResult finish(OutboxResult);
    [[nodiscard]] OutboxResult acknowledge(std::string_view, std::uint64_t, const OutboxMessage*);
    void close() noexcept;
    platform::linux::MountedStore media_;
    OutboxLimits limits_;
    std::optional<platform::linux::MountedStore::Location> location_;
    sqlite3* db_{};
    std::map<std::string, Counters, std::less<>> counters_;
};

}  // namespace sbk::edge::connector
