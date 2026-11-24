#pragma once
#include "common.hpp"
#include "listeners.hpp"
#include "ipc/fixture.hpp"
#include <sbk_edge/ipc/compatibility.hpp>

namespace sbk::edge::ipc::test {
// Synthetic authenticated producer for transport fault tests. It models new
// observations per capture; it is not Runtime/worker or target evidence.
class ScriptedFeed final {
public:
    enum class RpcFault { none, server_changed, server_mismatch, view_unavailable, view_changed, bad_request, multipart };
    std::atomic<RpcFault> rpc_fault{RpcFault::none};
    std::atomic<bool> publishing{true}, snapshots{true};
    std::atomic<unsigned> skip{0};
    explicit ScriptedFeed(QueryServerOptions options) {
        std::promise<void> ready; auto future = ready.get_future();
        thread_ = std::jthread([this, options = std::move(options), signal = std::move(ready)](std::stop_token stop) mutable {
            bool signaled = false;
            try {
                using namespace transport; using namespace std::chrono_literals;
                platform::linux::IpcEndpoint path(options.endpoint_directory); auto context = shared_context(); auto peers = permissions(options.peers);
                Zap zap(*context, peers, true); ReadListeners listeners(*context, path, options); Clock clock({});
                if (!clock.check()) { throw std::runtime_error("fixture_clock"); }
                const auto server = transport::uuid(), other_server = transport::uuid();
                Message cached; ByteBudget budget; Buffer event_bytes; std::int64_t captured = -1; std::uint64_t sequence = 0;
                signal.set_value(); signaled = true;
                while (!stop.stop_requested()) {
                    const auto now = clock.check(); if (!now) { throw std::runtime_error("fixture_clock"); }
                    if (captured < 0 || *now - captured >= 200'000'000) {
                        captured = *now; sequence += 1 + skip.exchange(0); Header h;
                        h.kind = MessageKind::status_event; h.host_boot = clock.boot(); h.clock = clock.identity(); h.server_instance = server;
                        h.sampled_ns = captured; h.sequence = sequence;
                        auto value = test::snapshot(); value.status_revision = sequence; cached = {h, std::move(value)};
                        event_bytes.reset(); event_bytes = Buffer(budget, cached, Channel::status_feed);
                        if (!event_bytes.data) { throw std::runtime_error("fixture_encode"); }
                        if (publishing) { (void)listeners.status()->send(zmq::buffer(event_bytes.data.get(), event_bytes.size), zmq::send_flags::dontwait); }
                    }
                    if (!readable(listeners.query(), 2)) { continue; }
                    zmq::message_t route, body;
                    if (!listeners.query().recv(route, zmq::recv_flags::dontwait) || !route.more() ||
                        !listeners.query().recv(body, zmq::recv_flags::dontwait) || body.more()) { throw std::runtime_error("fixture_framing"); }
                    auto decoded = decode({static_cast<const char*>(body.data()), body.size()}, Channel::rpc_request);
                    if (!decoded.successful()) { continue; }
                    auto& request = *decoded.value; Message reply;
                    reply.header = request.header; auto& header = reply.header; header.kind = MessageKind::reply;
                    header.expected_server.reset(); header.server_instance = server; header.host_boot = clock.boot(); header.clock = clock.identity(); header.sampled_ns = *now;
                    if (const auto* hello = std::get_if<HelloRequest>(&request.payload)) {
                        auto negotiated = negotiate(*hello, {offer(true), features(true), "synthetic-feed"});
                        if (!negotiated.successful()) { throw std::runtime_error("fixture_hello"); } reply.payload = *negotiated.value;
                    } else if (std::holds_alternative<GetSnapshot>(request.payload)) {
                        if (!snapshots) { continue; } reply.payload = cached.payload; header.sampled_ns = cached.header.sampled_ns; header.sequence = cached.header.sequence;
                    } else {
                        ServiceStatus status; status.lifecycle = domain::RuntimeLifecycle::running; status.startup_finished = true; reply.payload = status;
                    }
                    const auto fault = std::holds_alternative<HelloRequest>(request.payload) ? RpcFault::none : rpc_fault.load();
                    if (fault == RpcFault::server_mismatch) { header.server_instance = other_server; }
                    if (fault != RpcFault::none && fault != RpcFault::server_mismatch && fault != RpcFault::multipart) {
                        const auto code = fault == RpcFault::view_unavailable ? ErrorCode::view_unavailable :
                            fault == RpcFault::view_changed ? ErrorCode::view_changed :
                            fault == RpcFault::bad_request ? ErrorCode::bad_request : ErrorCode::server_changed;
                        header.sequence.reset(); reply.payload = ErrorPayload{code};
                    }
                    Buffer bytes(budget, reply, Channel::rpc_reply); if (!bytes.data) { throw std::runtime_error("fixture_encode"); }
                    bool route_sent = false;
                    try {
                        route_sent = listeners.query().send(zmq::buffer(route.data(), route.size()), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value();
                        if (route_sent && fault == RpcFault::multipart) {
                            for (unsigned i = 0; i < 10; ++i) {
                                if (!listeners.query().send(zmq::buffer("bad", 3), zmq::send_flags::dontwait | (i == 9 ? zmq::send_flags::none : zmq::send_flags::sndmore))) { throw std::runtime_error("fixture_partial_send"); }
                            }
                        } else if (route_sent && !listeners.query().send(zmq::buffer(bytes.data.get(), bytes.size), zmq::send_flags::dontwait)) { throw std::runtime_error("fixture_partial_send"); }
                    } catch (const zmq::error_t& error) { if (route_sent || (error.num() != EAGAIN && error.num() != EHOSTUNREACH)) { throw; } }
                }
            } catch (...) {
                failed_ = true;
                if (!signaled) { try { signal.set_exception(std::current_exception()); } catch (...) {} }
            }
        });
        future.get();
    }
    ~ScriptedFeed() { thread_.request_stop(); if (thread_.joinable()) { thread_.join(); } }
    [[nodiscard]] bool failed() const noexcept { return failed_; }
private:
    std::atomic<bool> failed_{false}; std::jthread thread_;
};
}  // namespace sbk::edge::ipc::test
