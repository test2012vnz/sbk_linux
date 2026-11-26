#include "internal.hpp"
#include "common.hpp"
#include "listeners.hpp"
#include <sbk_edge/ipc/compatibility.hpp>
#include <sbk_edge/ipc/projection.hpp>
#include <sbk_edge/platform/hardware_registry_store.hpp>
#include <sbk_edge/runtime/runtime_core.hpp>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <limits>
#include <stdexcept>
#include <unistd.h>

namespace sbk::edge::ipc::transport {
Buffer::Buffer(ByteBudget& ledger, const Message& message, Channel channel, const FrameLimits& frame_limits, bool control) {
    const auto count = encoded_size(message, channel, frame_limits);
    if (!count.successful() || !ledger.reserve(*count.value, control)) { return; }
    size = *count.value; budget = &ledger;
    try {
        data = std::make_unique<char[]>(size);
        if (!encode_into(message, channel, {data.get(), size}, frame_limits).successful()) { reset(); }
    } catch (...) { reset(); throw; }
}
}

namespace sbk::edge::ipc {
namespace {
using namespace transport;
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;
struct Pending {
    std::string route; std::size_t principal{}; Message request; Buffer reply;
    std::size_t request_bytes{}; bool prepared{false};
};
struct Session {
    Uuid client{}; std::string route; HelloReply hello; std::int64_t last_used{};
};
struct PrincipalState {
    std::vector<Session> sessions;
    double tokens{10}; std::int64_t token_time{};
};
ErrorCode admission_error(CodecError error) {
    switch (error) {
        case CodecError::deadline_expired: return ErrorCode::deadline_expired;
        case CodecError::server_changed: return ErrorCode::server_changed;
        case CodecError::view_changed: return ErrorCode::view_changed;
        case CodecError::unsupported_version: return ErrorCode::unsupported_version;
        case CodecError::unsupported_feature: return ErrorCode::unsupported_feature;
        case CodecError::resource_limit: return ErrorCode::resource_limit;
        case CodecError::clock_mismatch: case CodecError::clock_unavailable: case CodecError::clock_discontinuity:
            return ErrorCode::clock_domain_mismatch;
        default: return ErrorCode::bad_request;
    }
}
}

class QueryServer::Impl {
public:
    explicit Impl(QueryServerOptions o) : options(std::move(o)), clock(options.clock) {}
    QueryServerOptions options; Clock clock;
    mutable std::mutex metrics_mutex; std::mutex stop_mutex;
    QueryMetrics reported; std::jthread thread; bool started{false};
    void publish(QueryMetrics value, const ByteBudget& budget) {
        value.encoded_peak = budget.peak(); value.encoded_live = budget.used();
        std::lock_guard lock(metrics_mutex); reported = value;
    }
    void start() {
        std::lock_guard stop_lock(stop_mutex);
        if (started) { throw std::runtime_error("ipc_one_shot"); } started = true;
        if (!options.runtime.view || !options.runtime.diagnostics || !detail::build_id(options.build_id) ||
            options.resource_max_age_ns < limits::min_resource_max_age_ns ||
            options.resource_max_age_ns > limits::max_ttl_ns ||
            options.runtime.diagnostics().lifecycle != domain::RuntimeLifecycle::created || options.runtime.view() || !clock.check()) {
            throw std::runtime_error("ipc_bootstrap_policy");
        }
        int major{}, minor{}, patch{}; ::zmq_version(&major, &minor, &patch);
        if (major != 4 || minor != 3 || patch != 5 || !::zmq_has("curve") || !::zmq_has("ipc") || ::zmq_has("draft")) {
            throw std::runtime_error("ipc_provider_policy");
        }
        std::promise<void> ready; auto future = ready.get_future();
        thread = std::jthread([this, signal = std::move(ready)](std::stop_token stop) mutable { run(stop, signal); });
        future.get();
    }
    void stop() noexcept {
        std::lock_guard lock(stop_mutex); started = true; thread.request_stop(); if (thread.joinable()) { thread.join(); }
    }
    void run(std::stop_token stop, std::promise<void>& ready) noexcept {
        auto& budget = process_budget(); QueryMetrics stats; bool signaled = false;
        try {
            auto peers = permissions(options.peers);
            platform::linux::IpcEndpoint endpoint(options.endpoint_directory);
            auto context = shared_context();
            Zap zap(*context, peers, options.status_enabled);
            auto listener = std::make_unique<ReadListeners>(*context, endpoint, options);
            Uuid server = uuid(); std::uint64_t sequence = 0;
            std::vector<PrincipalState> principals(peers.size());
            std::vector<Pending> pending; pending.reserve(32);
            std::optional<Snapshot> cache; Buffer encoded_cache;
            std::int64_t cached_at = -1; ErrorCode cache_error = ErrorCode::view_unavailable; std::uint64_t published_sequence = 0;
            const auto clear = [&] { pending.clear(); cache.reset(); encoded_cache.reset(); cached_at = -1; for (auto& p : principals) { p.sessions.clear(); } };
            const auto reset = [&] {
                clear(); listener.reset(); stats.listener_closed = true;
                listener = std::make_unique<ReadListeners>(*context, endpoint, options); stats.listener_closed = false;
                server = uuid(); sequence = 0; published_sequence = 0; ++stats.resets;
            };
            const auto refresh = [&]() {
                const auto before = clock.check();
                if (!before) { cache.reset(); encoded_cache.reset(); return; }
                if (cached_at >= 0 && *before - cached_at < 200'000'000) { return; }
                cache.reset(); encoded_cache.reset();
                if (sequence >= std::numeric_limits<std::uint64_t>::max() - 1) { cache_error = ErrorCode::shutting_down; return; }
                cached_at = *before; ++sequence; ++stats.captures;
                const auto view = options.runtime.view(); const auto domain_now = Steady::now(); const auto after = clock.check();
                cache_error = ErrorCode::view_unavailable;
                Header h; h.kind = MessageKind::status_event; h.host_boot = clock.boot(); h.clock = clock.identity();
                h.sampled_ns = cached_at; h.server_instance = server; h.sequence = sequence;
                if (!after || *after - *before > limits::capture_budget_ns) { cache_error = ErrorCode::clock_domain_mismatch; }
                else if (view) {
                    auto projected = project_snapshot(*view, {*before, *after, domain_now, options.resource_max_age_ns});
                    if (!projected.successful()) { cache_error = ErrorCode::internal; }
                    else {
                        // Check the largest fixed v1 RPC wrapper before committing
                        // the same sample to the shared status/query cache.
                        auto rpc = h; rpc.kind = MessageKind::reply; rpc.request_id = server; rpc.client_instance = server;
                        rpc.deadline_ns = std::numeric_limits<std::int64_t>::max();
                        if (!encoded_size({rpc, *projected.value}, Channel::rpc_reply).successful()) { cache_error = ErrorCode::resource_limit; }
                        else {
                            encoded_cache = Buffer(budget, {h, *projected.value}, Channel::status_feed);
                            if (encoded_cache.data) { cache = std::move(*projected.value); }
                            else { cache_error = ErrorCode::resource_limit; }
                        }
                    }
                }
                if (!cache) { encoded_cache = Buffer(budget, {h, ViewUnavailable{cache_error}}, Channel::status_feed, {}, true); }
            };
            ready.set_value(); signaled = true;
            while (!stop.stop_requested()) {
                const auto now = clock.check();
                if (!now || zap.failed()) {
                    clear(); stats.clock_failed = clock.failed(); stats.failed = zap.failed();
                    publish(stats, budget); break;
                }
                if (sequence >= std::numeric_limits<std::uint64_t>::max() - 1) { reset(); }
                if (options.status_enabled) {
                    refresh();
                    if (encoded_cache.data && sequence != published_sequence) {
                        published_sequence = sequence; const auto send_time = clock.check();
                        if (!send_time) { continue; }
                        if (listener->status()->send(zmq::buffer(encoded_cache.data.get(), encoded_cache.size), zmq::send_flags::dontwait)) { ++stats.published; }
                        else { ++stats.publication_drops; }
                    }
                }
                // A bounded receive batch cannot starve expiry/send/idle guard.
                bool reset_needed = false;
                for (unsigned batch = 0; batch < 32 && readable(listener->query()); ++batch) {
                    constexpr auto receive_credit = 2 * limits::request_bytes + 256;
                    if (budget.used() > encoded_budget_bytes - receive_credit) { break; }
                    Credit incoming(budget, receive_credit, true);
                    if (!incoming) { break; }
                    zmq::message_t route, body;
                    if (!listener->query().recv(route, zmq::recv_flags::dontwait)) { break; }
                    if (!route.more() || route.size() == 0 || route.size() > 64 ||
                        !listener->query().recv(body, zmq::recv_flags::dontwait)) {
                        ++stats.malformed; reset_needed = !drain(listener->query(), route.more()); if (reset_needed) { break; } continue;
                    }
                    if (body.more()) { ++stats.malformed; reset_needed = !drain(listener->query(), true); if (reset_needed) { break; } continue; }
                    ++stats.received;
                    const char* user = ::zmq_msg_gets(body.handle(), "User-Id");
                    const auto who = std::find_if(peers.begin(), peers.end(), [&](const auto& p) { return user && p.principal == user; });
                    if (who == peers.end()) { ++stats.denied; continue; }
                    const auto principal = static_cast<std::size_t>(who - peers.begin());
                    auto decoded = decode({static_cast<const char*>(body.data()), body.size()}, Channel::rpc_request);
                    if (!decoded.successful()) { ++stats.malformed; continue; }
                    const auto check = clock.check(); if (!check) { break; }
                    const auto& req = *decoded.value;
                    const std::string address(static_cast<const char*>(route.data()), route.size());
                    auto& p = principals[principal];
                    const auto duplicate = std::any_of(pending.begin(), pending.end(), [&](const auto& old) {
                        return old.principal == principal && old.request.header.client_instance == req.header.client_instance &&
                            old.request.header.request_id == req.header.request_id;
                    });
                    if (p.token_time) { p.tokens = std::min(10.0, p.tokens + static_cast<double>(*check - p.token_time) / 200'000'000.0); }
                    p.token_time = *check; const bool limited = p.tokens < 1; if (!limited) { p.tokens -= 1; }
                    if (duplicate) { continue; }
                    const auto count = std::count_if(pending.begin(), pending.end(), [&](const auto& old) { return old.principal == principal; });
                    if (pending.size() >= 32 || count >= 4) {
                        ++stats.busy;
                        if (*check >= *req.header.deadline_ns) { ++stats.expired; continue; }
                        auto busy = make_reply(req, server, *check, ErrorPayload{ErrorCode::busy});
                        Buffer response(budget, busy, Channel::rpc_reply, {}, true);
                        if (response.data) {
                            bool route_sent = false;
                            try {
                                route_sent = listener->query().send(zmq::buffer(address), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value();
                                if (route_sent && !listener->query().send(zmq::buffer(response.data.get(), response.size), zmq::send_flags::dontwait)) { reset_needed = true; }
                            } catch (const zmq::error_t& error) {
                                if (route_sent) { reset_needed = true; }
                                else if (error.num() != EAGAIN && error.num() != EHOSTUNREACH) { throw; }
                            }
                        }
                        if (reset_needed) { break; } continue;
                    }
                    Pending item; item.route = address; item.principal = principal; item.request_bytes = body.size();
                    if (!who->reader || limited) {
                        item.prepared = true; const auto code = who->reader ? ErrorCode::busy : ErrorCode::forbidden;
                        if (who->reader) { ++stats.busy; } else { ++stats.denied; }
                        auto reply = make_reply(req, server, *check, ErrorPayload{code});
                        item.reply = Buffer(budget, reply, Channel::rpc_reply, {}, true);
                    }
                    item.request = std::move(*decoded.value);
                    pending.push_back(std::move(item)); stats.pending_peak = std::max(stats.pending_peak, pending.size());
                }
                if (reset_needed) { reset(); publish(stats, budget); continue; }
                for (auto it = pending.begin(); it != pending.end();) {
                    auto& item = *it; const auto check = clock.check();
                    if (!check || *check >= *item.request.header.deadline_ns) { ++stats.expired; it = pending.erase(it); continue; }
                    auto& p = principals[item.principal]; const auto& request = item.request;
                    const auto session = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) {
                        return s.client == *request.header.client_instance && s.route == item.route;
                    });
                    if (!item.prepared) {
                        Payload payload; std::int64_t sample = *check; std::optional<std::uint64_t> cursor;
                        ReceiveContext context_now{clock.boot(), clock.identity(), false, *check, 0, server, {}, {}};
                        if (session != p.sessions.end()) { context_now.rpc_minor = session->hello.selected_minor; }
                        const auto admitted = assess_received(request, Channel::rpc_request, context_now);
                        if (!admitted.successful()) { payload = ErrorPayload{admission_error(*admitted.error)}; }
                        else if (const auto* hello = std::get_if<HelloRequest>(&request.payload)) {
                            // A common PUB feed cannot encode per-peer sizes.
                            // Smaller readers may negotiate query-only features.
                            const bool feed_fits = options.status_enabled && hello->frame_limits.status_bytes == limits::reply_bytes;
                            auto chosen = negotiate(*hello, {offer(feed_fits), features(feed_fits), options.build_id});
                            if (!chosen.successful()) { payload = ErrorPayload{admission_error(*chosen.error)}; }
                            else {
                                // At most 4 live sessions per principal; idle sessions may be
                                // replaced only if they have no pending request on that route.
                                if (session == p.sessions.end() && p.sessions.size() >= 4) {
                                    auto idle = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) {
                                        return std::none_of(pending.begin(), pending.end(), [&](const auto& job) { return job.principal == item.principal && job.route == s.route; });
                                    });
                                    if (idle != p.sessions.end()) { p.sessions.erase(idle); }
                                }
                                auto existing = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) { return s.client == *request.header.client_instance && s.route == item.route; });
                                if (existing != p.sessions.end()) { existing->hello = *chosen.value; existing->last_used = *check; payload = *chosen.value; }
                                else if (p.sessions.size() < 4) { p.sessions.push_back({*request.header.client_instance, item.route, *chosen.value, *check}); payload = *chosen.value; }
                                else { payload = ErrorPayload{ErrorCode::busy}; ++stats.busy; }
                            }
                        } else if (session == p.sessions.end()) { payload = ErrorPayload{ErrorCode::bad_request}; }
                        else if (item.request_bytes > session->hello.frame_limits.request_bytes) { payload = ErrorPayload{ErrorCode::resource_limit}; }
                        else if (std::holds_alternative<GetServiceStatus>(request.payload)) {
                            if (std::find(session->hello.selected_features.begin(), session->hello.selected_features.end(), feature_id::service_status_read) == session->hello.selected_features.end()) { payload = ErrorPayload{ErrorCode::unsupported_feature}; }
                            else {
                                auto status = project_service_status(options.runtime.diagnostics());
                                payload = status.successful() ? Payload{*status.value} : Payload{ErrorPayload{ErrorCode::internal}};
                            }
                        } else {
                            if (std::find(session->hello.selected_features.begin(), session->hello.selected_features.end(), feature_id::snapshot_full) == session->hello.selected_features.end()) { payload = ErrorPayload{ErrorCode::unsupported_feature}; }
                            else {
                                refresh();
                                if (!cache) { payload = ErrorPayload{cache_error}; }
                                else if (const auto& expected = std::get<GetSnapshot>(request.payload).expected_view; expected && *expected != cache->view) { payload = ErrorPayload{ErrorCode::view_changed}; }
                                else { payload = *cache; sample = cached_at; cursor = sequence; }
                            }
                        }
                        auto reply = make_reply(request, server, sample, std::move(payload)); reply.header.sequence = cursor;
                        FrameLimits effective{};
                        const auto active = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) { return s.client == *request.header.client_instance && s.route == item.route; });
                        if (active != p.sessions.end()) { effective = active->hello.frame_limits; }
                        const auto pre_send = clock.check();
                        if (!pre_send || *pre_send >= *request.header.deadline_ns) { ++stats.expired; it = pending.erase(it); continue; }
                        item.reply = Buffer(budget, reply, Channel::rpc_reply, effective, std::holds_alternative<ErrorPayload>(reply.payload));
                        if (!item.reply.data) {
                            ++stats.busy; reply = make_reply(request, server, *pre_send, ErrorPayload{ErrorCode::resource_limit});
                            item.reply = Buffer(budget, reply, Channel::rpc_reply, effective, true);
                        }
                        item.prepared = true;
                    }
                    const auto send_time = clock.check();
                    if (!send_time || *send_time >= *request.header.deadline_ns || !item.reply.data) { it = pending.erase(it); continue; }
                    bool route_sent = false;
                    try {
                        const auto sent = listener->query().send(zmq::buffer(item.route), zmq::send_flags::dontwait | zmq::send_flags::sndmore);
                        if (!sent) { ++it; continue; }
                        route_sent = true;
                        if (!listener->query().send(zmq::buffer(item.reply.data.get(), item.reply.size), zmq::send_flags::dontwait)) { reset_needed = true; break; }
                        ++stats.replied; it = pending.erase(it);
                    } catch (const zmq::error_t& error) {
                        if (route_sent) { reset_needed = true; break; }
                        if (error.num() == EHOSTUNREACH) { it = pending.erase(it); }
                        else if (error.num() == EAGAIN) { ++it; }
                        else { throw; }
                    }
                }
                if (reset_needed) { reset(); }
                publish(stats, budget);
                if (!readable(listener->query(), 5)) { /* finite idle clock guard */ }
            }
            clear(); listener.reset(); stats.listener_closed = true;
            zap.stop(); stats.zap_stopped = true;
        } catch (...) {
            stats.failed = true;
            // Owned listener/REP have already unwound in the same safe order.
            if (signaled) { stats.listener_closed = true; stats.zap_stopped = true; }
            if (!signaled) { try { ready.set_exception(std::make_exception_ptr(std::runtime_error("ipc_server_start"))); } catch (...) {} }
        }
        publish(stats, budget);
    }
    Message make_reply(const Message& request, const Uuid& server, std::int64_t sample, Payload payload) const {
        auto h = request.header; h.kind = MessageKind::reply; h.expected_server.reset(); h.server_instance = server;
        h.host_boot = clock.boot(); h.clock = clock.identity(); h.sampled_ns = sample; h.sequence.reset();
        if (std::holds_alternative<HelloRequest>(request.payload)) { h.minor = 0; }
        return {h, std::move(payload)};
    }
};
QueryServer::QueryServer(QueryServerOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
QueryServer::~QueryServer() { stop(); }
void QueryServer::start() { impl_->start(); }
void QueryServer::stop() noexcept { impl_->stop(); }
QueryMetrics QueryServer::metrics() const noexcept { std::lock_guard lock(impl_->metrics_mutex); return impl_->reported; }

}  // namespace sbk::edge::ipc
