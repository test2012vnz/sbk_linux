#include <sbk_edge/net_agent/network_participant.hpp>
#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>

#include <algorithm>
#include <condition_variable>
#include <future>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <variant>

namespace sbk::edge::net_agent {
namespace {
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;

constexpr auto lease_period = 3s;
constexpr auto poll_period = 250ms;
constexpr auto rpc_budget = 300ms;
constexpr auto ipsec_readback_budget = 750ms;
constexpr auto receipt_retry = 50ms;
constexpr auto observation_period = 1s;
constexpr auto observation_read_budget = 100ms;
constexpr auto policy_read_budget = 600ms;
constexpr auto observation_publish_budget = 120ms;
constexpr auto clock_guard = std::chrono::nanoseconds(ipc::limits::age_guard_ns);

enum class Stage { accept, running, report };
using DeliveryPlan = std::variant<NetworkPlan, NetworkV2Plan>;

struct Work {
    Work(mc::DeliveryKey value, std::optional<DeliveryPlan> operation)
        : key(std::move(value)), plan(std::move(operation)), stage(plan ? Stage::accept : Stage::report) {}

    [[nodiscard]] Clock::time_point deadline() const {
        return Clock::time_point(std::chrono::nanoseconds(key.deadline_ns)) - clock_guard;
    }

    [[nodiscard]] mc::SubmitReceipt receipt() const {
        if (stage == Stage::accept) { return {key, 1, mc::Outcome::accepted}; }
        const auto outcome = result.status == ApplyStatus::applied ? mc::Outcome::applied : mc::Outcome::failed;
        return {key, plan ? 2U : 1U, outcome};
    }

    mc::DeliveryKey key;
    std::optional<DeliveryPlan> plan;
    Stage stage;
    bool terminal_sent{};
    ApplyResult result;
    std::future<ApplyResult> finished;
    std::future<bool> report_admission;
    ipc::ProfileHash hardware{};
    std::stop_source cancel;
};

class BackendExecutor {
public:
    explicit BackendExecutor(NetworkBackend& backend) : backend_(backend), thread_([this](std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::packaged_task<void()> job;
            {
                const auto due = backend_.maintenance_deadline();
                std::unique_lock lock(mutex_);
                const auto ready = [&] { return job_.valid(); };
                if (due != Clock::time_point::max()) { ready_.wait_until(lock, stop, due, ready); }
                else { ready_.wait(lock, stop, ready); }
                job = std::move(job_);
            }
            if (job.valid()) { job(); }
            else if (!stop.stop_requested()) {
                try { backend_.maintain({stop, Clock::now() + 1s, nullptr, {}}); }
                catch (...) { failed_.store(true); }
            }
        }
    }) {}

    template<class Action>
    auto post(Action action) {
        std::packaged_task<std::invoke_result_t<Action>()> complete(std::move(action));
        auto result = complete.get_future();
        {
            std::lock_guard lock(mutex_);
            if (job_.valid()) { throw std::logic_error("network backend executor full"); }
            job_ = std::packaged_task<void()>(std::move(complete));
        }
        ready_.notify_one();
        return result;
    }

    [[nodiscard]] bool healthy() const noexcept { return !failed_.load(); }

private:
    NetworkBackend& backend_;
    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::packaged_task<void()> job_;
    std::atomic<bool> failed_{};
    std::jthread thread_;
};

bool transient(const ipc::Result<mc::Message>& reply) {
    if (!reply.value) {
        return reply.error == ipc::CodecError::deadline_expired || reply.error == ipc::CodecError::resource_limit;
    }
    const auto* error = std::get_if<mc::Error>(&reply.value->payload);
    return error && (error->code == ipc::ErrorCode::busy || error->code == ipc::ErrorCode::resource_limit);
}

bool available(const mc::OwnerStatus& owner) {
    return owner.lifecycle == mc::Lifecycle::running && owner.readiness == mc::Readiness::ready &&
        (owner.reset == mc::ResetPhase::idle || owner.reset == mc::ResetPhase::completed) && owner.current.has_value();
}

class Participant {
public:
    Participant(const domain::HardwareProfile& profile, NetworkBackend& backend, const NetworkRpc& rpc,
                std::stop_token stop, const ParticipantObserver& observer)
        : profile_(profile), backend_(backend), rpc_(rpc), stop_(stop), observer_(observer), worker_(backend) {}

    void run() {
        try {
            while (!stop_.stop_requested() && worker_.healthy()) {
                const auto now = Clock::now();
                if (blocked_) {
                    fence();
                } else if (!session_) {
                    if (now >= next_poll_) { open(now); }
                } else if (!live(now)) {
                    fence();
                } else {
                    if (now >= next_poll_) { poll(now); }
                    const auto after_poll = Clock::now();
                    if (live(after_poll)) {
                        observe(after_poll);
                        if (work_ && !observation_.valid() && live(Clock::now())) { progress(Clock::now()); }
                    }
                }
                std::this_thread::sleep_for(10ms);
            }
        } catch (...) {
            fence();
            finish_backend();
            throw;
        }
        fence();
        finish_backend();
    }

private:
    void finish_backend() {
        const bool clean = worker_.post([this] {
            const OperationWindow window{{}, Clock::now() + backend_.shutdown_budget(), nullptr, {}};
            return backend_.shutdown(window);
        }).get();
        if (!clean) { throw std::runtime_error("network_backend_shutdown_failed"); }
    }

    bool live(Clock::time_point now) const {
        return !stop_.stop_requested() && now < lease_.load() && (!work_ || now < work_->deadline());
    }

    void notify(ParticipantEventKind kind, const Work* work = nullptr,
                RestoreStatus restore = RestoreStatus::not_needed) const noexcept {
        if (observer_) {
            try { observer_({kind, work ? std::optional{work->key} : std::nullopt, restore}); }
            catch (...) {}
        }
    }

    void open(Clock::time_point started) {
        next_poll_ = started + poll_period;
        auto reply = rpc_(mc::OpenParticipant{}, started + rpc_budget, true);
        if (stop_.stop_requested() || !reply.successful()) { return; }
        const auto* session = std::get_if<mc::ParticipantSession>(&reply.value->payload);
        if (!session) { return; }
        session_ = *session;
        lease_.store(started + lease_period);
        next_poll_ = Clock::now();
        notify(ParticipantEventKind::registered);
    }

    void poll(Clock::time_point started) {
        next_poll_ = started + poll_period;
        // Poll independently of the apply worker and preserve one liveness credit in Client.
        auto reply = rpc_(mc::GetApply{*session_}, std::min(started + rpc_budget, lease_.load()), true);
        if (!live(Clock::now())) { fence(); return; }
        if (transient(reply)) { return; }

        const auto* incoming = reply.successful() ? std::get_if<mc::ApplyDelivery>(&reply.value->payload) : nullptr;
        if (!incoming || incoming->owner.instance != session_->owner || !available(incoming->owner)) {
            fence();
            return;
        }
        if (work_ && !matches_active(*incoming)) { fence(); return; }
        lease_.store(started + lease_period);
        observed_owner_version_ = incoming->owner.apply == mc::ApplyPhase::applied ? incoming->owner.current : std::nullopt;
        if (!work_ && incoming->delivery) { admit(*incoming); }
    }

    bool matches_active(const mc::ApplyDelivery& incoming) const {
        if (incoming.owner.current != work_->key.version) { return false; }
        if (incoming.delivery) { return incoming.delivery->key == work_->key; }
        // A terminal receipt may have been registered even though its ACK was lost.
        return work_->stage == Stage::report && work_->terminal_sent &&
            (incoming.owner.apply == mc::ApplyPhase::applying || incoming.owner.apply == mc::ApplyPhase::applied ||
             incoming.owner.apply == mc::ApplyPhase::failed);
    }

    void admit(const mc::ApplyDelivery& incoming) {
        const auto& delivery = *incoming.delivery;
        if (delivery.key.deadline_ns <= ipc::limits::age_guard_ns || delivery.key.session != *session_ ||
            incoming.owner.current != delivery.key.version ||
            incoming.owner.apply != mc::ApplyPhase::applying) { fence(); return; }
        if (last_ == delivery.key) { return; }

        std::optional<DeliveryPlan> plan;
        if (delivery.key.digest == delivery.projection.digest) {
            if (std::holds_alternative<mc::NetworkV2>(delivery.projection.payload)) {
                if (backend_.ipsec_lifecycle()) {
                    if (auto v2 = build_network_v2_plan(profile_, delivery)) { plan.emplace(std::move(*v2)); }
                }
            } else if (auto v1 = build_network_plan(profile_, delivery.projection)) {
                plan.emplace(std::move(*v1));
            }
        }
        work_.emplace(delivery.key, std::move(plan));
        work_->hardware = delivery.projection.hardware;
        next_receipt_ = Clock::now();
        if (!live(next_receipt_)) { fence(); }
    }

    void progress(Clock::time_point now) {
        if (work_->stage == Stage::running) {
            if (work_->finished.wait_for(0ms) != std::future_status::ready) { return; }
            collect(*work_);
            work_->stage = Stage::report;
            next_receipt_ = now;
        }
        if (now >= next_receipt_) { submit(now); }
    }

    void collect(Work& work) {
        if (work.finished.valid()) { work.result = work.finished.get(); }
    }

    void start_worker() {
        auto& work = *work_;
        auto* plan = &*work.plan;
        const auto deadline = work.deadline();
        work.finished = worker_.post([this, plan, deadline, stop = work.cancel.get_token()] {
            const OperationWindow window{stop, deadline, &lease_, stop_};
            return std::visit([&](const auto& desired) { return apply_network(desired, backend_, window); }, *plan);
        });
        work.stage = Stage::running;
        notify(ParticipantEventKind::accepted, &work);
    }

    void reject_local_proof(Work& work) {
        if (!work.result.ipsec_undo || work.terminal_sent || !live(Clock::now())) {
            fence();
            return;
        }
        // Keep polling while the executor contains the failed candidate. The
        // next report uses the same delivery and sequence only if still live.
        work.finished = worker_.post([&result = work.result] {
            result.status = ApplyStatus::readback_failed;
            result.restore = restore_apply(result);
            return std::move(result);
        });
        work.stage = Stage::running;
    }

    void submit(Clock::time_point started) {
        auto& work = *work_;
        const auto receipt = work.receipt();
        auto proof_deadline = Clock::time_point::max();
        if (receipt.outcome == mc::Outcome::applied) {
            auto* ipsec = work.result.ipsec_undo.get();
            if (!work.report_admission.valid()) {
                work.report_admission = worker_.post([this, ipsec, &undo = work.result.undo,
                                                      deadline = work.deadline(), stop = work.cancel.get_token()] {
                    const auto budget = ipsec ? ipsec_readback_budget : rpc_budget;
                    const OperationWindow window{stop, std::min(deadline, Clock::now() + budget), &lease_, stop_};
                    return window.live() && backend_.may_report_applied(window) &&
                        (!ipsec || (backend_.verify(undo, window) && ipsec->verify(window)));
                });
                return;
            }
            if (work.report_admission.wait_for(0ms) != std::future_status::ready) { return; }
            if (!work.report_admission.get() || !backend_.report_is_current()) {
                reject_local_proof(work);
                return;
            }
            if (ipsec) { proof_deadline = ipsec->report_deadline(); }
            started = Clock::now();
            if (started >= proof_deadline || !live(started)) {
                reject_local_proof(work);
                return;
            }
        }
        work.terminal_sent = work.stage == Stage::report;
        next_receipt_ = started + receipt_retry;
        const auto deadline = std::min({started + rpc_budget, lease_.load(), work.deadline(), proof_deadline});
        auto response = rpc_(receipt, deadline, false);
        const auto now = Clock::now();
        const bool still_live = live(now);
        const auto* ack = response.successful() ? std::get_if<mc::ReceiptAck>(&response.value->payload) : nullptr;
        const bool terminal_ack = work.stage == Stage::report && ack && ack->receipt == receipt;
        // Client has already validated reply correlation and timing. Preserve a
        // recorded terminal result even if our coordinator resumed after expiry.
        if (!terminal_ack && !still_live) { fence(); return; }
        if (transient(response)) { return; }
        if (!ack || ack->receipt != receipt) { fence(); return; }
        if (work.stage == Stage::accept) {
            start_worker();
            return;
        }
        const bool applied = receipt.outcome == mc::Outcome::applied;
        if (applied) {
            worker_.post([this, version = work.key.version, &result = work.result] {
                backend_.commit(version);
                result.undo.clear();
                result.ipsec_undo.reset();
            }).get();
            observed_delivery_ = work.key;
            observed_policy_ = work.plan && std::holds_alternative<NetworkV2Plan>(*work.plan);
            observed_hardware_ = work.hardware;
        } else {
            observed_delivery_.reset();
        }
        const auto event = applied ? ParticipantEventKind::applied : ParticipantEventKind::failed;
        notify(event, &work, work.result.restore);
        blocked_ = work.result.restore == RestoreStatus::failed;
        last_ = work.key;
        work_.reset();
        if (!still_live) { fence(); }
    }

    void observe(Clock::time_point now) {
        const auto eligible = [&] {
            return backend_.observes_ipv4() && observation_supported_ && !work_ &&
                observed_delivery_ && observed_delivery_->version == observed_owner_version_;
        };
        if (observation_.valid()) {
            if (observation_.wait_for(0ms) != std::future_status::ready) { return; }
            try {
                auto sample = observation_.get();
                if (!eligible() || sample_delivery_ != observed_delivery_ ||
                    observation_sequence_ == std::numeric_limits<std::uint64_t>::max()) { return; }
                sample.version = observed_delivery_->version;
                sample.hardware = observed_hardware_;
                sample.sequence = ++observation_sequence_;
                const auto deadline = std::min(Clock::now() + observation_publish_budget, lease_.load());
                if (sample.policy && policy_proof_supported_) {
                    const auto result = rpc_(mc::PublishNetworkPolicyProof{*session_, sample}, deadline, false);
                    if (result.error != ipc::CodecError::unsupported_feature) { return; }
                    policy_proof_supported_ = false;
                }
                sample.policy.reset();
                const auto reply = rpc_(mc::PublishNetworkObservation{*session_, std::move(sample)}, deadline, false);
                if (reply.error == ipc::CodecError::unsupported_feature) { observation_supported_ = false; }
            } catch (...) {
                // The last published observation expires independently of the apply coordinator.
            }
            return;
        }
        if (!eligible() || now < next_observation_) { return; }
        next_observation_ = now + observation_period;
        sample_delivery_ = observed_delivery_;
        const bool check_policy = observed_policy_ && policy_proof_supported_;
        const auto deadline = std::min(now + (check_policy ? policy_read_budget : observation_read_budget), lease_.load());
        observation_ = worker_.post([this, deadline, delivery = *sample_delivery_, check_policy] {
            const OperationWindow window{{}, deadline, &lease_, stop_};
            auto sample = backend_.observe_ipv4(window);
            if (check_policy && window.live()) {
                if (const auto open = backend_.observe_policy(delivery.version, window)) {
                    sample.policy = mc::NetworkPolicyProof{delivery.apply, *open};
                }
            }
            return sample;
        });
    }

    void fence() {
        if (!session_ && !work_) { return; }
        lease_.store(Clock::time_point{});
        if (observation_.valid()) {
            observation_.wait();
            observation_ = {};
        }
        observed_delivery_.reset();
        sample_delivery_.reset();
        observed_owner_version_.reset();
        observation_sequence_ = 0;
        observation_supported_ = true;
        policy_proof_supported_ = true;
        const auto previous = std::exchange(session_, std::nullopt);
        auto restore = RestoreStatus::not_needed;
        if (work_) {
            work_->cancel.request_stop();
            try { collect(*work_); }
            catch (...) { work_->result.restore = RestoreStatus::failed; }
            if (work_->report_admission.valid()) { work_->report_admission.wait(); }
            restore = work_->result.restore;
            if (!work_->result.undo.empty() || work_->result.ipsec_undo) {
                try {
                    restore = worker_.post([&result = work_->result] { return restore_apply(result); }).get();
                } catch (...) { restore = RestoreStatus::failed; }
            }
            blocked_ = blocked_ || restore == RestoreStatus::failed;
        }
        notify(ParticipantEventKind::fenced, work_ ? &*work_ : nullptr, restore);
        work_.reset();
        last_.reset();
        if (previous) {
            try { (void)rpc_(mc::CloseParticipant{*previous}, Clock::now() + rpc_budget, false); }
            catch (...) {}
        }
        next_poll_ = Clock::now() + poll_period;
    }

    const domain::HardwareProfile& profile_;
    NetworkBackend& backend_;
    const NetworkRpc& rpc_;
    std::stop_token stop_;
    const ParticipantObserver& observer_;
    std::atomic<Clock::time_point> lease_{};
    std::optional<mc::ParticipantSession> session_;
    std::optional<Work> work_;
    std::optional<mc::DeliveryKey> last_;
    std::optional<mc::DeliveryKey> observed_delivery_, sample_delivery_;
    std::optional<mc::Version> observed_owner_version_;
    ipc::ProfileHash observed_hardware_{};
    std::future<mc::NetworkObservation> observation_;
    Clock::time_point next_observation_{};
    std::uint64_t observation_sequence_{};
    bool observation_supported_{true};
    bool observed_policy_{}, policy_proof_supported_{true};
    Clock::time_point next_poll_{}, next_receipt_{};
    bool blocked_{};
    BackendExecutor worker_;
};
}  // namespace

void run_network_participant(const domain::HardwareProfile& profile, NetworkBackend& backend,
                             const NetworkRpc& rpc, std::stop_token stop, const ParticipantObserver& observer) {
    Participant(profile, backend, rpc, stop, observer).run();
}

}  // namespace sbk::edge::net_agent
