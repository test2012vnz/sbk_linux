#pragma once
#include "internal.hpp"
#include "../internal/value_validation.hpp"
#include <sbk_edge/ipc/compatibility.hpp>
#include <cerrno>
#include <chrono>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

namespace sbk::edge::ipc::transport {
inline ByteBudget& process_budget() { static ByteBudget budget; return budget; }
inline std::span<const Feature> features(bool status) { return baseline_features().first(status ? 3U : 2U); }
inline HelloRequest offer(bool status = false, bool required = false, bool telemetry = false, bool linux_ports = false,
                          bool production_ports = false, bool production_uart = false) {
    HelloRequest h;
    if (linux_ports || production_ports) {
        h.max_minor = production_uart ? 4 : production_ports ? 3 : 2;
        h.supported_features = {std::string(feature_id::snapshot_full),
            std::string(production_ports ? feature_id::production_ports_read : feature_id::linux_ports_read)};
        h.required_features = h.supported_features;
        if (production_uart) {
            h.min_minor = 4;
            h.supported_features.emplace_back(feature_id::production_uart_read);
            h.required_features.emplace_back(feature_id::production_uart_read);
        }
        return h;
    }
    for (const auto& feature : features(status)) { h.supported_features.emplace_back(feature.id); }
    if (required) { h.required_features.emplace_back(feature_id::snapshot_full); h.required_features.emplace_back(feature_id::status_subscribe); }
    if (telemetry) { h.max_minor = 1; h.supported_features.emplace_back(feature_id::telemetry_evn_read); }
    return h;
}
inline std::int64_t nanos(domain::MonotonicTime time) { return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count(); }
inline bool readable(zmq::socket_t& socket, long timeout = 0) {
    zmq_pollitem_t item{socket.handle(), 0, ZMQ_POLLIN, 0};
    if (::zmq_poll(&item, 1, timeout) < 0 && errno != EINTR) { throw std::runtime_error("ipc_poll"); }
    return (item.revents & ZMQ_POLLIN) != 0;
}
inline bool drain(zmq::socket_t& socket, bool more) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(5); std::size_t bytes = 0;
    for (unsigned i = 0; more && i < 8 && std::chrono::steady_clock::now() < end; ++i) {
        zmq::message_t part;
        if (!socket.recv(part, zmq::recv_flags::dontwait)) { return false; }
        if (part.size() > limits::reply_bytes - bytes) { return false; }
        bytes += part.size(); more = part.more();
    }
    return !more;
}
}  // namespace sbk::edge::ipc::transport
