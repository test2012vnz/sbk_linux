#pragma once
#include <sbk_edge/ipc/types.hpp>
#include "common/v1/header.pb.h"
#include <cstring>
#include <limits>
namespace sbk::edge::ipc::detail {
namespace wc = common::v1;
struct Invalid { CodecError error{CodecError::invalid_message}; };
inline void need(bool condition) { if (!condition) { throw Invalid{}; } }
inline std::int64_t time_value(std::uint64_t value) {
    need(value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()));
    return static_cast<std::int64_t>(value);
}
template<std::size_t N> std::array<std::uint8_t, N> bytes_value(const std::string& bytes) {
    need(bytes.size() == N); std::array<std::uint8_t, N> result{};
    std::memcpy(result.data(), bytes.data(), N); return result;
}
template<std::size_t N> std::string bytes_string(const std::array<std::uint8_t, N>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
inline void write_header(const Header& in, wc::Header& out) {
    out.set_protocol_major(in.major); out.set_protocol_minor(in.minor); out.set_message_kind(static_cast<wc::MessageKind>(in.kind));
    if (in.request_id) { out.set_request_id(bytes_string(*in.request_id)); }
    if (in.client_instance) { out.set_client_instance_id(bytes_string(*in.client_instance)); }
    if (in.expected_server) { out.set_expected_server_instance(bytes_string(*in.expected_server)); }
    if (in.server_instance) { out.set_server_instance_id(bytes_string(*in.server_instance)); }
    out.set_host_boot_id(bytes_string(in.host_boot));
    auto& clock = *out.mutable_clock_identity(); clock.set_mode(static_cast<wc::ClockMode>(in.clock.mode)); clock.set_clock(wc::MONOTONIC);
    if (in.clock.namespace_device) { clock.set_namespace_device(*in.clock.namespace_device); }
    if (in.clock.namespace_inode) { clock.set_namespace_inode(*in.clock.namespace_inode); }
    out.set_sampled_mono_ns(static_cast<std::uint64_t>(in.sampled_ns));
    if (in.deadline_ns) { out.set_deadline_mono_ns(static_cast<std::uint64_t>(*in.deadline_ns)); }
    if (in.sequence) { out.set_stream_sequence(*in.sequence); }
}
inline Header read_header(const wc::Header& in) {
    need(in.has_protocol_major() && in.has_protocol_minor() && in.has_message_kind() && in.has_host_boot_id() &&
         in.has_clock_identity() && in.has_sampled_mono_ns());
    need(in.message_kind() == wc::REQUEST || in.message_kind() == wc::REPLY || in.message_kind() == wc::STATUS_EVENT);
    Header out; out.major = in.protocol_major(); out.minor = in.protocol_minor(); out.kind = static_cast<MessageKind>(in.message_kind());
    if (in.has_request_id()) { out.request_id = bytes_value<16>(in.request_id()); }
    if (in.has_client_instance_id()) { out.client_instance = bytes_value<16>(in.client_instance_id()); }
    if (in.has_expected_server_instance()) { out.expected_server = bytes_value<16>(in.expected_server_instance()); }
    if (in.has_server_instance_id()) { out.server_instance = bytes_value<16>(in.server_instance_id()); }
    out.host_boot = bytes_value<16>(in.host_boot_id());
    const auto& clock = in.clock_identity();
    need(clock.has_mode() && clock.has_clock() && clock.clock() == wc::MONOTONIC &&
        (clock.mode() == wc::TIME_NAMESPACE || clock.mode() == wc::HOST_BOOT_ONLY));
    out.clock.mode = static_cast<ClockMode>(clock.mode());
    if (clock.has_namespace_device()) { out.clock.namespace_device = clock.namespace_device(); }
    if (clock.has_namespace_inode()) { out.clock.namespace_inode = clock.namespace_inode(); }
    out.sampled_ns = time_value(in.sampled_mono_ns());
    if (in.has_deadline_mono_ns()) { out.deadline_ns = time_value(in.deadline_mono_ns()); }
    if (in.has_stream_sequence()) { out.sequence = in.stream_sequence(); }
    return out;
}

}
