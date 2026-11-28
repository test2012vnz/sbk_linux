#include <sbk_edge/ipc/manager_config/server.hpp>
#include "../transport/listeners.hpp"
#include "transport_support.hpp"
#include <deque>
#include <stdexcept>

namespace sbk::edge::ipc::manager_config {
namespace {
using namespace support;
using namespace transport;
struct Session {
    std::size_t principal{};
    std::string route;
    Uuid client{}, key{};
    HelloReply hello;
    std::int64_t used{};
};
struct Job {
    Uuid key;
    Message request;
};
bool has(const Peer& p, Role role) { return (p.roles & static_cast<unsigned>(role)) != 0; }
struct Access { bool allowed; std::string_view feature; };
Access access(const Peer& p, const Payload& body) {
    if (std::holds_alternative<GetOwnerStatus>(body)) { return {has(p, Role::status_reader), features[0]}; }
    if (const auto* desired = std::get_if<GetDesired>(&body)) {
        return desired->kind == ProjectionKind::site ? Access{has(p, Role::site_reader), features[1]} :
            Access{has(p, Role::network_owner), features[2]};
    }
    return {has(p, Role::network_owner), features[3]};
}
}
class Server::Impl {
public:
    explicit Impl(ServerOptions value) : options(std::move(value)), clock(options.clock) {}
    void start() {
        if (started || !options.handler || !negotiate(HelloRequest{}, options.build_id)) { throw std::invalid_argument("manager_ipc_options"); }
        started = true;
        std::promise<void> ready;
        auto future = ready.get_future();
        worker = std::jthread([this, signal = std::move(ready)](std::stop_token stop) mutable { run(stop, signal); });
        future.get();
    }
    void stop() noexcept { worker.request_stop(); if (worker.joinable()) { worker.join(); } }
private:
    ServerOptions options;
    Clock clock;
    bool started{};
    std::jthread worker;
    Uuid instance{};
    std::vector<Session> sessions;
    std::deque<Job> pending;

    void send(zmq::socket_t& socket, const std::string& route, const Message& req, Payload payload, Limits effective) {
        const auto now = clock.check();
        if (!now || !fresh(req.header, clock, *now)) { return; }
        auto h = req.header;
        h.kind = MessageKind::reply;
        h.expected_server.reset();
        h.server_instance = instance;
        h.sampled_ns = *now;
        const bool control = std::holds_alternative<Error>(payload);
        Frame frame({h, std::move(payload)}, effective, control);
        std::optional<Frame> overflow;
        const Frame* response = &frame;
        if (!frame.bytes) {
            overflow.emplace(Message{h, Error{ErrorCode::resource_limit}}, effective, true);
            response = &*overflow;
        }
        if (!response->bytes) { return; }
        bool routed = false;
        try {
            routed = socket.send(zmq::buffer(route), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value();
            if (routed && !socket.send(zmq::buffer(response->bytes.get(), response->size), zmq::send_flags::dontwait)) {
                throw std::runtime_error("manager_ipc_partial_send");
            }
        } catch (const zmq::error_t& e) {
            if (routed || (e.num() != EAGAIN && e.num() != EHOSTUNREACH)) { throw; }
        }
    }
    void receive(zmq::socket_t& socket, std::int64_t now) {
        Credit scratch(process_budget(), request_cap);
        if (!scratch) { return; }
        zmq::message_t route, body;
        if (!socket.recv(route, zmq::recv_flags::dontwait)) { return; }
        if (!route.more() || !socket.recv(body, zmq::recv_flags::dontwait)) { throw std::runtime_error("manager_ipc_framing"); }
        if (body.more()) {
            Credit drain_credit(process_budget(), limits::reply_bytes);
            if (!drain_credit || !drain(socket, true)) { throw std::runtime_error("manager_ipc_framing"); }
            return;
        }
        if (route.size() == 0 || route.size() > 64 || body.size() > request_cap) { return; }
        const char* user = ::zmq_msg_gets(body.handle(), "User-Id");
        const auto who = std::find_if(options.peers.begin(), options.peers.end(), [&](const Peer& p) { return user && p.principal == user; });
        if (who == options.peers.end()) { return; }
        const auto principal = static_cast<std::size_t>(who - options.peers.begin());
        auto decoded = decode(view(body), MessageKind::request);
        const auto sampled = clock.check();
        if (!decoded.successful() || !sampled || !fresh(decoded.value->header, clock, *sampled)) { return; }
        auto& req = *decoded.value;
        const std::string address(view(route));
        auto session = std::find_if(sessions.begin(), sessions.end(), [&](const Session& s) {
            return s.principal == principal && s.route == address && s.client == *req.header.client_instance;
        });
        if (const auto* hello = std::get_if<HelloRequest>(&req.payload)) {
            auto choice = negotiate(*hello, options.build_id);
            if (!choice) { send(socket, address, req, Error{ErrorCode::unsupported_feature}, {}); return; }
            if (session == sessions.end()) {
                if (std::count_if(sessions.begin(), sessions.end(), [&](const auto& s) { return s.principal == principal; }) >= 4) {
                    send(socket, address, req, Error{ErrorCode::busy}, {}); return;
                }
                sessions.push_back({principal, address, *req.header.client_instance, uuid(), *choice, now});
            } else {
                if (choice->features != session->hello.features || choice->limits != session->hello.limits) {
                    send(socket, address, req, Error{ErrorCode::bad_request}, {}); return;
                }
                session->used = now;
            }
            send(socket, address, req, *choice, choice->limits);
            return;
        }
        if (req.header.expected_server != instance || session == sessions.end()) {
            send(socket, address, req, Error{ErrorCode::server_changed}, {}); return;
        }
        const auto permission = access(*who, req.payload);
        if (!permission.allowed) { send(socket, address, req, Error{ErrorCode::forbidden}, session->hello.limits); return; }
        if (!selected(session->hello, permission.feature)) {
            send(socket, address, req, Error{ErrorCode::unsupported_feature}, session->hello.limits); return;
        }
        if (body.size() > session->hello.limits.request) {
            send(socket, address, req, Error{ErrorCode::resource_limit}, session->hello.limits); return;
        }
        const auto duplicate = std::any_of(pending.begin(), pending.end(), [&](const Job& job) {
            return job.key == session->key && job.request.header.request_id == req.header.request_id;
        });
        if (duplicate) { return; }
        // Requests have a separate bounded decoded queue. No encoded reply is cached here.
        const auto count = std::count_if(pending.begin(), pending.end(), [&](const Job& job) {
            const auto existing = std::find_if(sessions.begin(), sessions.end(), [&](const Session& s) { return s.key == job.key; });
            return existing != sessions.end() && existing->principal == principal;
        });
        if (pending.size() >= 32 || count >= 4) {
            send(socket, address, req, Error{ErrorCode::busy}, session->hello.limits); return;
        }
        session->used = now;
        pending.push_back({session->key, std::move(req)});
    }
    void run(std::stop_token stop, std::promise<void>& ready) noexcept {
        bool signaled = false;
        try {
            std::vector<PeerPermission> keys;
            if (options.peers.size() > 8) { throw std::invalid_argument("manager_ipc_peers"); }
            for (const auto& p : options.peers) {
                if (!p.roles || (p.roles & ~7U)) { throw std::invalid_argument("manager_ipc_role"); }
                keys.push_back({p.public_key, p.principal, true});
            }
            auto peers = permissions(keys);
            auto context = shared_context();
            platform::linux::IpcEndpoint endpoint(options.directory);
            Zap zap(*context, peers, std::string_view(manager_domain));
            ReadListeners listener(*context, endpoint, options.secret_key, manager_domain);
            instance = uuid();
            if (!clock.check()) { throw std::runtime_error("manager_ipc_clock"); }
            ready.set_value(); signaled = true;
            auto& socket = listener.query();
            while (!stop.stop_requested() && !zap.failed()) {
                const auto now = clock.check();
                if (!now) { break; }
                std::erase_if(sessions, [&](const Session& s) { return *now - s.used >= 5'000'000'000LL; });
                options.handler->tick(*now);
                // Read at most four frames per pass so callbacks and clock checks make progress.
                for (int i = 0; i < 4 && readable(socket); ++i) { receive(socket, *now); }
                for (auto it = pending.begin(); it != pending.end();) {
                    const auto t = clock.check();
                    if (!t || !fresh(it->request.header, clock, *t)) { it = pending.erase(it); continue; }
                    const auto session = std::find_if(sessions.begin(), sessions.end(), [&](const Session& s) { return s.key == it->key; });
                    if (session == sessions.end()) { it = pending.erase(it); continue; }
                    const auto& h = it->request.header;
                    auto reply = options.handler->handle({options.peers[session->principal].principal, session->key,
                        *h.request_id, *t, *h.deadline_ns, selected(session->hello, desired_network_v2),
                        selected(session->hello, apply_network_v2)}, it->request.payload);
                    if (!reply) { ++it; continue; }
                    const auto feature = required_reply_feature(*reply);
                    if (!feature.empty() && !selected(session->hello, feature)) {
                        *reply = Error{ErrorCode::unsupported_feature};
                    }
                    send(socket, session->route, it->request, std::move(*reply), session->hello.limits);
                    it = pending.erase(it);
                }
                (void)readable(socket, 5);
            }
        } catch (...) {
            if (!signaled) {
                try { ready.set_exception(std::make_exception_ptr(std::runtime_error("manager_ipc_start"))); } catch (...) {}
            }
        }
        pending.clear(); sessions.clear();
        if (options.handler) { options.handler->closed(); }
    }
};
Server::Server(ServerOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Server::~Server() { stop(); }
void Server::start() { impl_->start(); }
void Server::stop() noexcept { impl_->stop(); }
}
