#include "internal.hpp"
#include "common.hpp"
#include "listeners.hpp"
#include "../src/encode_frame.hpp"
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
Buffer::Buffer(ByteBudget& ledger, const Message& message, Channel channel, const FrameLimits& frame_limits, bool control)
    : Buffer(ledger, message.header, message.payload, channel, frame_limits, control) {}

Buffer::Buffer(ByteBudget& ledger, const Header& header, const Payload& payload, Channel channel,
               const FrameLimits& frame_limits, bool control) {
    struct Allocation { Buffer& buffer; ByteBudget& ledger; bool control; };
    Allocation allocation{*this, ledger, control};
    const auto result = detail::encode_frame(header, payload, channel, frame_limits, &allocation,
        [](void* context, std::size_t bytes) -> std::span<char> {
            auto& state = *static_cast<Allocation*>(context);
            state.buffer.credit.emplace(state.ledger, bytes, state.control);
            if (!*state.buffer.credit) { return {}; }
            state.buffer.data = std::make_unique_for_overwrite<char[]>(bytes);
            return {state.buffer.data.get(), bytes};
        });
    if (result.successful()) { size = *result.value; }
    else { reset(); }
}
}

namespace sbk::edge::ipc {
namespace {
using namespace transport;
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;
constexpr std::int64_t capture_interval_ns = 200'000'000;
struct Pending {
    std::string route; std::size_t principal{}; Message request; Buffer reply;
    std::optional<zmq::message_t> outbound;
    std::size_t request_bytes{}; bool prepared{false};
    std::uint64_t capture_retry_sequence{};
    bool production_snapshot{};
    std::shared_ptr<const platform::HardwareViewEnvelope> uart_view{};
};
bool same_uart_admission(const platform::HardwareViewEnvelope& captured,
                         const platform::HardwareViewEnvelope& current) {
    if (captured.registry().version() != current.registry().version()) { return false; }
    for (const auto& original : captured.status().resources()) {
        if (original.key.kind != domain::ResourceKind::rs485) { continue; }
        const auto* row = current.status().find(original.key);
        if (!row || row->health != original.health || row->availability != original.availability ||
            row->reason != original.reason) { return false; }
    }
    return true;
}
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
    explicit Impl(QueryServerOptions o)
        : options(std::move(o)), clock(options.clock),
          low_memory_profile(options.resource_profile == ResourceProfile::low_memory_256_mib) {
        if (low_memory_profile || options.runtime.linux_ports || options.runtime.production_ports) { options.status_enabled = false; }
    }
    QueryServerOptions options; Clock clock;
    const bool low_memory_profile;
    mutable std::mutex metrics_mutex; std::mutex stop_mutex;
    QueryMetrics reported; std::jthread thread; bool started{false};
    void publish(QueryMetrics value, const ByteBudget& budget) {
        value.encoded_peak = budget.peak(); value.encoded_live = budget.used();
        std::lock_guard lock(metrics_mutex); reported = value;
    }
    void start() {
        std::lock_guard stop_lock(stop_mutex);
        if (started) { throw std::runtime_error("ipc_one_shot"); } started = true;
        const bool port_mode = options.runtime.linux_ports || options.runtime.production_ports;
        if ((low_memory_profile && options.peers.size() > low_memory::runtime_principals) ||
            (!port_mode && (!options.runtime.view || !options.runtime.diagnostics)) ||
            (port_mode && (options.runtime.view || options.runtime.diagnostics)) ||
            (port_mode && options.runtime.telemetry &&
                (!options.runtime.production_ports || !low_memory_profile || options.status_enabled)) ||
            (options.runtime.linux_ports && options.runtime.production_ports) ||
            (options.runtime.production_uart && !options.runtime.production_ports) ||
            !detail::build_id(options.build_id) ||
            options.resource_max_age_ns < limits::min_resource_max_age_ns ||
            options.resource_max_age_ns > limits::max_ttl_ns ||
            (!port_mode && (options.runtime.diagnostics().lifecycle != domain::RuntimeLifecycle::created ||
                            options.runtime.view())) || !clock.check()) {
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
            const std::size_t pending_limit = low_memory_profile ? low_memory::pending_total : 32;
            const std::size_t pending_per_peer = low_memory_profile ? low_memory::runtime_pending_per_principal : 4;
            const std::size_t session_limit = low_memory_profile ? low_memory::sessions_per_principal : 4;
            FrameLimits local_limits;
            if (low_memory_profile) { local_limits.reply_bytes = low_memory::regular_reply_bytes; }
            std::vector<Pending> pending; pending.reserve(pending_limit);
            std::optional<Payload> cache; Buffer encoded_cache;
            std::shared_ptr<const platform::HardwareViewEnvelope> cached_uart_view;
            std::int64_t cached_at = -1; ErrorCode cache_error = ErrorCode::view_unavailable; std::uint64_t published_sequence = 0;
            bool capture_overrun = false;
            const auto clear = [&] {
                pending.clear(); cache.reset(); encoded_cache.reset(); cached_uart_view.reset();
                cached_at = -1; capture_overrun = false;
                for (auto& p : principals) { p.sessions.clear(); }
            };
            const auto reset = [&] {
                clear(); listener.reset(); stats.listener_closed = true;
                listener = std::make_unique<ReadListeners>(*context, endpoint, options); stats.listener_closed = false;
                server = uuid(); sequence = 0; published_sequence = 0; ++stats.resets;
            };
            const auto refresh = [&]() {
                const auto before = clock.check();
                if (!before) { cache.reset(); encoded_cache.reset(); return; }
                if (cached_at >= 0 && *before - cached_at < capture_interval_ns) { return; }
                cache.reset(); encoded_cache.reset();
                cached_uart_view.reset();
                capture_overrun = false;
                if (sequence >= std::numeric_limits<std::uint64_t>::max() - 1) { cache_error = ErrorCode::shutting_down; return; }
                cached_at = *before; ++sequence; ++stats.captures;
                const auto view = options.runtime.production_ports ? options.runtime.production_ports() :
                    options.runtime.view ? options.runtime.view() : nullptr;
                const auto ports = options.runtime.linux_ports ? options.runtime.linux_ports() : nullptr;
                const auto domain_now = Steady::now(); const auto after = clock.check();
                cache_error = ErrorCode::view_unavailable;
                Header h; h.kind = MessageKind::status_event; h.host_boot = clock.boot(); h.clock = clock.identity();
                h.sampled_ns = cached_at; h.server_instance = server; h.sequence = sequence;
                if (!after) { cache_error = ErrorCode::clock_domain_mismatch; }
                else if (*after - *before > limits::capture_budget_ns) { capture_overrun = true; }
                else if (ports && ports->snapshot.linux_observer && ports->observed_at > domain::MonotonicTime{} &&
                         ports->observed_at <= domain_now) {
                    auto snapshot = ports->snapshot;
                    const auto age = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        domain_now - ports->observed_at).count() + limits::age_guard_ns;
                    snapshot.snapshot_age_ns = age;
                    snapshot.resource_max_age_ns = options.resource_max_age_ns;
                    for (auto& record : snapshot.resources) { record.observation_age_ns = age; }
                    auto rpc = h; rpc.kind = MessageKind::reply; rpc.minor = 2;
                    rpc.request_id = server; rpc.client_instance = server;
                    rpc.deadline_ns = std::numeric_limits<std::int64_t>::max();
                    Message sample{rpc, std::move(snapshot)};
                    if (encoded_size(sample, Channel::rpc_reply, local_limits).successful()) { cache = std::move(sample.payload); }
                    else { cache_error = ErrorCode::resource_limit; }
                } else if (view) {
                    const bool production = bool(options.runtime.production_ports);
                    auto projected = project_snapshot(*view, {*before, *after, domain_now, options.resource_max_age_ns},
                                                      production, options.runtime.production_uart);
                    if (!projected.successful()) { cache_error = ErrorCode::internal; }
                    else if (production) {
                        auto rpc = h; rpc.kind = MessageKind::reply; rpc.minor = options.runtime.production_uart ? 4 : 3;
                        rpc.request_id = server; rpc.client_instance = server;
                        rpc.deadline_ns = std::numeric_limits<std::int64_t>::max();
                        Message sample{rpc, std::move(*projected.value)};
                        if (encoded_size(sample, Channel::rpc_reply, local_limits).successful()) {
                            cache = std::move(sample.payload);
                            if (options.runtime.production_uart) { cached_uart_view = view; }
                        }
                        else { cache_error = ErrorCode::resource_limit; }
                    }
                    else if (low_memory_profile) {
                        cache.emplace(std::move(*projected.value));
                    } else {
                        // Check the largest fixed v1 RPC wrapper before committing
                        // the same sample to the shared status/query cache.
                        auto rpc = h; rpc.kind = MessageKind::reply; rpc.request_id = server; rpc.client_instance = server;
                        rpc.deadline_ns = std::numeric_limits<std::int64_t>::max();
                        Message sample{rpc, std::move(*projected.value)};
                        if (!encoded_size(sample, Channel::rpc_reply, local_limits).successful()) { cache_error = ErrorCode::resource_limit; }
                        else {
                            sample.header = h;
                            encoded_cache = Buffer(budget, sample, Channel::status_feed);
                            if (encoded_cache.data) { cache = std::move(sample.payload); }
                            else { cache_error = ErrorCode::resource_limit; }
                        }
                    }
                }
                if (!cache && options.status_enabled) {
                    encoded_cache = Buffer(budget, {h, ViewUnavailable{cache_error}}, Channel::status_feed, {}, true);
                }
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
                        auto publication = make_budgeted_message_copy(
                            budget, {encoded_cache.data.get(), encoded_cache.size});
                        if (publication && listener->status()->send(std::move(*publication), zmq::send_flags::dontwait)) {
                            ++stats.published;
                        } else { ++stats.publication_drops; }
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
                    if (pending.size() >= pending_limit || static_cast<std::size_t>(count) >= pending_per_peer) {
                        ++stats.busy;
                        if (*check >= *req.header.deadline_ns) { ++stats.expired; continue; }
                        auto busy = make_reply(req, server, *check, ErrorPayload{ErrorCode::busy});
                        Buffer response(budget, busy, Channel::rpc_reply, {}, true);
                        auto outbound = response.take_message();
                        if (outbound) {
                            bool route_sent = false;
                            try {
                                route_sent = listener->query().send(zmq::buffer(address), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value();
                                if (route_sent && !listener->query().send(std::move(*outbound), zmq::send_flags::dontwait)) { reset_needed = true; }
                            } catch (const zmq::error_t& error) {
                                if (route_sent) { reset_needed = true; }
                                else if (error.num() != EAGAIN && error.num() != EHOSTUNREACH) { throw; }
                            }
                        }
                        if (reset_needed) { break; } continue;
                    }
                    Pending item; item.route = address; item.principal = principal; item.request_bytes = body.size();
                    const bool allowed = std::holds_alternative<HelloRequest>(req.payload) ? who->reader || who->telemetry_reader :
                        std::holds_alternative<GetTelemetrySnapshot>(req.payload) ? who->telemetry_reader : who->reader;
                    if (!allowed || limited) {
                        item.prepared = true; const auto code = allowed ? ErrorCode::busy : ErrorCode::forbidden;
                        if (allowed) { ++stats.busy; } else { ++stats.denied; }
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
                        Payload payload;
                        const Payload* snapshot_payload = nullptr;
                        std::int64_t sample = *check;
                        std::optional<std::uint64_t> cursor;
                        ReceiveContext context_now{clock.boot(), clock.identity(), false, *check, 0, server, {}, {}};
                        if (session != p.sessions.end()) { context_now.rpc_minor = session->hello.selected_minor; }
                        const auto admitted = assess_received(request, Channel::rpc_request, context_now);
                        if (!admitted.successful()) { payload = ErrorPayload{admission_error(*admitted.error)}; }
                        else if (const auto* hello = std::get_if<HelloRequest>(&request.payload)) {
                            // A common PUB feed cannot encode per-peer sizes.
                            // Smaller readers may negotiate query-only features.
                            const bool feed_fits = options.status_enabled && peers[item.principal].reader &&
                                hello->frame_limits.status_bytes == limits::reply_bytes;
                            const bool telemetry = peers[item.principal].telemetry_reader && bool(options.runtime.telemetry);
                            const bool linux_ports = bool(options.runtime.linux_ports) && peers[item.principal].reader;
                            const bool production_ports = bool(options.runtime.production_ports) && peers[item.principal].reader;
                            auto server_offer = offer(feed_fits, false, telemetry, linux_ports, production_ports,
                                                      production_ports && options.runtime.production_uart);
                            if (!peers[item.principal].reader) {
                                std::erase_if(server_offer.supported_features, [](const auto& id) { return id != feature_id::telemetry_evn_read; });
                            }
                            server_offer.frame_limits = local_limits;
                            auto chosen = negotiate(*hello, {std::move(server_offer), runtime_read_features(), options.build_id});
                            if (!chosen.successful()) { payload = ErrorPayload{admission_error(*chosen.error)}; }
                            else {
                                if (session == p.sessions.end() && p.sessions.size() >= session_limit) {
                                    auto idle = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) {
                                        // Allow reconnect after the previous session is idle.
                                        if (low_memory_profile && *check - s.last_used < limits::max_ttl_ns) { return false; }
                                        return std::none_of(pending.begin(), pending.end(), [&](const auto& job) { return job.principal == item.principal && job.route == s.route; });
                                    });
                                    if (idle != p.sessions.end()) { p.sessions.erase(idle); }
                                }
                                auto existing = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) { return s.client == *request.header.client_instance && s.route == item.route; });
                                if (existing != p.sessions.end()) { existing->hello = *chosen.value; existing->last_used = *check; payload = *chosen.value; }
                                else if (p.sessions.size() < session_limit) { p.sessions.push_back({*request.header.client_instance, item.route, *chosen.value, *check}); payload = *chosen.value; }
                                else { payload = ErrorPayload{ErrorCode::busy}; ++stats.busy; }
                            }
                        } else if (session == p.sessions.end()) { payload = ErrorPayload{ErrorCode::bad_request}; }
                        else if (item.request_bytes > session->hello.frame_limits.request_bytes) { payload = ErrorPayload{ErrorCode::resource_limit}; }
                        else if (std::holds_alternative<GetTelemetrySnapshot>(request.payload)) {
                            const auto& selected = session->hello.selected_features;
                            if (!options.runtime.telemetry || std::find(selected.begin(), selected.end(), feature_id::telemetry_evn_read) == selected.end()) {
                                payload = ErrorPayload{ErrorCode::unsupported_feature};
                            } else {
                                const auto telemetry = options.runtime.telemetry();
                                const auto view = options.runtime.production_ports ? options.runtime.production_ports() :
                                    options.runtime.view();
                                const auto sampled = clock.check();
                                if (sampled) { sample = *sampled; }
                                payload = telemetry && view &&
                                    (view->status().lifecycle() == domain::RuntimeLifecycle::running ||
                                     view->status().lifecycle() == domain::RuntimeLifecycle::degraded) &&
                                    telemetry->capture.scope.runtime_epoch == view->registry().version().epoch && sampled &&
                                    telemetry_fresh_at(*telemetry, domain::MonotonicTime{std::chrono::nanoseconds{sample}})
                                    ? Payload{*telemetry} : Payload{ErrorPayload{ErrorCode::view_unavailable}};
                            }
                        } else if (std::holds_alternative<GetServiceStatus>(request.payload)) {
                            if (std::find(session->hello.selected_features.begin(), session->hello.selected_features.end(), feature_id::service_status_read) == session->hello.selected_features.end()) { payload = ErrorPayload{ErrorCode::unsupported_feature}; }
                            else {
                                auto status = project_service_status(options.runtime.diagnostics());
                                payload = status.successful() ? Payload{*status.value} : Payload{ErrorPayload{ErrorCode::internal}};
                            }
                        } else {
                            const auto& selected = session->hello.selected_features;
                            const auto feature = options.runtime.production_uart ? feature_id::production_uart_read :
                                options.runtime.production_ports ? feature_id::production_ports_read :
                                options.runtime.linux_ports ? feature_id::linux_ports_read : feature_id::snapshot_full;
                            if (std::find(selected.begin(), selected.end(), feature) == selected.end()) { payload = ErrorPayload{ErrorCode::unsupported_feature}; }
                            else if (options.runtime.production_ports && !options.runtime.production_ports()) {
                                cache.reset(); cached_at = -1;
                                payload = ErrorPayload{ErrorCode::view_unavailable};
                            }
                            else {
                                refresh();
                                if (capture_overrun) {
                                    const bool retry_available = item.capture_retry_sequence == 0 || item.capture_retry_sequence == sequence;
                                    if (retry_available && *request.header.deadline_ns - cached_at > capture_interval_ns) {
                                        item.capture_retry_sequence = sequence;
                                        session->last_used = *check;
                                        ++it;
                                        continue;
                                    }
                                    ++stats.busy;
                                    payload = ErrorPayload{ErrorCode::busy};
                                } else if (!cache) { payload = ErrorPayload{cache_error}; }
                                else if (const auto& expected = std::get<GetSnapshot>(request.payload).expected_view;
                                         expected && *expected != std::get<Snapshot>(*cache).view) {
                                    payload = ErrorPayload{ErrorCode::view_changed};
                                } else {
                                    snapshot_payload = &*cache;
                                    sample = cached_at;
                                    cursor = sequence;
                                }
                            }
                        }
                        auto reply = make_reply(request, server, sample, std::move(payload)); reply.header.sequence = cursor;
                        if (low_memory_profile && admitted.successful() &&
                            !std::holds_alternative<HelloRequest>(request.payload) && session != p.sessions.end() &&
                            item.request_bytes <= session->hello.frame_limits.request_bytes) {
                            session->last_used = *check;
                        }
                        FrameLimits effective = local_limits;
                        const auto active = std::find_if(p.sessions.begin(), p.sessions.end(), [&](const auto& s) { return s.client == *request.header.client_instance && s.route == item.route; });
                        if (active != p.sessions.end()) { effective = active->hello.frame_limits; }
                        const auto pre_send = clock.check();
                        if (!pre_send || *pre_send >= *request.header.deadline_ns) { ++stats.expired; it = pending.erase(it); continue; }
                        const auto& response = snapshot_payload ? *snapshot_payload : reply.payload;
                        item.reply = Buffer(budget, reply.header, response, Channel::rpc_reply, effective,
                                            std::holds_alternative<ErrorPayload>(response));
                        item.production_snapshot = item.reply.data && snapshot_payload && bool(options.runtime.production_ports);
                        if (item.production_snapshot) { item.uart_view = cached_uart_view; }
                        if (!item.reply.data) {
                            ++stats.busy; reply = make_reply(request, server, *pre_send, ErrorPayload{ErrorCode::resource_limit});
                            item.reply = Buffer(budget, reply, Channel::rpc_reply, effective, true);
                        }
                        item.prepared = true;
                    }
                    const auto send_time = clock.check();
                    if (!send_time || *send_time >= *request.header.deadline_ns ||
                        (!item.outbound && !item.reply.data)) { it = pending.erase(it); continue; }
                    const auto live = item.production_snapshot ? options.runtime.production_ports() : nullptr;
                    if (item.production_snapshot && (!live ||
                        (item.uart_view && !same_uart_admission(*item.uart_view, *live)))) {
                        item.outbound.reset();
                        item.reply.reset();
                        cache.reset(); cached_at = -1;
                        cached_uart_view.reset();
                        const auto unavailable = make_reply(request, server, *send_time, ErrorPayload{ErrorCode::view_unavailable});
                        item.reply = Buffer(budget, unavailable, Channel::rpc_reply, local_limits, true);
                        item.production_snapshot = false;
                        item.uart_view.reset();
                    }
                    if (!item.outbound) { item.outbound = item.reply.take_message(); }
                    if (!item.outbound) { ++stats.busy; it = pending.erase(it); continue; }
                    bool route_sent = false;
                    try {
                        const auto sent = listener->query().send(zmq::buffer(item.route), zmq::send_flags::dontwait | zmq::send_flags::sndmore);
                        if (!sent) { ++it; continue; }
                        route_sent = true;
                        if (!listener->query().send(std::move(*item.outbound), zmq::send_flags::dontwait)) { reset_needed = true; break; }
                        item.outbound.reset();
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
