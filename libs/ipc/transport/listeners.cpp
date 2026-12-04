#include "listeners.hpp"
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace sbk::edge::ipc::transport {
using Steady = std::chrono::steady_clock;
using namespace std::chrono_literals;
class ReadListeners::Listener final {
public:
    Listener(zmq::context_t& context, platform::linux::IpcEndpoint& path, const std::filesystem::path& key,
             platform::linux::IpcChannel channel, std::string_view domain, int high_water_mark = 4,
             std::uint32_t request_bytes = limits::request_bytes)
        : socket(context, channel == platform::linux::IpcChannel::query ? zmq::socket_type::router : zmq::socket_type::pub),
          monitor(context, zmq::socket_type::pair) {
        const bool rpc = channel == platform::linux::IpcChannel::query;
        configure(socket, request_bytes); configure(monitor, 4096);
        if (rpc) {
            if (high_water_mark < 1) { throw std::invalid_argument("ipc_hwm"); }
            socket.set(zmq::sockopt::sndhwm, high_water_mark);
            socket.set(zmq::sockopt::rcvhwm, high_water_mark);
            socket.set(zmq::sockopt::router_mandatory, 1);
        }
        else { socket.set(zmq::sockopt::sndhwm, 2); socket.set(zmq::sockopt::rcvhwm, 2); }
        server_key(socket, key, domain);
        static std::atomic<std::uint64_t> serial{0};
        const auto address = "inproc://read.listener.monitor." + std::to_string(++serial);
        if (::zmq_socket_monitor(socket.handle(), address.c_str(), ZMQ_EVENT_CLOSED | ZMQ_EVENT_CLOSE_FAILED)) {
            throw std::runtime_error("ipc_monitor");
        }
        monitor.connect(address); path.before_bind(channel); socket.bind(path.uri(channel)); bound = true;
        try { path.bound(channel); } catch (...) { request_close(); await_closed(Steady::now() + 1000ms); throw; }
    }
    ~Listener() { request_close(); await_closed(Steady::now() + 1000ms); }
    void request_close() noexcept {
        if (bound && !closing) { try { socket.close(); closing = true; } catch (...) { std::terminate(); } }
    }
    void await_closed(Steady::time_point deadline) noexcept {
        if (!bound) { return; }
        try {
            bool closed = false;
            while (!closed && Steady::now() < deadline) {
                zmq_pollitem_t item{monitor.handle(), 0, ZMQ_POLLIN, 0};
                if (::zmq_poll(&item, 1, 5) < 0 && errno != EINTR) { std::terminate(); }
                if (!(item.revents & ZMQ_POLLIN)) { continue; }
                zmq::message_t event, endpoint;
                if (!monitor.recv(event, zmq::recv_flags::dontwait) || !event.more() || event.size() != 6 ||
                    !monitor.recv(endpoint, zmq::recv_flags::dontwait) || endpoint.more()) { std::terminate(); }
                std::uint16_t kind{}; std::memcpy(&kind, event.data(), sizeof(kind));
                if (kind == ZMQ_EVENT_CLOSE_FAILED) { std::terminate(); }
                closed = kind == ZMQ_EVENT_CLOSED;
            }
            if (!closed) { std::terminate(); }
            bound = false; monitor.close();
        } catch (...) { std::terminate(); }
    }
    zmq::socket_t socket, monitor;
    bool bound{false}, closing{false};
};
ReadListeners::ReadListeners(zmq::context_t& context, platform::linux::IpcEndpoint& path, const QueryServerOptions& options) {
    query_ = std::make_unique<Listener>(context, path, options.secret_key_file, platform::linux::IpcChannel::query, rpc_domain);
    if (options.status_enabled) { status_ = std::make_unique<Listener>(context, path, options.secret_key_file, platform::linux::IpcChannel::status, status_domain); }
}
ReadListeners::ReadListeners(zmq::context_t& context, platform::linux::IpcEndpoint& path,
                             const std::filesystem::path& key, std::string_view domain, int high_water_mark, std::uint32_t request_bytes) {
    query_ = std::make_unique<Listener>(context, path, key, platform::linux::IpcChannel::query, domain, high_water_mark, request_bytes);
}
ReadListeners::~ReadListeners() {
    const auto deadline = Steady::now() + 1000ms;
    if (query_) { query_->request_close(); }
    if (status_) { status_->request_close(); }
    if (query_) { query_->await_closed(deadline); }
    if (status_) { status_->await_closed(deadline); }
}
zmq::socket_t& ReadListeners::query() noexcept { return query_->socket; }
zmq::socket_t* ReadListeners::status() noexcept { return status_ ? &status_->socket : nullptr; }
}  // namespace sbk::edge::ipc::transport
