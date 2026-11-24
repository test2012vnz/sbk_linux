#pragma once
#include <sbk_edge/ipc/codec.hpp>
#include <sbk_edge/ipc/projection.hpp>
#include <sbk_edge/ipc/compatibility.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <registry_fixture.hpp>
#include "runtime_read/v1/runtime_read.pb.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>

namespace sbk::edge::ipc::test {
namespace wr = runtime_read::v1;
namespace wc = common::v1;
inline Uuid uuid(std::uint8_t value) { Uuid id{}; id[0] = value; return id; }
inline Header request_header() {
    Header h; h.request_id = uuid(1); h.client_instance = uuid(2); h.expected_server = uuid(3); h.host_boot = uuid(4);
    h.clock.namespace_device = 0; h.clock.namespace_inode = 1; h.deadline_ns = 100; return h;
}
inline Message request() { return {request_header(), GetServiceStatus{}}; }
inline Header reply_header() {
    auto h = request_header(); h.kind = MessageKind::reply; h.server_instance = h.expected_server; h.expected_server.reset(); return h;
}
inline Message service_reply() { return {reply_header(), ServiceStatus{}}; }
inline Snapshot snapshot() {
    sbk::edge::test::RegistryFixture fixture;
    auto registry = fixture.registry(); platform::HardwareRegistryStore store;
    const auto now = domain::MonotonicTime{} + std::chrono::seconds(10);
    const auto status = sbk::edge::test::progressed_status(*registry, now);
    if (store.publish_initial(registry, status, now)) { throw std::runtime_error("Invalid IPC fixture"); }
    auto out = project_snapshot(*store.acquire(), {0, 0, now, 600'000'000});
    if (!out.successful()) { throw std::runtime_error("Cannot project IPC fixture"); }
    return *out.value;
}
inline Message snapshot_reply() {
    auto h = reply_header(); h.sequence = 1; return {h, snapshot()};
}
inline Message status_event() {
    auto h = reply_header(); h.kind = MessageKind::status_event; h.request_id.reset(); h.client_instance.reset(); h.deadline_ns.reset(); h.sequence = 1;
    return {h, ViewUnavailable{}};
}
inline ReceiveContext receiver(const Message& message, Query query = Query::service_status) {
    ReceiveContext context; const auto& h = message.header; context.host_boot = h.host_boot; context.clock = h.clock;
    context.now_ns = h.sampled_ns; context.rpc_minor = h.minor; context.server_instance = h.server_instance;
    if (h.request_id) { context.pending = PendingQuery{*h.request_id, *h.client_instance, *h.deadline_ns, query}; }
    return context;
}
inline wr::Envelope wire(const Message& message, Channel channel = Channel::rpc_reply) {
    auto bytes = encode(message, channel);
    if (!bytes.successful()) { throw std::runtime_error("Cannot encode test fixture"); }
    wr::Envelope out;
    if (!out.ParseFromString(*bytes.value)) { throw std::runtime_error("Cannot parse test fixture"); }
    return out;
}
inline std::string varint(std::uint64_t value) {
    std::string bytes;
    do {
        const auto low = static_cast<unsigned char>(value & 127U); value >>= 7U;
        bytes.push_back(static_cast<char>(low | (value ? 128U : 0U)));
    } while (value);
    return bytes;
}
inline std::string block(std::uint32_t field, std::string_view value) {
    return varint((static_cast<std::uint64_t>(field) << 3U) | 2U) + varint(value.size()) + std::string(value);
}
inline std::string hex_bytes(std::string_view hex) {
    std::string result; int high = -1;
    for (char c : hex) {
        int value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (value < 0) { continue; }
        if (high < 0) { high = value; } else { result.push_back(static_cast<char>((high << 4) | value)); high = -1; }
    }
    if (high != -1) { throw std::runtime_error("Odd golden hex"); } return result;
}
}  // namespace sbk::edge::ipc::test
