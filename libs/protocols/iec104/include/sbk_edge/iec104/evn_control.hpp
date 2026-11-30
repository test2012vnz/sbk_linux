#pragma once

#include <sbk_edge/control/grid_limit_owner.hpp>
#include <sbk_edge/iec104/evn_monitoring.hpp>

#include <chrono>
#include <cstdint>
#include <optional>

namespace sbk::edge::iec104 {

enum class EvnCommandError { unsupported_type, invalid_envelope, invalid_object, invalid_ioa, invalid_value };

struct EvnGridCommand {
    EvnProfile profile;
    TypeID type;
    std::uint16_t common_address;
    int ioa;
    int originator;
    int qualifier;
    float wire_value;
    bool select;
    control::GridLimitChange change;
};

struct EvnGridDecode {
    std::optional<EvnGridCommand> command;
    std::optional<EvnCommandError> error;
};

[[nodiscard]] EvnGridDecode decode_evn_grid_command(EvnProfile, CS101_ASDU, std::uint16_t expected_ca,
    std::optional<std::uint64_t> controllable_capacity_w) noexcept;

// Owned by one active session. Destroy or reset it on STOPDT, disconnect,
// authority replacement or profile/configuration change.
class EvnSelectGate final {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    inline static constexpr auto select_lifetime = std::chrono::seconds(10);

    [[nodiscard]] bool select(const EvnGridCommand&, std::uint64_t policy_revision, TimePoint now) noexcept;
    [[nodiscard]] bool execute(const EvnGridCommand&, std::uint64_t policy_revision, TimePoint now,
        bool direct_operate_allowed = false) noexcept;
    void reset() noexcept { pending_.reset(); }

private:
    struct Pending {
        EvnGridCommand command;
        std::uint64_t policy_revision;
        TimePoint received_at;
        TimePoint deadline;
    };
    std::optional<Pending> pending_;
};

}  // namespace sbk::edge::iec104
