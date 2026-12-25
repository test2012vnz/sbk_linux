#include <sbk_edge/ipc/manager_config/server.hpp>
#include "../transport/listeners.hpp"
#include "credential_multipart.hpp"
#include "credential_secret_frame.hpp"
#include "transport_support.hpp"
#include <algorithm>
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
struct CredentialSlot {
    std::size_t principal{};
    std::string route;
    Uuid session{}, client{}, delivery_id{};
    std::uint64_t generation{};
};
struct CompletedCredentialAck {
    std::size_t principal{};
    Uuid delivery_id{};
    std::uint64_t generation{};
};
bool has(const Peer& p, Role role) { return (p.roles & static_cast<unsigned>(role)) != 0; }
struct Access { bool allowed; std::string_view feature; std::string_view additional_feature{}; };
Access access(const Peer& p, const Payload& body) {
    if (std::holds_alternative<WanOperationRequest>(body)) { return {has(p, Role::wan_writer), wan_operation_v1}; }
    if (std::holds_alternative<GetNetworkObservation>(body)) { return {has(p, Role::network_reader), network_observed_v1}; }
    if (std::holds_alternative<PublishNetworkObservation>(body)) { return {has(p, Role::network_owner), network_observed_v1}; }
    if (std::holds_alternative<PublishNetworkPolicyProof>(body)) { return {has(p, Role::network_owner), network_policy_proof_v1}; }
    if (std::holds_alternative<GetAlarmView>(body)) { return {has(p, Role::alarm_reader), mx05_alarms_v1}; }
    if (std::holds_alternative<AlarmAckRequest>(body)) { return {has(p, Role::alarm_acknowledger), mx05_alarms_v1}; }
    if (const auto* branch=std::get_if<BranchRequest>(&body)) {
        return source_maintenance_action(branch->action)?Access{has(p,Role::source_maintenance_operator),source_maintenance_v1,config_branches_v1}:
            Access{has(p,Role::branch_operator),config_branches_v1};
    }
    if (const auto* query = std::get_if<ArchiveCatalogQuery>(&body)) {
        return {has(p, std::holds_alternative<ArchiveCatalogData>(query->action) ? Role::archive_publisher : Role::catalog_reader), archive_catalog_v1};
    }
    if (const auto* catalog = std::get_if<GetConfigCatalog>(&body)) {
        return {has(p, Role::catalog_reader), catalog->storage_inventory ? storage_inventory_v1 :
            (catalog->owner == CatalogOwner::time_policy ? time_policy_catalog_v1 : config_catalog_read_v1),
            catalog->storage_inventory && catalog->owner == CatalogOwner::time_policy ? time_policy_catalog_v1 : std::string_view{}};
    }
    if (std::holds_alternative<GetTimeStatus>(body)) { return {has(p, Role::time_reader), time_read_v1}; }
    if (std::holds_alternative<GetPollingConfig>(body) || std::holds_alternative<SubmitPollingReceipt>(body)) {
        return {has(p, Role::runtime_owner), polling_v1};
    }
    if (std::holds_alternative<CredentialBundleRequest>(body) ||
        std::holds_alternative<CredentialBundleAckRequest>(body)) {
        return {has(p, Role::credential_consumer), credential_delivery_v1};
    }
    if (std::holds_alternative<GetOwnerStatus>(body)) { return {has(p, Role::status_reader), features[0]}; }
    if (const auto* desired = std::get_if<GetDesired>(&body)) {
        return desired->kind == ProjectionKind::site ? Access{has(p, Role::site_reader), features[1]} :
            Access{has(p, Role::network_owner) || has(p, Role::network_reader) || has(p, Role::wan_writer), features[2]};
    }
    return {has(p, Role::network_owner), features[3]};
}
}
class Server::Impl {
public:
    explicit Impl(ServerOptions value)
        : options(std::move(value)), clock(options.clock),
          low_memory_profile(options.resource_profile == ResourceProfile::low_memory_256_mib) {}
    void start() {
        if (started || !options.handler || !negotiate(HelloRequest{}, options.build_id)||
            (options.enable_source_maintenance&&!options.enable_config_branches)) { throw std::invalid_argument("manager_ipc_options"); }
        started = true;
        std::promise<void> ready;
        auto future = ready.get_future();
        worker = std::jthread([this, signal = std::move(ready)](std::stop_token stop) mutable { run(stop, signal); });
        future.get();
    }
    void stop() noexcept { worker.request_stop(); if (worker.joinable()) { worker.join(); } }
    ClockFailure clock_failure() const noexcept { return clock.failure(); }
private:
    ServerOptions options;
    Clock clock;
    const bool low_memory_profile;
    bool started{};
    std::jthread worker;
    Uuid instance{};
    std::vector<Session> sessions;
    std::deque<Job> pending;
    std::optional<CredentialSlot> credential_slot;
    std::deque<CompletedCredentialAck> completed_credential_acks;

    bool send(zmq::socket_t& socket, const std::string& route, const Message& req, Payload payload, Limits effective) {
        // A credential-capable Hello can advertise 160 KiB. Its ordinary
        // replies still follow the board profile's cap.
        if (low_memory_profile) { effective.reply = std::min(effective.reply, low_memory::regular_reply_bytes); }
        // The regular reply path is single-frame. Until a caller supplies a secret frame,
        // never publish a descriptor without its corresponding binary bundle.
        if (std::holds_alternative<CredentialBundleReply>(payload)) {
            payload = Error{ErrorCode::unsupported_feature};
        }
        const auto now = clock.check();
        if (!now || !fresh(req.header, clock, *now)) { return false; }
        auto h = req.header;
        h.kind = MessageKind::reply;
        h.expected_server.reset();
        h.server_instance = instance;
        h.sampled_ns = *now;
        const bool control = std::holds_alternative<Error>(payload);
        Frame frame({h, std::move(payload)}, effective, control);
        std::optional<Frame> overflow;
        Frame* response = &frame;
        if (!frame.bytes) {
            overflow.emplace(Message{h, Error{ErrorCode::resource_limit}}, effective, true);
            response = &*overflow;
        }
        if (!response->bytes) { return false; }
        auto outbound = response->take_message();
        if (!outbound) { return false; }
        bool routed = false;
        try {
            routed = socket.send(zmq::buffer(route), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value();
            if (!routed) { return false; }
            if (routed && !socket.send(std::move(*outbound), zmq::send_flags::dontwait)) {
                throw std::runtime_error("manager_ipc_partial_send");
            }
            return true;
        } catch (const zmq::error_t& e) {
            if (routed || (e.num() != EAGAIN && e.num() != EHOSTUNREACH)) { throw; }
            return false;
        }
    }
    bool send_credential(zmq::socket_t& socket, const Session& session, const Message& request,
                         const CredentialBundleRequest& binding, const RequestContext& context, bool& delivered) {
        delivered = false;
        if (!options.credential_source) { return send(socket, session.route, request, Error{ErrorCode::unsupported_feature}, session.hello.limits); }
        std::optional<CredentialBundleMaterial> material;
        try { material = options.credential_source->read(context, binding); }
        catch (...) { return send(socket, session.route, request, Error{ErrorCode::internal}, session.hello.limits); }
        if (!material || !material->pin || material->generation != binding.generation ||
            material->credential_ref != binding.credential_ref || material->trust_ref != binding.trust_ref ||
            material->bytes.empty() ||
            material->bytes.size() > credential_bundle_max_bytes) {
            return send(socket, session.route, request, Error{ErrorCode::view_unavailable}, session.hello.limits);
        }
        const auto descriptor = describe_credential_bundle(material->bytes);
        if (!descriptor || !parse_credential_bundle(material->bytes, *descriptor).successful()) {
            return send(socket, session.route, request, Error{ErrorCode::internal}, session.hello.limits);
        }
        CredentialBundleReply reply{binding.generation, binding.credential_ref, binding.trust_ref, *descriptor};
        const auto now = clock.check();
        if (!now || !fresh(request.header, clock, *now)) { return false; }
        auto header = request.header;
        header.kind = MessageKind::reply; header.expected_server.reset(); header.server_instance = instance;
        header.sampled_ns = *now;
        Frame metadata(Message{header, reply}, session.hello.limits);
        auto secret = make_credential_secret_message(process_budget(), material->bytes);
        if (!metadata.bytes || !secret) {
            return send(socket, session.route, request, Error{ErrorCode::resource_limit}, session.hello.limits);
        }
        auto metadata_message = metadata.take_message();
        if (!metadata_message) {
            return send(socket, session.route, request, Error{ErrorCode::resource_limit}, session.hello.limits);
        }
        bool routed = false;
        try {
            routed = socket.send(zmq::buffer(session.route), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value();
            if (!routed) { return false; }
            if (!socket.send(std::move(*metadata_message),
                             zmq::send_flags::dontwait | zmq::send_flags::sndmore) ||
                !socket.send(std::move(*secret), zmq::send_flags::dontwait)) {
                throw std::runtime_error("manager_ipc_partial_credential_send");
            }
            delivered = true;
            return true;
        } catch (const zmq::error_t& error) {
            if (routed || (error.num() != EAGAIN && error.num() != EHOSTUNREACH)) { throw; }
            return false;
        }
    }
    [[nodiscard]] std::uint32_t request_receive_cap() const noexcept {
        if (options.enable_config_branches) { return branch_request_cap; }
        return options.enable_network_observation ? network_observation_message_cap : request_cap;
    }
    void receive(zmq::socket_t& socket, std::int64_t now) {
        const auto receive_cap = request_receive_cap();
        Credit scratch(process_budget(), receive_cap);
        if (!scratch) { return; }
        zmq::message_t route, body;
        SecretMessageWiper wipe_body(body);
        if (!socket.recv(route, zmq::recv_flags::dontwait)) { return; }
        if (!route.more() || !socket.recv(body, zmq::recv_flags::dontwait)) { throw std::runtime_error("manager_ipc_framing"); }
        if (body.more()) {
            const auto remaining = body.size() <= receive_cap ? receive_cap - body.size() : 0U;
            if (!drain_and_wipe(socket, true, remaining)) { throw std::runtime_error("manager_ipc_framing"); }
            return;
        }
        if (route.size() == 0 || route.size() > 64 || body.size() > receive_cap) { return; }
        const char* user = ::zmq_msg_gets(body.handle(), "User-Id");
        const auto who = std::find_if(options.peers.begin(), options.peers.end(), [&](const Peer& p) { return user && p.principal == user; });
        if (who == options.peers.end()) { return; }
        const auto principal = static_cast<std::size_t>(who - options.peers.begin());
        auto decoded = decode(view(body), MessageKind::request,Limits{receive_cap,legacy_reply_cap});
        const auto sampled = clock.check();
        if (!decoded.successful() || !sampled || !fresh(decoded.value->header, clock, *sampled)) { return; }
        auto& req = *decoded.value;
        const std::string address(view(route));
        auto session = std::find_if(sessions.begin(), sessions.end(), [&](const Session& s) {
            return s.principal == principal && s.route == address && s.client == *req.header.client_instance;
        });
        if (const auto* hello = std::get_if<HelloRequest>(&req.payload)) {
            auto choice = negotiate(*hello, options.build_id, {},
                has(*who, Role::credential_consumer) && static_cast<bool>(options.credential_source),
                options.enable_polling && has(*who, Role::runtime_owner), options.enable_time && has(*who, Role::time_reader),
                options.enable_config_catalog && has(*who, Role::catalog_reader),
                options.enable_archive_catalog && (has(*who, Role::archive_publisher) || has(*who, Role::catalog_reader)),
                options.enable_time_policy_catalog && has(*who, Role::catalog_reader),
                options.enable_storage_inventory && has(*who, Role::catalog_reader),
                options.enable_config_branches && (has(*who, Role::branch_operator)||has(*who,Role::source_maintenance_operator)),
                options.enable_source_maintenance&&has(*who,Role::source_maintenance_operator),
                options.require_polling_v2 && has(*who, Role::runtime_owner),
                options.enable_mx05_alarms && (has(*who, Role::alarm_reader) || has(*who, Role::alarm_acknowledger)),
                options.enable_network_observation && (has(*who, Role::network_owner) || has(*who, Role::network_reader)),
                options.enable_wan_operation && has(*who, Role::wan_writer),
                options.enable_network_policy_proof && has(*who, Role::network_owner));
            if (!choice) { send(socket, address, req, Error{ErrorCode::unsupported_feature}, {}); return; }
            if (low_memory_profile && !selected(*choice, credential_delivery_v1)) {
                choice->limits.reply = std::min(choice->limits.reply, low_memory::regular_reply_bytes);
            }
            if (session == sessions.end()) {
                const std::size_t session_limit = low_memory_profile ? low_memory::sessions_per_principal :
                    (options.credential_source ? 1U : 4U);
                const auto count = std::count_if(sessions.begin(), sessions.end(),
                    [&](const auto& s) { return s.principal == principal; });
                if (static_cast<std::size_t>(count) >= session_limit) {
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
        if (!selected(session->hello, permission.feature) ||
            (options.require_polling_v2 && permission.feature == polling_v1 && !selected(session->hello, polling_v2)) ||
            (!permission.additional_feature.empty() && !selected(session->hello, permission.additional_feature))) {
            send(socket, address, req, Error{ErrorCode::unsupported_feature}, session->hello.limits); return;
        }
        const auto admitted_cap = (std::holds_alternative<PublishNetworkObservation>(req.payload) ||
            std::holds_alternative<PublishNetworkPolicyProof>(req.payload))
            ? network_observation_message_cap : session->hello.limits.request;
        if (body.size() > admitted_cap) {
            send(socket, address, req, Error{ErrorCode::resource_limit}, session->hello.limits); return;
        }
        if (const auto* credential = std::get_if<CredentialBundleRequest>(&req.payload)) {
            const bool queued = std::any_of(pending.begin(), pending.end(), [](const Job& job) {
                return std::holds_alternative<CredentialBundleRequest>(job.request.payload);
            });
            if (credential_slot || queued) {
                send(socket, address, req, Error{ErrorCode::busy}, session->hello.limits); return;
            }
            (void)credential;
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
        const std::size_t pending_limit = low_memory_profile ? low_memory::pending_total : 32;
        const std::size_t pending_per_peer = low_memory_profile ? low_memory::manager_pending_per_principal : 4;
        if (pending.size() >= pending_limit || static_cast<std::size_t>(count) >= pending_per_peer) {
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
            constexpr auto known_roles = static_cast<unsigned>(Role::status_reader) |
                static_cast<unsigned>(Role::site_reader) | static_cast<unsigned>(Role::network_owner) |
                static_cast<unsigned>(Role::credential_consumer) | static_cast<unsigned>(Role::runtime_owner) |
                static_cast<unsigned>(Role::time_reader) | static_cast<unsigned>(Role::catalog_reader) | static_cast<unsigned>(Role::archive_publisher) |
                static_cast<unsigned>(Role::branch_operator)|static_cast<unsigned>(Role::source_maintenance_operator) |
                static_cast<unsigned>(Role::alarm_reader) | static_cast<unsigned>(Role::alarm_acknowledger) |
                static_cast<unsigned>(Role::network_reader) | static_cast<unsigned>(Role::wan_writer);
            for (const auto& p : options.peers) {
                if (!p.roles || (p.roles & ~known_roles)) { throw std::invalid_argument("manager_ipc_role"); }
                keys.push_back({p.public_key, p.principal, true});
            }
            auto peers = permissions(keys);
            auto context = shared_context();
            platform::linux::IpcEndpoint endpoint(options.directory);
            Zap zap(*context, peers, std::string_view(manager_domain));
            ReadListeners listener(*context, endpoint, options.secret_key, manager_domain,
                4, request_receive_cap());
            instance = uuid();
            if (!clock.check()) { throw std::runtime_error("manager_ipc_clock"); }
            ready.set_value(); signaled = true;
            auto& socket = listener.query();
            while (!stop.stop_requested() && !zap.failed()) {
                const auto now = clock.check();
                if (!now) { break; }
                std::erase_if(sessions, [&](const Session& s) {
                    if (credential_slot && credential_slot->session == s.key) { return false; }
                    if (*now - s.used < 5'000'000'000LL) { return false; }
                    return true;
                });
                options.handler->tick(*now);
                // Read at most four frames per pass so callbacks and clock checks make progress.
                for (int i = 0; i < 4 && readable(socket); ++i) { receive(socket, *now); }
                for (auto it = pending.begin(); it != pending.end();) {
                    const auto t = clock.check();
                    if (!t || !fresh(it->request.header, clock, *t)) { it = pending.erase(it); continue; }
                    const auto session = std::find_if(sessions.begin(), sessions.end(), [&](const Session& s) { return s.key == it->key; });
                    if (session == sessions.end()) { it = pending.erase(it); continue; }
                    const auto& h = it->request.header;
                    const RequestContext request_context{options.peers[session->principal].principal, session->key,
                        *h.request_id, *t, *h.deadline_ns, selected(session->hello, desired_network_v2),
                        selected(session->hello, apply_network_v2)};
                    if (const auto* binding = std::get_if<CredentialBundleRequest>(&it->request.payload)) {
                        if (credential_slot) {
                            (void)send(socket, session->route, it->request, Error{ErrorCode::busy}, session->hello.limits);
                        } else {
                            bool delivered = false;
                            (void)send_credential(socket, *session, it->request, *binding, request_context, delivered);
                            if (delivered) {
                                credential_slot = CredentialSlot{session->principal, session->route, session->key,
                                    *h.client_instance, *h.request_id, binding->generation};
                            }
                        }
                        it = pending.erase(it);
                        continue;
                    }
                    if (const auto* ack = std::get_if<CredentialBundleAckRequest>(&it->request.payload)) {
                        const auto matches_slot = credential_slot && credential_slot->principal == session->principal &&
                            credential_slot->session == session->key && credential_slot->route == session->route &&
                            credential_slot->client == *h.client_instance && credential_slot->delivery_id == ack->delivery_id &&
                            credential_slot->generation == ack->generation;
                        const auto completed = std::find_if(completed_credential_acks.begin(), completed_credential_acks.end(),
                            [&](const auto& item) { return item.principal == session->principal &&
                                item.delivery_id == ack->delivery_id && item.generation == ack->generation; });
                        if (matches_slot || completed != completed_credential_acks.end()) {
                            const CredentialBundleAckReply result{ack->delivery_id, ack->generation};
                            if (send(socket, session->route, it->request, result, session->hello.limits) && matches_slot) {
                                completed_credential_acks.push_back({session->principal, ack->delivery_id, ack->generation});
                                while (completed_credential_acks.size() > 32) { completed_credential_acks.pop_front(); }
                                credential_slot.reset();
                            }
                        } else {
                            (void)send(socket, session->route, it->request, Error{ErrorCode::bad_request}, session->hello.limits);
                        }
                        it = pending.erase(it);
                        continue;
                    }
                    auto reply = options.handler->handle(request_context, it->request.payload);
                    if (!reply) { ++it; continue; }
                    const auto feature = required_reply_feature(*reply);
                    const auto* catalog = std::get_if<ConfigCatalog>(&*reply);
                    const bool missing_time_feature = catalog && catalog->inventory && catalog->owner == CatalogOwner::time_policy &&
                        !selected(session->hello, time_policy_catalog_v1);
                    if ((!feature.empty() && !selected(session->hello, feature)) || missing_time_feature) {
                        *reply = Error{ErrorCode::unsupported_feature};
                    }
                    (void)send(socket, session->route, it->request, std::move(*reply), session->hello.limits);
                    it = pending.erase(it);
                }
                (void)readable(socket, 5);
            }
        } catch (...) {
            if (!signaled) {
                try { ready.set_exception(std::make_exception_ptr(std::runtime_error("manager_ipc_start"))); } catch (...) {}
            }
        }
        pending.clear(); sessions.clear(); credential_slot.reset(); completed_credential_acks.clear();
        if (options.handler) { options.handler->closed(); }
    }
};
Server::Server(ServerOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Server::~Server() { stop(); }
void Server::start() { impl_->start(); }
void Server::stop() noexcept { impl_->stop(); }
ClockFailure Server::clock_failure() const noexcept { return impl_->clock_failure(); }
}
