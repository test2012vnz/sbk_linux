#include "common.hpp"
#include "status_state.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <limits>
#include <random>
#include <stdexcept>

namespace sbk::edge::ipc {
namespace {
using namespace transport;
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;
std::int64_t deadline_after(std::int64_t now, std::int64_t delay) {
    return now > std::numeric_limits<std::int64_t>::max() - delay ? std::numeric_limits<std::int64_t>::max() : now + delay;
}
}
class QueryClient::Impl {
public:
    struct Job { Query operation; domain::MonotonicTime deadline; std::optional<ViewIdentity> expected; std::promise<QueryResult> result; };
    QueryClientOptions options; Clock clock;
    std::mutex mutex, stop_mutex; std::condition_variable wake;
    std::deque<std::shared_ptr<Job>> jobs; std::size_t active{}; bool stopped{false}, failed{false};
    mutable std::mutex status_mutex; std::optional<StatusState> status; ConsumerMetrics status_report;
    std::jthread thread; // join before any state/mutex dies on constructor failure
    explicit Impl(QueryClientOptions o) : options(std::move(o)), clock(options.clock) {
        if (options.require_production_uart && !options.require_production_ports) {
            throw std::invalid_argument("ipc_uart_requires_production_ports");
        }
        if (options.require_production_ports &&
            (options.require_linux_ports || options.require_telemetry || options.status_subscription)) {
            throw std::invalid_argument("ipc_production_requires_query_only");
        }
        if (options.resource_profile == ResourceProfile::low_memory_256_mib && options.status_subscription) {
            throw std::invalid_argument("ipc_profile_requires_polling");
        }
        std::promise<void> ready; auto future = ready.get_future();
        thread = std::jthread([this, signal = std::move(ready)](std::stop_token stop) mutable { run(stop, signal); }); future.get();
    }
    void stop() noexcept {
        std::lock_guard stop_lock(stop_mutex);
        { std::lock_guard lock(mutex); stopped = true; }
        thread.request_stop(); wake.notify_all(); if (thread.joinable()) { thread.join(); }
    }
    ConsumerView view() {
        if (!options.status_subscription) { return {}; }
        const auto now = clock.check(); // OS sampling stays outside state lock.
        std::lock_guard lock(status_mutex);
        if (!status) { return {}; }
        if (!now || status_report.stopped || status_report.failed) {
            status->invalidate(true, ConsumerState::disconnected); status_report.clock_failed = clock.failed();
            return {ConsumerState::disconnected, {}, now.value_or(0)};
        }
        return status->read(*now);
    }
    ConsumerMetrics metrics() const noexcept {
        std::lock_guard lock(status_mutex); auto value = status_report;
        value.buffered_events = status ? status->buffered_events() : 0; return value;
    }
    void mark_failed() noexcept {
        { std::lock_guard lock(mutex); failed = true; }
        { std::lock_guard lock(status_mutex); status_report.failed = true; status_report.clock_failed = clock.failed();
            if (status) { status->invalidate(true, ConsumerState::disconnected); }
        }
    }
    QueryResult query(Query operation, domain::MonotonicTime deadline, std::optional<ViewIdentity> expected) {
        const auto now = Steady::now();
        if ((operation != Query::snapshot && operation != Query::service_status && operation != Query::telemetry_snapshot) ||
            (operation == Query::telemetry_snapshot && !options.require_telemetry) || deadline <= now ||
            deadline == domain::MonotonicTime::max() || deadline - now > 5s ||
            (operation == Query::snapshot && expected && !detail::view_valid(*expected))) { return {{}, QueryFailure::invalid_request}; }
        auto job = std::make_shared<Job>(); job->operation = operation; job->deadline = deadline; job->expected = std::move(expected);
        auto result = job->result.get_future();
        { std::lock_guard lock(mutex);
            if (failed) { return {{}, QueryFailure::unavailable}; }
            if (stopped) { return {{}, QueryFailure::stopped}; }
            // Subscription reserves one context for its periodic resync.
            const std::size_t public_capacity = options.status_subscription ? 3 : 4;
            if (jobs.size() + active >= public_capacity) { return {{}, QueryFailure::busy}; }
            jobs.push_back(job);
        }
        wake.notify_one();
        if (result.wait_until(deadline) == std::future_status::ready) { return result.get(); }
        return {{}, QueryFailure::deadline_expired};
    }
    void run(std::stop_token stop, std::promise<void>& ready) noexcept {
        bool signaled = false; std::shared_ptr<Job> current; auto& budget = process_budget();
        try {
            if (!clock.check()) { throw std::runtime_error("ipc_clock"); }
            const auto endpoint = platform::linux::query_endpoint_uri(options.endpoint_directory);
            auto context = shared_context();
            std::unique_ptr<zmq::socket_t> sub, monitor;
            if (options.status_subscription) {
                { std::lock_guard lock(status_mutex); status.emplace(clock.boot(), clock.identity()); }
                sub = std::make_unique<zmq::socket_t>(*context, zmq::socket_type::sub); configure(*sub, limits::reply_bytes);
                sub->set(zmq::sockopt::rcvhwm, 2); sub->set(zmq::sockopt::sndhwm, 2); client_keys(*sub, options);
                sub->set(zmq::sockopt::subscribe, std::string_view(limits::status_prefix, sizeof(limits::status_prefix)));
                monitor = std::make_unique<zmq::socket_t>(*context, zmq::socket_type::pair); configure(*monitor, 4096);
                static std::atomic<std::uint64_t> serial{0};
                const auto address = "inproc://status.consumer.monitor." + std::to_string(++serial);
                if (::zmq_socket_monitor(sub->handle(), address.c_str(), ZMQ_EVENT_DISCONNECTED | ZMQ_EVENT_HANDSHAKE_FAILED_AUTH |
                    ZMQ_EVENT_HANDSHAKE_FAILED_PROTOCOL | ZMQ_EVENT_HANDSHAKE_FAILED_NO_DETAIL)) { throw std::runtime_error("ipc_monitor"); }
                monitor->connect(address);
                sub->connect(platform::linux::ipc_endpoint_uri(options.endpoint_directory, platform::linux::IpcChannel::status));
            }
            // SUB auth/filter/connect precedes every first Hello/Snapshot.
            auto local_offer = offer(options.status_subscription, options.status_subscription,
                                     options.require_telemetry, options.require_linux_ports,
                                     options.require_production_ports, options.require_production_uart);
            if (options.require_telemetry) { local_offer.required_features.emplace_back(feature_id::telemetry_evn_read); }
            if (options.resource_profile == ResourceProfile::low_memory_256_mib) {
                local_offer.frame_limits.reply_bytes = low_memory::regular_reply_bytes;
            }
            zmq::socket_t dealer(*context, zmq::socket_type::dealer);
            configure(dealer, local_offer.frame_limits.reply_bytes);
            dealer.set(zmq::sockopt::immediate, 1); client_keys(dealer, options); dealer.connect(endpoint);
            const Uuid client = uuid(); std::optional<Uuid> server; HelloReply selection;
            std::minstd_rand random(static_cast<unsigned>(client[0]) + (static_cast<unsigned>(client[1]) << 8U));
            ready.set_value(); signaled = true;
            const auto lose_binding = [&] {
                server.reset();
                if (options.status_subscription) { std::lock_guard lock(status_mutex); status->invalidate(true); }
            };
            const auto poll_feed = [&]() -> bool {
                if (!sub) { return true; }
                for (unsigned batch = 0; batch < 16 && readable(*monitor); ++batch) {
                    zmq::message_t event, address;
                    if (!monitor->recv(event, zmq::recv_flags::dontwait) || event.size() != 6 || !event.more() ||
                        !monitor->recv(address, zmq::recv_flags::dontwait) || address.more()) { return false; }
                    std::lock_guard lock(status_mutex); status->invalidate(true, ConsumerState::disconnected); server.reset();
                }
                for (unsigned batch = 0; batch < 16 && readable(*sub); ++batch) {
                    Credit incoming(budget, 2 * limits::reply_bytes, true); if (!incoming) { break; } zmq::message_t frame;
                    if (!sub->recv(frame, zmq::recv_flags::dontwait)) { break; }
                    if (frame.more()) { if (!drain(*sub, true)) { return false; } continue; }
                    auto decoded = decode({static_cast<const char*>(frame.data()), frame.size()}, Channel::status_feed,
                        server ? selection.frame_limits : FrameLimits{});
                    const auto now = clock.check(); if (!now) { return false; }
                    std::lock_guard lock(status_mutex); ++status_report.received_events;
                    if (!decoded.successful() || !status->event(std::move(*decoded.value), *now)) { ++status_report.discarded_events; }
                    if (status->hello_required()) { server.reset(); }
                }
                const auto tick = clock.check(); if (!tick) { return false; }
                { std::lock_guard lock(status_mutex); status->tick(*tick); status_report.encoded_peak = budget.peak(); }
                return true;
            };
            const auto exchange = [&](Query operation, std::int64_t deadline, const std::optional<ViewIdentity>& expected) -> QueryResult {
                for (unsigned attempt = 0; attempt < 2 && !stop.stop_requested(); ++attempt) {
                    const auto now = clock.check(); if (!now) { return {{}, QueryFailure::clock_failed}; }
                    if (*now >= deadline) { return {{}, QueryFailure::deadline_expired}; }
                    if (operation != Query::hello && !server) { return {{}, QueryFailure::unavailable}; }
                    Header h; h.request_id = uuid(); h.client_instance = client; h.expected_server = operation == Query::hello ? std::nullopt : server;
                    h.host_boot = clock.boot(); h.clock = clock.identity(); h.sampled_ns = *now; h.deadline_ns = deadline;
                    h.minor = operation == Query::hello ? 0 : selection.selected_minor;
                    Payload payload;
                    switch (operation) {
                        case Query::hello: payload = local_offer; break;
                        case Query::snapshot: payload = GetSnapshot{expected}; break;
                        case Query::service_status: payload = GetServiceStatus{}; break;
                        case Query::telemetry_snapshot: payload = GetTelemetrySnapshot{}; break;
                    }
                    Message request{h, std::move(payload)};
                    Buffer bytes(budget, request, Channel::rpc_request); if (!bytes.data) { return {{}, QueryFailure::busy}; }
                    bool sent = false;
                    const auto attempt_end = attempt == 0 ? *now + std::max<std::int64_t>(1, (deadline - *now - 50'000'000) / 2) : deadline;
                    while (!stop.stop_requested()) {
                        if (!poll_feed()) { return {{}, clock.failed() ? QueryFailure::clock_failed : QueryFailure::protocol_error}; }
                        const auto tick = clock.check(); if (!tick) { return {{}, QueryFailure::clock_failed}; }
                        if (*tick >= deadline || *tick >= attempt_end) { break; }
                        if (operation != Query::hello && !server) { return {{}, QueryFailure::unavailable}; }
                        if (!sent) { sent = dealer.send(zmq::buffer(bytes.data.get(), bytes.size), zmq::send_flags::dontwait).has_value(); }
                        if (readable(dealer, 5)) {
                            const auto& receive_limits = operation == Query::hello ? local_offer.frame_limits : selection.frame_limits;
                            Credit incoming(budget, 2 * receive_limits.reply_bytes, true);
                            if (!incoming) { std::this_thread::sleep_for(1ms); continue; } zmq::message_t frame;
                            if (!dealer.recv(frame, zmq::recv_flags::dontwait)) { continue; }
                            if (frame.more()) { if (!drain(dealer, true)) { return {{}, QueryFailure::protocol_error}; } continue; }
                            auto decoded = decode({static_cast<const char*>(frame.data()), frame.size()}, Channel::rpc_reply,
                                receive_limits);
                            if (!decoded.successful()) { continue; }
                            const auto received = clock.check(); if (!received) { return {{}, QueryFailure::clock_failed}; }
                            ReceiveContext rc{clock.boot(), clock.identity(), false, *received, selection.selected_minor,
                                operation == Query::hello ? std::nullopt : server, expected, PendingQuery{*h.request_id, client, deadline, operation}};
                            const auto assessment = assess_received(*decoded.value, Channel::rpc_reply, rc);
                            if (!assessment.successful()) {
                                if (assessment.error == CodecError::server_changed) { lose_binding(); return {{}, QueryFailure::unavailable}; }
                                continue;
                            }
                            if (const auto* error = std::get_if<ErrorPayload>(&decoded.value->payload)) {
                                if (error->code == ErrorCode::server_changed || error->code == ErrorCode::bad_request ||
                                    error->code == ErrorCode::clock_domain_mismatch) { lose_binding(); }
                                else if (options.status_subscription && operation == Query::snapshot && error->code == ErrorCode::view_unavailable) {
                                    std::lock_guard lock(status_mutex); status->rpc_error(error->code);
                                }
                            }
                            if (const auto* snapshot = std::get_if<Snapshot>(&decoded.value->payload);
                                snapshot && (snapshot->linux_observer != options.require_linux_ports ||
                                             snapshot->production_ports != options.require_production_ports)) {
                                return {{}, QueryFailure::protocol_error};
                            }
                            return {std::move(*decoded.value), {}};
                        }
                    }
                    const auto backoff_end = Steady::now() + 50ms;
                    while (attempt == 0 && !stop.stop_requested() && Steady::now() < backoff_end && nanos(Steady::now()) < deadline) {
                        if (!poll_feed()) { return {{}, QueryFailure::protocol_error}; } std::this_thread::sleep_for(2ms);
                    }
                }
                return {{}, stop.stop_requested() ? QueryFailure::stopped : QueryFailure::deadline_expired};
            };
            while (!stop.stop_requested()) {
                if (!poll_feed()) { throw std::runtime_error("ipc_status_framing"); }
                const auto now = clock.check(); if (!now) { throw std::runtime_error("ipc_clock"); }
                bool automatic = false; std::int64_t next_resync = std::numeric_limits<std::int64_t>::max();
                if (options.status_subscription) {
                    std::lock_guard lock(status_mutex); automatic = status->due(*now); next_resync = status->next_attempt_ns();
                    if (status->hello_required()) { server.reset(); }
                }
                { std::unique_lock lock(mutex);
                    if (automatic) { active = 1; }
                    else if (!jobs.empty()) { current = jobs.front(); jobs.pop_front(); active = 1; }
                    else { wake.wait_for(lock, options.status_subscription ? 10ms : 50ms, [&] { return stopped || !jobs.empty(); }); continue; }
                }
                auto deadline = automatic ? deadline_after(*now, 500'000'000) : nanos(current->deadline);
                if (options.status_subscription && !automatic) {
                    deadline = std::min({deadline, deadline_after(*now, 500'000'000), next_resync});
                }
                if (automatic) { std::lock_guard lock(status_mutex); status->attempt_started(*now); ++status_report.resync_attempts; }
                QueryResult answer;
                if (!server) {
                    answer = exchange(Query::hello, deadline, {});
                    if (answer.successful() && std::holds_alternative<HelloReply>(answer.message->payload)) {
                        const auto& hello = std::get<HelloReply>(answer.message->payload);
                        if (validate_selection(local_offer, hello, runtime_read_features())) { answer = {{}, QueryFailure::protocol_error}; }
                        else {
                            selection = hello; server = answer.message->header.server_instance;
                            if (options.status_subscription) {
                                const auto tick = clock.check(); std::lock_guard lock(status_mutex);
                                if (!tick || !status->hello(*answer.message, *tick)) { server.reset(); answer = {{}, QueryFailure::unavailable}; }
                            }
                        }
                    }
                }
                if (server) { answer = exchange(automatic ? Query::snapshot : current->operation, deadline, automatic ? std::nullopt : current->expected); }
                const bool fatal = answer.failure == QueryFailure::protocol_error || answer.failure == QueryFailure::clock_failed;
                if (fatal) { mark_failed(); }
                if (automatic) {
                    const auto tick = clock.check(); bool success = false;
                    std::lock_guard lock(status_mutex);
                    if (tick && answer.successful()) {
                        if (std::holds_alternative<Snapshot>(answer.message->payload)) { success = status->snapshot(std::move(*answer.message), *tick); }
                        else if (const auto* error = std::get_if<ErrorPayload>(&answer.message->payload)) {
                            status->rpc_error(error->code); success = error->code == ErrorCode::view_unavailable;
                        }
                    } else { status->invalidate(!server); }
                    if (status->hello_required()) { server.reset(); }
                    if (tick) { status->attempt_completed(success, *tick, static_cast<unsigned>(random() % 101U)); }
                    if (!success) { ++status_report.resync_failures; }
                } else {
                    current->result.set_value(std::move(answer)); current.reset();
                }
                { std::lock_guard lock(mutex); active = 0; }
                { std::lock_guard lock(status_mutex); status_report.encoded_peak = budget.peak(); }
                if (fatal) { break; }
            }
        } catch (...) {
            mark_failed();
            if (!signaled) { try { ready.set_exception(std::make_exception_ptr(std::runtime_error("ipc_client_start"))); } catch (...) {} }
        }
        { std::lock_guard lock(status_mutex); status_report.clock_failed = clock.failed(); status_report.stopped = true;
            status_report.encoded_peak = budget.peak(); if (status) { status->invalidate(true, ConsumerState::disconnected); }
        }
        if (current) { current->result.set_value({{}, QueryFailure::unavailable}); }
        std::lock_guard lock(mutex); stopped = true; active = 0;
        for (auto& job : jobs) { job->result.set_value({{}, QueryFailure::stopped}); } jobs.clear();
    }
};
QueryClient::QueryClient(QueryClientOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
QueryClient::~QueryClient() { stop(); }
QueryResult QueryClient::query(Query operation, domain::MonotonicTime deadline, std::optional<ViewIdentity> expected) { return impl_->query(operation, deadline, std::move(expected)); }
void QueryClient::stop() noexcept { impl_->stop(); }
ConsumerView QueryClient::view() { return impl_->view(); }
ConsumerMetrics QueryClient::status_metrics() const noexcept { return impl_->metrics(); }
}  // namespace sbk::edge::ipc
