#include <sbk_edge/modbus/evn_read_tcp.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include <algorithm>
#include <bit>
#include <utility>

namespace sbk::edge::modbus {
namespace {
constexpr std::size_t unit_offset = 6;
constexpr std::size_t function_offset = 7;
constexpr std::size_t read_adu_size = 12;
constexpr std::size_t max_pdu_size = 253;
constexpr std::uint8_t read_coils = 1;
constexpr std::uint8_t read_discrete = 2;
constexpr std::uint8_t read_holding = 3;
constexpr std::uint8_t read_input = 4;
constexpr std::uint8_t write_coil = 5;
constexpr std::uint8_t write_word = 6;
constexpr std::uint8_t write_multiple = 16;
constexpr std::uint16_t first_limit_address = 13;
constexpr std::uint16_t second_limit_address = 15;
constexpr std::uint16_t enable_address = 11;
constexpr auto split_timeout = std::chrono::seconds(5);

std::uint16_t read_be(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
    return static_cast<std::uint16_t>(static_cast<unsigned>(bytes[at]) << 8U | bytes[at + 1]);
}

void prefix(EvnTcpReply& reply, std::span<const std::uint8_t> request, std::uint8_t function, std::size_t size) noexcept {
    reply.size = size;
    reply.bytes[0] = request[0];
    reply.bytes[1] = request[1];
    reply.bytes[5] = static_cast<std::uint8_t>(size - modbus_tcp_length_prefix);
    reply.bytes[unit_offset] = request[unit_offset];
    reply.bytes[function_offset] = function;
}

bool known_unit(EvnUnitRoutes routes, std::uint8_t unit) noexcept {
    return routes.valid() && (unit == routes.legacy || unit == routes.current);
}

EvnTcpReply write_echo(std::span<const std::uint8_t> request) noexcept {
    EvnTcpReply reply;
    prefix(reply, request, request[function_offset], read_adu_size);
    std::copy(request.begin() + 8, request.begin() + read_adu_size, reply.bytes.begin() + 8);
    return reply;
}
}  // namespace

bool EvnUnitRoutes::valid() const noexcept {
    return legacy != 0 && legacy <= 247 && current != 0 && current <= 247 && legacy != current;
}

std::size_t evn_tcp_adu_size(std::span<const std::uint8_t> prefix_bytes) noexcept {
    if (prefix_bytes.size() < modbus_tcp_length_prefix || read_be(prefix_bytes, 2) != 0) { return 0; }
    const auto length = read_be(prefix_bytes, 4);
    if (length < 2 || length > max_pdu_size + 1) { return 0; }
    return modbus_tcp_length_prefix + length;
}

EvnTcpReply evn_exception_reply(std::span<const std::uint8_t> request, EvnException error) noexcept {
    EvnTcpReply reply;
    if (request.empty() || evn_tcp_adu_size(request) != request.size()) { return reply; }
    prefix(reply, request, static_cast<std::uint8_t>(request[function_offset] | 0x80U), 9);
    reply.bytes[8] = static_cast<std::uint8_t>(error);
    return reply;
}

EvnTcpReply read_evn_tcp_adu(std::span<const std::uint8_t> request, EvnUnitRoutes routes,
    const northbound::EvnProjection* projection, const EvnControlView* control) noexcept {
    EvnTcpReply reply;
    if (request.empty() || evn_tcp_adu_size(request) != request.size()) { return reply; }
    const auto function = request[function_offset];
    const auto exception = [&](EvnException code) { return evn_exception_reply(request, code); };
    const auto unit = request[unit_offset];
    if (!known_unit(routes, unit)) { return exception(EvnException::unit_unavailable); }
    const auto selected = unit == routes.legacy ? EvnProfile::legacy_v1 : EvnProfile::evn_2026_v1;
    const bool control_read = function == read_holding || function == read_coils;
    if ((!control_read && function != read_input && function != read_discrete) || (control_read && !control) ||
        (function == read_discrete && selected == EvnProfile::legacy_v1)) {
        return exception(EvnException::illegal_function);
    }
    if (request.size() != read_adu_size) { return exception(EvnException::illegal_value); }
    const auto address = read_be(request, 8);
    const auto quantity = read_be(request, 10);
    const bool register_read = function == read_input || function == read_holding;
    const auto limit = register_read ? 125U : 2000U;
    if (quantity == 0 || quantity > limit) { return exception(EvnException::illegal_value); }
    if (!control_read && !projection) { return exception(EvnException::unavailable); }

    if (register_read) {
        std::array<std::uint16_t, evn_telemetry_words> words;
        if (quantity > words.size()) { return exception(EvnException::illegal_address); }
        const auto slice = std::span(words).first(quantity);
        const auto result = control_read ? read_evn_holding_registers(selected, *control, address, slice) :
            read_evn_input_registers(selected, *projection, address, slice);
        if (result != EvnReadStatus::ok) { return exception(EvnException::illegal_address); }
        prefix(reply, request, function, 9U + 2U * quantity);
        reply.bytes[8] = static_cast<std::uint8_t>(2U * quantity);
        for (std::size_t i = 0; i < quantity; ++i) {
            reply.bytes[9U + 2U * i] = static_cast<std::uint8_t>(words[i] >> 8U);
            reply.bytes[10U + 2U * i] = static_cast<std::uint8_t>(words[i]);
        }
        return reply;
    }
    std::array<std::uint8_t, 2> bits;
    if (quantity > bits.size()) { return exception(EvnException::illegal_address); }
    const auto slice = std::span(bits).first(quantity);
    const auto result = control_read ? read_evn_coils(selected, *control, address, slice) :
        read_evn_discrete_inputs(selected, *projection, address, slice);
    if (result != EvnReadStatus::ok) { return exception(EvnException::illegal_address); }
    prefix(reply, request, function, 10);
    reply.bytes[8] = 1;
    for (std::size_t i = 0; i < quantity; ++i) {
        reply.bytes[9] |= static_cast<std::uint8_t>(static_cast<unsigned>(bits[i]) << i);
    }
    return reply;
}

EvnPreparedWrite EvnControlSession::prepare(std::span<const std::uint8_t> request, EvnUnitRoutes routes,
    std::optional<std::uint64_t> capacity_w, TimePoint now) noexcept {
    if (request.empty() || evn_tcp_adu_size(request) != request.size()) {
        reset();
        return {};
    }
    const auto unit = request[unit_offset];
    const auto function = request[function_offset];
    const auto profile = unit == routes.current ? EvnProfile::evn_2026_v1 : EvnProfile::legacy_v1;
    if (staged_ && (staged_->unit != unit || staged_->profile != profile || !known_unit(routes, unit))) { reset(); }
    if (function >= read_coils && function <= read_input) { return {}; }
    auto preceding = std::exchange(staged_, std::nullopt);
    if (function != write_coil && function != write_word && function != write_multiple) { return {}; }
    const auto exception = [&](EvnException code) { return EvnPreparedWrite{evn_exception_reply(request, code), {}}; };
    if (!known_unit(routes, unit)) { return exception(EvnException::unit_unavailable); }
    if (now < TimePoint{} || request.size() != (function == write_multiple ? 17U : read_adu_size)) {
        return exception(EvnException::illegal_value);
    }
    const auto address = read_be(request, 8);
    if (function == write_coil) {
        if (address != enable_address) { return exception(EvnException::illegal_address); }
        const auto value = read_be(request, 10);
        if (value != 0xff00U && value != 0U) { return exception(EvnException::illegal_value); }
        return {write_echo(request), EvnControlChange{{}, value != 0, false, {}}};
    }

    std::uint16_t pair_address = address;
    std::uint16_t high = 0;
    std::uint16_t low = 0;
    const auto valid_pair = [](std::uint16_t pair) { return pair == first_limit_address || pair == second_limit_address; };
    if (function == write_multiple) {
        if (!valid_pair(pair_address)) { return exception(EvnException::illegal_address); }
        if (read_be(request, 10) != 2U || request[12] != 4U) { return exception(EvnException::illegal_value); }
        high = read_be(request, 13);
        low = read_be(request, 15);
    } else if (valid_pair(address)) {
        staged_ = FirstWord{unit, profile, address, read_be(request, 10), now};
        return {write_echo(request), {}};
    } else {
        if (address != first_limit_address + 1 && address != second_limit_address + 1) {
            return exception(EvnException::illegal_address);
        }
        pair_address = static_cast<std::uint16_t>(address - 1U);
        if (!preceding || preceding->address != pair_address || now < preceding->received_at ||
            now - preceding->received_at >= split_timeout) {
            return exception(EvnException::illegal_value);
        }
        high = preceding->value;
        low = read_be(request, 10);
    }
    const bool current = profile == EvnProfile::evn_2026_v1;
    const bool percent = current ? pair_address == second_limit_address : pair_address == first_limit_address;
    const auto bits = static_cast<std::uint32_t>(high) << 16U | low;
    const auto encoding = percent ? northbound::GridLimitUnit::percent : northbound::GridLimitUnit::kw;
    const auto canonical = northbound::canonical_grid_import_w({encoding, std::bit_cast<float>(bits)}, capacity_w);
    if (!canonical) { return exception(EvnException::illegal_value); }
    return {write_echo(request), EvnControlChange{canonical, {}, current, percent ? capacity_w : std::nullopt}};
}

}  // namespace sbk::edge::modbus
