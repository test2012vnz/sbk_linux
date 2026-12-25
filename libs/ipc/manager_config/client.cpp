#include <sbk_edge/ipc/manager_config/client.hpp>
#include "credential_multipart.hpp"
#include "transport_support.hpp"
#include <condition_variable>
#include <deque>

namespace sbk::edge::ipc::manager_config {
namespace {
using namespace support;
using namespace transport;
Result<Message> fail(CodecError error) { return {{}, error}; }
using CallResult = std::variant<Result<Message>, Result<CredentialBundleDelivery>>;
CallResult fail_call(CodecError error, bool credential) {
    return credential ? CallResult{Result<CredentialBundleDelivery>{{}, error}} : CallResult{fail(error)};
}
struct Completion {
    std::mutex mutex;
    std::condition_variable ready;
    std::optional<CallResult> result;

    void finish(CallResult value) {
        {
            std::lock_guard lock(mutex);
            result.emplace(std::move(value));
        }
        ready.notify_one();
    }
};
struct Call {
    Payload payload;
    Steady::time_point deadline;
    std::shared_ptr<Completion> completion;
    bool liveness{};
    bool credential{};
};
}
class Client::Impl {
public:
    explicit Impl(ClientOptions value) : options(std::move(value)), clock(options.clock),
        worker([this](std::stop_token stop) { run(stop); }) {}
    ~Impl() { stop(); }
    ClockFailure clock_failure() const noexcept { return clock.failure(); }
    void stop() noexcept {
        worker.request_stop();
        changed.notify_all();
        if (worker.joinable()) { worker.join(); }
    }
    Result<Message> call(Payload payload, Steady::time_point deadline, bool liveness) {
        if (std::holds_alternative<CredentialBundleRequest>(payload)) { return fail(CodecError::invalid_message); }
        auto outcome = call_job(std::move(payload), deadline, liveness, false);
        if (auto* result = std::get_if<Result<Message>>(&outcome)) { return std::move(*result); }
        return fail(CodecError::invalid_message);
    }
    CredentialBundleCall credential_call(CredentialBundleRequest request, Steady::time_point deadline) {
        CredentialBundleCall call;
        auto outcome = call_job(Payload{std::move(request)}, deadline, false, true);
        if (auto* result = std::get_if<Result<CredentialBundleDelivery>>(&outcome)) {
            if (result->value) { call.delivery = std::move(*result->value); }
            else { call.codec_error = result->error; }
            return call;
        }
        const auto* message = std::get_if<Result<Message>>(&outcome);
        if (!message) { call.codec_error = CodecError::invalid_message; return call; }
        if (!message->value) { call.codec_error = message->error; return call; }
        call.response = std::move(*message->value);
        if (const auto* error = std::get_if<Error>(&call.response->payload)) { call.response_error = *error; }
        return call;
    }
    CallResult call_job(Payload payload, Steady::time_point deadline, bool liveness, bool credential) {
        const auto now = Steady::now();
        if (deadline <= now || deadline > now + 5s) { return fail_call(CodecError::deadline_expired, credential); }
        const auto index = payload.index();
        const bool branch=std::holds_alternative<BranchRequest>(payload);
        const bool regular = (index < 14 && index % 2 == 0) || std::holds_alternative<GetPollingConfig>(payload) ||
            std::holds_alternative<SubmitPollingReceipt>(payload) || std::holds_alternative<GetTimeStatus>(payload) ||
            std::holds_alternative<GetConfigCatalog>(payload) || std::holds_alternative<ArchiveCatalogQuery>(payload) || branch ||
            std::holds_alternative<GetAlarmView>(payload) || std::holds_alternative<AlarmAckRequest>(payload) ||
            std::holds_alternative<PublishNetworkObservation>(payload) || std::holds_alternative<GetNetworkObservation>(payload) ||
            std::holds_alternative<WanOperationRequest>(payload) || std::holds_alternative<PublishNetworkPolicyProof>(payload);
        const bool credential_ack = std::holds_alternative<CredentialBundleAckRequest>(payload);
        const bool credential_request = std::holds_alternative<CredentialBundleRequest>(payload);
        if ((!regular && !credential_ack && !credential_request) || credential != credential_request) {
            return fail_call(CodecError::invalid_message, credential);
        }
        const auto completion = std::make_shared<Completion>();
        Call job{std::move(payload), (credential || branch) ? deadline : std::min(deadline, now + 500ms), completion, liveness, credential};
        const auto expiry = job.deadline;
        {
            std::lock_guard lock(mutex);
            if (closed) { return fail_call(CodecError::clock_unavailable, credential); }
            if (credits == 4 || (liveness ? liveness_credit : credits - static_cast<unsigned>(liveness_credit) >= 3)) {
                return fail_call(CodecError::resource_limit, credential);
            }
            if (liveness) { queue.push_front(std::move(job)); liveness_credit = true; }
            else { queue.push_back(std::move(job)); }
            ++credits;
        }
        changed.notify_one();
        std::unique_lock completion_lock(completion->mutex);
        if (!completion->ready.wait_until(completion_lock, expiry, [&] { return completion->result.has_value(); })) {
            return fail_call(CodecError::deadline_expired, credential);
        }
        return std::move(*completion->result);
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
                             const Uuid& client, std::optional<Uuid> server, Limits effective, std::stop_token stop,
                             std::optional<CredentialBundleDelivery>* credential_delivery = nullptr) {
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
            SecretMessageWiper wipe_response(response);
            if (!socket.recv(response, zmq::recv_flags::dontwait)) { continue; }
            if (response.more()) {
                const bool expected_credential = credential_delivery &&
                    std::holds_alternative<CredentialBundleRequest>(request.payload);
                if (expected_credential) {
                    auto decoded = decode(view(response), MessageKind::reply, effective);
                    if (!decoded.successful()) {
                        const auto remaining = response.size() <= effective.reply ? effective.reply - response.size() : 0U;
                        if (!drain_and_wipe(socket, true, remaining)) { return fail(CodecError::malformed_wire); }
                        return decoded;
                    }
                    if (decoded.value->header.request_id != header.request_id) {
                        const auto remaining = response.size() <= effective.reply ? effective.reply - response.size() : 0U;
                        if (!drain_and_wipe(socket, true, remaining)) { return fail(CodecError::malformed_wire); }
                        continue;
                    }
                    const auto received = clock.check();
                    const auto* reply = std::get_if<CredentialBundleReply>(&decoded.value->payload);
                    if (!received || !fresh(decoded.value->header, clock, *received) ||
                        !correlates(request, *decoded.value) || !reply) {
                        const auto remaining = response.size() <= effective.reply ? effective.reply - response.size() : 0U;
                        if (!drain_and_wipe(socket, true, remaining)) { return fail(CodecError::malformed_wire); }
                        return fail(CodecError::correlation_mismatch);
                    }
                    auto secret = receive_credential_frame(socket, reply->descriptor, std::move(scratch));
                    if (!secret.successful()) { return {{}, secret.error}; }
                    CredentialBundleDelivery delivery;
                    delivery.delivery_id = *header.request_id;
                    delivery.generation = reply->generation;
                    delivery.credential_ref = reply->credential_ref;
                    delivery.trust_ref = reply->trust_ref;
                    delivery.descriptor = reply->descriptor;
                    delivery.bundle = std::make_unique<CredentialSecretFrame>(std::move(*secret.value));
                    *credential_delivery = std::move(delivery);
                    return decoded;
                }
                const auto remaining = response.size() <= effective.reply ? effective.reply - response.size() : 0U;
                if (!drain_and_wipe(socket, true, remaining)) { return fail(CodecError::malformed_wire); }
                return fail(CodecError::malformed_wire);
            }
            auto decoded = decode(view(response), MessageKind::reply, effective);
            if (!decoded.successful()) { return decoded; }
            if (credential_delivery && std::holds_alternative<CredentialBundleRequest>(request.payload) &&
                std::holds_alternative<CredentialBundleReply>(decoded.value->payload)) {
                return fail(CodecError::malformed_wire);
            }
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
            const auto requested_reply_cap = options.offer_credential_delivery ? credential_reply_cap : legacy_reply_cap;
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
                bool local_feature_rejected = false;
                std::optional<CredentialBundleDelivery> credential_delivery;
                try {
                    if (Steady::now() < job->deadline && Steady::now() >= reconnect) {
                        bool negotiated = server.has_value();
                        if (!socket) {
                            socket.emplace(*context, zmq::socket_type::dealer);
                            configure(*socket, requested_reply_cap); socket->set(zmq::sockopt::immediate, 1);
                            if (options.offer_credential_delivery) {
                                socket->set(zmq::sockopt::sndhwm, 1);
                                socket->set(zmq::sockopt::rcvhwm, 1);
                            }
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
                            if (options.offer_credential_delivery) {
                                offer.supported.emplace_back(credential_delivery_v1);
                            }
                            if (options.offer_polling) { offer.supported.emplace_back(polling_v1); }
                            if (options.offer_polling && options.offer_polling_v2) { offer.supported.emplace_back(polling_v2); }
                            if (options.offer_time) { offer.supported.emplace_back(time_read_v1); }
                            if (options.offer_archive_catalog) { offer.supported.emplace_back(archive_catalog_v1); }
                            if (options.offer_mx05_alarms) { offer.supported.emplace_back(mx05_alarms_v1); }
                            if (options.offer_network_observation) { offer.supported.emplace_back(network_observed_v1); }
                            if (options.offer_wan_operation) { offer.supported.emplace_back(wan_operation_v1); }
                            if (options.offer_network_policy_proof) { offer.supported.emplace_back(network_policy_proof_v1); }
                            if (options.offer_config_catalog) { offer.supported.emplace_back(config_catalog_read_v1); }
                            if (options.offer_time_policy_catalog) { offer.supported.emplace_back(time_policy_catalog_v1); }
                            if (options.offer_storage_inventory) { offer.supported.emplace_back(storage_inventory_v1); }
                            if (options.offer_config_branches) {
                                offer.supported.emplace_back(config_branches_v1); offer.branch_request_bytes=branch_request_cap;
                                if(options.offer_source_maintenance){offer.supported.emplace_back(source_maintenance_v1);}
                            }
                            offer.limits.reply = requested_reply_cap;
                            offer.required = options.required_features;
                            result = exchange(*socket, offer, job->deadline, client, {}, effective, stop);
                            if (result.successful()) {
                                if (auto* hello = std::get_if<HelloReply>(&result.value->payload)) {
                                    const bool consistent = std::all_of(hello->features.begin(), hello->features.end(), [&](const auto& f) {
                                        return std::find(offer.supported.begin(), offer.supported.end(), f) != offer.supported.end();
                                    }) && std::all_of(offer.required.begin(), offer.required.end(), [&](const auto& f) { return selected(*hello, f); });
                                    const auto request_limit=selected(*hello,config_branches_v1)&&offer.branch_request_bytes?
                                        *offer.branch_request_bytes:offer.limits.request;
                                    if (consistent && hello->limits.request <= request_limit && hello->limits.reply <= offer.limits.reply) {
                                        server = result.value->header.server_instance;
                                        negotiated_features = std::move(hello->features);
                                        effective = hello->limits; negotiated = true; delay = 250ms;
                                    } else { result = fail(CodecError::unsupported_feature); }
                                }
                            }
                        }
                        if (negotiated) {
                            const auto* catalog = std::get_if<GetConfigCatalog>(&job->payload);
                            const auto* branch=std::get_if<BranchRequest>(&job->payload);
                            if (((std::holds_alternative<GetAlarmView>(job->payload) || std::holds_alternative<AlarmAckRequest>(job->payload)) &&
                                std::find(negotiated_features.begin(), negotiated_features.end(), mx05_alarms_v1) == negotiated_features.end()) ||
                                ((std::holds_alternative<PublishNetworkObservation>(job->payload) ||
                                  std::holds_alternative<GetNetworkObservation>(job->payload)) &&
                                 std::find(negotiated_features.begin(), negotiated_features.end(), network_observed_v1) == negotiated_features.end()) ||
                                (std::holds_alternative<WanOperationRequest>(job->payload) &&
                                std::find(negotiated_features.begin(), negotiated_features.end(), wan_operation_v1) == negotiated_features.end()) ||
                                (std::holds_alternative<PublishNetworkPolicyProof>(job->payload) &&
                                std::ranges::find(negotiated_features, network_policy_proof_v1) == negotiated_features.end()) ||
                                (std::holds_alternative<BranchRequest>(job->payload) &&
                                std::find(negotiated_features.begin(),negotiated_features.end(),config_branches_v1)==negotiated_features.end()) ||
                                (branch&&source_maintenance_action(branch->action)&&
                                std::find(negotiated_features.begin(),negotiated_features.end(),source_maintenance_v1)==negotiated_features.end()) ||
                                (catalog && ((catalog->owner == CatalogOwner::time_policy &&
                                std::find(negotiated_features.begin(), negotiated_features.end(), time_policy_catalog_v1) == negotiated_features.end()) ||
                                (catalog->storage_inventory && std::find(negotiated_features.begin(), negotiated_features.end(), storage_inventory_v1) == negotiated_features.end())))) {
                                local_feature_rejected = true;
                                result = fail(CodecError::unsupported_feature);
                            } else {
                                auto call_limits = effective;
                                if (std::holds_alternative<PublishNetworkObservation>(job->payload) ||
                                    std::holds_alternative<PublishNetworkPolicyProof>(job->payload)) {
                                    call_limits.request = network_observation_message_cap;
                                }
                                result = exchange(*socket, std::move(job->payload), job->deadline, client, server,
                                    call_limits, stop, job->credential ? &credential_delivery : nullptr);
                            }
                        }
                        if (result.successful()) {
                            const auto required = required_reply_feature(result.value->payload);
                            if (!required.empty() && std::find(negotiated_features.begin(), negotiated_features.end(), required) ==
                                negotiated_features.end()) { result = fail(CodecError::unsupported_feature); }
                        }
                        if (!result.successful()) { credential_delivery.reset(); }
                        const auto* error = result.value ? std::get_if<Error>(&result.value->payload) : nullptr;
                        if (result.error == CodecError::deadline_expired) { ++timeouts; }
                        else if (result.successful()) { timeouts = 0; }
                        // Deadline after send is ambiguous. Retain the session for exact application retries.
                        if (!server || timeouts >= 2 || (error && error->code == ErrorCode::server_changed) ||
                            (!local_feature_rejected && result.error && result.error != CodecError::deadline_expired && result.error != CodecError::resource_limit)) {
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
                if (job->credential && credential_delivery) {
                    job->completion->finish(Result<CredentialBundleDelivery>{std::move(credential_delivery), {}});
                } else {
                    job->completion->finish(std::move(result));
                }
            }
        } catch (...) {}
        std::lock_guard lock(mutex);
        closed = true;
        for (auto& job : queue) { job.completion->finish(fail_call(CodecError::clock_unavailable, job.credential)); }
        queue.clear();
    }
};
Client::Client(ClientOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Client::~Client() = default;
Result<Message> Client::call(Payload payload, std::chrono::steady_clock::time_point end, bool liveness) {
    try { return impl_->call(std::move(payload), end, liveness); }
    catch (...) { return {{}, CodecError::allocation_failed}; }
}
CredentialBundleCall Client::get_credential_bundle(CredentialBundleRequest request,
    std::chrono::steady_clock::time_point end) {
    try {
        return impl_->credential_call(std::move(request), end);
    } catch (...) { CredentialBundleCall result; result.codec_error = CodecError::allocation_failed; return result; }
}
Result<Message> Client::acknowledge_credential_bundle(CredentialBundleDelivery& delivery,
    std::chrono::steady_clock::time_point end) {
    try {
        const CredentialBundleAckRequest request{delivery.delivery_id, delivery.generation};
        delivery.bundle.reset();
        return impl_->call(Payload{request}, end, false);
    } catch (...) { return {{}, CodecError::allocation_failed}; }
}
void Client::stop() noexcept { impl_->stop(); }
ClockFailure Client::clock_failure() const noexcept { return impl_->clock_failure(); }
}
