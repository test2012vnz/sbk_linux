#include <sbk_edge/ipc/manager_config/client.hpp>
#include "transport_support.hpp"
#include <condition_variable>
#include <deque>
#include <future>

namespace sbk::edge::ipc::manager_config {
namespace {
using namespace support;
using namespace transport;
Result<Message> fail(CodecError error) { return {{}, error}; }
struct Call {
    Payload payload;
    Steady::time_point deadline;
    std::promise<Result<Message>> completion;
    bool liveness{};
};
}
class Client::Impl {
public:
    explicit Impl(ClientOptions value) : options(std::move(value)), clock(options.clock),
        worker([this](std::stop_token stop) { run(stop); }) {}
    ~Impl() { stop(); }
    void stop() noexcept {
        worker.request_stop();
        changed.notify_all();
        if (worker.joinable()) { worker.join(); }
    }
    Result<Message> call(Payload payload, Steady::time_point deadline, bool liveness) {
        const auto now = Steady::now();
        if (deadline <= now || deadline > now + 5s) { return fail(CodecError::deadline_expired); }
        const auto index = payload.index();
        if (!index || index >= 14 || index % 2 != 0) { return fail(CodecError::invalid_message); }
        Call job{std::move(payload), std::min(deadline, now + 500ms), {}, liveness};
        const auto expiry = job.deadline;
        auto result = job.completion.get_future();
        {
            std::lock_guard lock(mutex);
            if (closed) { return fail(CodecError::clock_unavailable); }
            if (credits == 4 || (liveness ? liveness_credit : credits - static_cast<unsigned>(liveness_credit) >= 3)) {
                return fail(CodecError::resource_limit);
            }
            if (liveness) { queue.push_front(std::move(job)); liveness_credit = true; }
            else { queue.push_back(std::move(job)); }
            ++credits;
        }
        changed.notify_one();
        if (result.wait_until(expiry) != std::future_status::ready) { return fail(CodecError::deadline_expired); }
        return result.get();
    }

private:
    ClientOptions options;
    Clock clock;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Call> queue;
    unsigned credits{};
    bool liveness_credit{}, closed{};
    std::jthread worker;

    Result<Message> exchange(zmq::socket_t& socket, Payload payload, Steady::time_point deadline,
                             const Uuid& client, std::optional<Uuid> server, Limits effective, std::stop_token stop) {
        const auto now = clock.check();
        if (!now) { return fail(CodecError::clock_unavailable); }
        const auto end = nanos(deadline);
        if (end <= *now) { return fail(CodecError::deadline_expired); }
        Header header;
        header.host_boot = clock.boot(); header.clock = clock.identity(); header.sampled_ns = *now;
        header.deadline_ns = end; header.client_instance = client; header.request_id = uuid(); header.expected_server = server;
        Message request{header, std::move(payload)};
        Frame frame(request, effective);
        if (!frame.bytes) { return fail(frame.error.value_or(CodecError::resource_limit)); }
        bool sent = false;
        while (!stop.stop_requested()) {
            const auto check = clock.check();
            if (!check) { return fail(CodecError::clock_unavailable); }
            if (end - *check <= limits::age_guard_ns) { break; }
            if (!sent) { sent = socket.send(zmq::buffer(frame.bytes.get(), frame.size), zmq::send_flags::dontwait).has_value(); }
            if (!readable(socket, 5)) { continue; }
            Credit scratch(process_budget(), effective.reply);
            if (!scratch) { continue; }
            zmq::message_t response;
            if (!socket.recv(response, zmq::recv_flags::dontwait)) { continue; }
            if (response.more()) {
                Credit drain_credit(process_budget(), limits::reply_bytes);
                if (drain_credit) { (void)drain(socket, true); }
                return fail(CodecError::malformed_wire);
            }
            auto decoded = decode(view(response), MessageKind::reply, effective);
            if (!decoded.successful()) { return decoded; }
            if (decoded.value->header.request_id != header.request_id) { continue; }
            const auto received = clock.check();
            if (!received || !fresh(decoded.value->header, clock, *received) || !correlates(request, *decoded.value)) {
                return fail(CodecError::correlation_mismatch);
            }
            if (const auto* apply = std::get_if<ApplyDelivery>(&decoded.value->payload);
                apply && apply->delivery && apply->delivery->key.deadline_ns - *received <= limits::age_guard_ns) {
                return fail(CodecError::deadline_expired);
            }
            return decoded;
        }
        return fail(CodecError::deadline_expired);
    }
    void run(std::stop_token stop) noexcept {
        try {
            auto context = shared_context();
            std::optional<zmq::socket_t> socket;
            Uuid client{};
            std::optional<Uuid> server;
            std::vector<std::string> negotiated_features;
            Limits effective;
            QueryClientOptions keys;
            keys.secret_key_file = options.secret_key; keys.public_key_file = options.public_key; keys.server_key_file = options.server_key;
            auto reconnect = Steady::time_point{};
            auto delay = 250ms;
            unsigned timeouts = 0;
            const auto reset = [&] {
                const auto jitter = std::chrono::milliseconds(client.back() % 101U);
                socket.reset(); server.reset(); negotiated_features.clear(); timeouts = 0;
                reconnect = Steady::now() + std::min(delay + jitter, 2000ms);
                delay = std::min(delay * 2, 2000ms);
            };
            while (!stop.stop_requested() && clock.check()) {
                std::optional<Call> job;
                {
                    std::unique_lock lock(mutex);
                    changed.wait_for(lock, 50ms, [&] { return stop.stop_requested() || !queue.empty(); });
                    if (stop.stop_requested()) { break; }
                    if (!queue.empty()) { job.emplace(std::move(queue.front())); queue.pop_front(); }
                }
                if (!job) { continue; }
                auto result = fail(CodecError::deadline_expired);
                try {
                    if (Steady::now() < job->deadline && Steady::now() >= reconnect) {
                        bool negotiated = server.has_value();
                        if (!socket) {
                            socket.emplace(*context, zmq::socket_type::dealer);
                            configure(*socket, reply_cap); socket->set(zmq::sockopt::immediate, 1);
                            client_keys(*socket, keys);
                            socket->connect(platform::linux::query_endpoint_uri(options.directory));
                            client = uuid(); effective = {};
                        }
                        if (!negotiated) {
                            HelloRequest offer;
                            for (const auto f : features) { offer.supported.emplace_back(f); }
                            if (options.offer_network_v2) {
                                offer.supported.emplace_back(desired_network_v2);
                                offer.supported.emplace_back(apply_network_v2);
                            }
                            offer.required = options.required_features;
                            result = exchange(*socket, offer, job->deadline, client, {}, effective, stop);
                            if (result.successful()) {
                                if (auto* hello = std::get_if<HelloReply>(&result.value->payload)) {
                                    const bool consistent = std::all_of(hello->features.begin(), hello->features.end(), [&](const auto& f) {
                                        return std::find(offer.supported.begin(), offer.supported.end(), f) != offer.supported.end();
                                    }) && std::all_of(offer.required.begin(), offer.required.end(), [&](const auto& f) { return selected(*hello, f); });
                                    if (consistent && hello->limits.request <= offer.limits.request && hello->limits.reply <= offer.limits.reply) {
                                        server = result.value->header.server_instance;
                                        negotiated_features = std::move(hello->features);
                                        effective = hello->limits; negotiated = true; delay = 250ms;
                                    } else { result = fail(CodecError::unsupported_feature); }
                                }
                            }
                        }
                        if (negotiated) { result = exchange(*socket, std::move(job->payload), job->deadline, client, server, effective, stop); }
                        if (result.successful()) {
                            const auto required = required_reply_feature(result.value->payload);
                            if (!required.empty() && std::find(negotiated_features.begin(), negotiated_features.end(), required) ==
                                negotiated_features.end()) { result = fail(CodecError::unsupported_feature); }
                        }
                        const auto* error = result.value ? std::get_if<Error>(&result.value->payload) : nullptr;
                        if (result.error == CodecError::deadline_expired) { ++timeouts; }
                        else if (result.successful()) { timeouts = 0; }
                        // Deadline after send is ambiguous. Retain the session for exact application retries.
                        if (!server || timeouts >= 2 || (error && error->code == ErrorCode::server_changed) ||
                            (result.error && result.error != CodecError::deadline_expired && result.error != CodecError::resource_limit)) {
                            reset();
                        }
                    }
                } catch (...) {
                    reset(); result = fail(CodecError::clock_unavailable);
                }
                const bool internal = job->liveness;
                {
                    std::lock_guard lock(mutex);
                    --credits; if (internal) { liveness_credit = false; }
                }
                job->completion.set_value(std::move(result));
            }
        } catch (...) {}
        std::lock_guard lock(mutex);
        closed = true;
        for (auto& job : queue) { job.completion.set_value(fail(CodecError::clock_unavailable)); }
        queue.clear();
    }
};
Client::Client(ClientOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Client::~Client() = default;
Result<Message> Client::call(Payload payload, std::chrono::steady_clock::time_point end, bool liveness) {
    try { return impl_->call(std::move(payload), end, liveness); }
    catch (...) { return {{}, CodecError::allocation_failed}; }
}
void Client::stop() noexcept { impl_->stop(); }
}
