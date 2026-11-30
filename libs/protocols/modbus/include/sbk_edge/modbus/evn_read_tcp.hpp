#pragma once

#include <sbk_edge/modbus/evn_registers.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sbk::edge::modbus {

inline constexpr std::size_t modbus_tcp_max_adu = 260;
inline constexpr std::size_t modbus_tcp_length_prefix = 6;

struct EvnUnitRoutes {
    std::uint8_t legacy{};
    std::uint8_t current{};
    [[nodiscard]] bool valid() const noexcept;
};

struct EvnTcpReply {
    std::array<std::uint8_t, modbus_tcp_max_adu> bytes{};
    std::size_t size{};
};

// Zero denotes an invalid MBAP header. The caller can obtain the total ADU
// length once it has the first six bytes.
[[nodiscard]] std::size_t evn_tcp_adu_size(std::span<const std::uint8_t> prefix) noexcept;
// Empty reply means malformed framing. Protocol errors in a valid ADU produce
// a Modbus exception reply and keep the connection usable.
[[nodiscard]] EvnTcpReply read_evn_tcp_adu(std::span<const std::uint8_t> request, EvnUnitRoutes,
    const northbound::EvnProjection* projection, const EvnControlView* control = nullptr) noexcept;

enum class EvnException : std::uint8_t { illegal_function = 1, illegal_address = 2, illegal_value = 3,
    unavailable = 4, busy = 6, unit_unavailable = 11 };

[[nodiscard]] EvnTcpReply evn_exception_reply(std::span<const std::uint8_t> request, EvnException) noexcept;

struct EvnControlChange {
    std::optional<std::int32_t> target_import_w;
    std::optional<bool> enable;
    bool requires_enabled{};
    std::optional<std::uint64_t> percentage_basis_w;
};

struct EvnPreparedWrite {
    // A command-bearing echo is sent only after the Runtime owner accepts.
    EvnTcpReply reply;
    std::optional<EvnControlChange> command;
};

class EvnControlSession final {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    void reset() noexcept { staged_.reset(); }
    [[nodiscard]] EvnPreparedWrite prepare(std::span<const std::uint8_t> request, EvnUnitRoutes,
        std::optional<std::uint64_t> controllable_capacity_w, TimePoint now) noexcept;

private:
    struct FirstWord {
        std::uint8_t unit;
        EvnProfile profile;
        std::uint16_t address;
        std::uint16_t value;
        TimePoint received_at;
    };
    std::optional<FirstWord> staged_;
};

}  // namespace sbk::edge::modbus
