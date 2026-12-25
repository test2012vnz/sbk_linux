#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace sbk::edge::control {

enum class CommandSource : std::uint8_t { web, cloud, external_master, modbus, iec104, local, schedule, count };
using CommandPriorities = std::array<std::uint8_t, static_cast<std::size_t>(CommandSource::count)>;

struct CommandTarget {
    domain::DeviceSnapshotBinding binding;
    std::uint64_t authority_generation{};
    auto operator<=>(const CommandTarget&) const = default;
};

struct CommandLease {
    CommandTarget target;
    CommandSource source{};
    std::uint64_t generation{};
    auto operator<=>(const CommandLease&) const = default;
};

struct PowerIntent {
    CommandLease lease;
    std::uint64_t command_id{};
    std::int32_t target_w{};
    domain::DeviceSnapshot::TimePoint deadline;
    auto operator<=>(const PowerIntent&) const = default;
};

struct PowerPermission {
    std::int32_t minimum_w{};
    std::int32_t maximum_w{};
};

enum class CommandAdmission {
    accepted, invalid, lease_inactive, duplicate, stale, expired, protection_denied, priority_conflict, dispatch_busy
};
enum class DispatchCompletion { unknown, retired, current };

// One logical device has one Runtime owner and serializes these calls. A zero
// priority disables the source. The trusted Runtime supplies the live lease and
// current safety envelope. A missing envelope closes admission and dispatch.
class CommandArbiter final {
public:
    using TimePoint = domain::DeviceSnapshot::TimePoint;
    using Duration = domain::DeviceSnapshot::Duration;

    CommandArbiter(CommandTarget target, Duration max_ttl, CommandPriorities priorities) noexcept;
    CommandArbiter(const CommandArbiter&) = delete;
    CommandArbiter& operator=(const CommandArbiter&) = delete;

    [[nodiscard]] bool replace_target(CommandTarget next) noexcept;
    [[nodiscard]] bool activate(CommandLease lease) noexcept;
    [[nodiscard]] bool revoke(CommandLease lease) noexcept;
    void refresh(TimePoint now, std::optional<PowerPermission> permission) noexcept;
    [[nodiscard]] CommandAdmission submit(PowerIntent intent, TimePoint now,
        std::optional<PowerPermission> permission) noexcept;
    [[nodiscard]] std::optional<PowerIntent> claim(TimePoint now, std::optional<PowerPermission> permission) noexcept;
    [[nodiscard]] bool is_current(const PowerIntent& dispatch, TimePoint now,
        std::optional<PowerPermission> permission) noexcept;
    [[nodiscard]] bool transport_quiescent() const noexcept { return !in_flight_; }

    // Call only after the adapter has finished or definitively cancelled this
    // dispatch. This acknowledges adapter quiescence, not readback or effect.
    [[nodiscard]] DispatchCompletion complete(const PowerIntent& dispatch, TimePoint now,
        std::optional<PowerPermission> permission) noexcept;

private:
    struct SourceState {
        std::uint64_t lease_generation{};
        std::uint64_t last_command_id{};
        bool enabled{};
    };
    struct ActiveIntent {
        PowerIntent intent;
        bool claimed{};
    };

    [[nodiscard]] SourceState* current_source(CommandLease lease) noexcept;
    [[nodiscard]] bool refresh_at(TimePoint now, std::optional<PowerPermission> permission) noexcept;

    CommandTarget target_;
    const Duration max_ttl_;
    const CommandPriorities priorities_;
    std::array<SourceState, static_cast<std::size_t>(CommandSource::count)> sources_{};
    TimePoint last_check_at_{};
    std::optional<ActiveIntent> active_;
    std::optional<PowerIntent> in_flight_;
};

}  // namespace sbk::edge::control
