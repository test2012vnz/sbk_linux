#include <sbk_edge/manager/mx05_alarm_service.hpp>

#include "mx05_alarm_store.hpp"

#include <cmath>
#include <condition_variable>
#include <deque>
#include <future>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <variant>

namespace sbk::edge::manager {
namespace {
using namespace std::chrono_literals;
using obs = observability::AlarmLifecycleOutcome;
constexpr auto poll_interval = 200ms;
constexpr auto poll_budget = 150ms;

std::int64_t mono_ms(Mx05Clock::time_point now) noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

bool fresh(const northbound::EvnCapture& capture, const northbound::EvnField& field, Mx05Clock::time_point now) noexcept {
    return capture.scope.runtime_epoch.valid() && capture.scope.site_revision != 0 && capture.sequence != 0 &&
        capture.max_age > 0ms && capture.captured_at <= now && capture.captured_at >= Mx05Clock::time_point{} &&
        now - capture.captured_at < capture.max_age && field.quality == domain::PointQuality::good &&
        field.value && std::isfinite(*field.value) && field.oldest_sample_at && field.newest_sample_at &&
        *field.oldest_sample_at >= Mx05Clock::time_point{} && *field.oldest_sample_at <= *field.newest_sample_at &&
        *field.newest_sample_at <= capture.captured_at && now - *field.oldest_sample_at < capture.max_age &&
        now - *field.oldest_sample_at <= std::chrono::milliseconds{mx05_production_rule.max_sample_age_ms};
}

void increment(std::uint64_t& count) noexcept {
    if (count != std::numeric_limits<std::uint64_t>::max()) { ++count; }
}
}  // namespace

void Mx05TelemetryInput::unavailable(observability::AlarmLifecycle& lifecycle, Mx05Clock::time_point now) noexcept {
    if (reading_ && last_sample_) {
        auto lost = *last_sample_;
        lost.quality = observability::AlarmSampleQuality::unavailable;
        lost.value.reset();
        (void)lifecycle.observe(mx05_production_rule.id, lost, mono_ms(now));
    }
    reading_.reset();
}

std::optional<observability::AlarmLifecycleEvent> Mx05TelemetryInput::update(observability::AlarmLifecycle& lifecycle,
    const std::optional<northbound::EvnProjection>& projection, Mx05Clock::time_point now) noexcept {
    if (!projection) { unavailable(lifecycle, now); return {}; }
    const auto& capture = projection->capture;
    const auto& field = projection->fields[static_cast<std::size_t>(northbound::EvnMetric::production_kw)];
    if (!fresh(capture, field, now)) { unavailable(lifecycle, now); return {}; }
    if (watermark_ && !northbound::newer_evn_capture(capture, *watermark_)) { return {}; }

    const auto sampled = mono_ms(*field.newest_sample_at);
    const auto& scope = capture.scope;
    if (last_sample_ && sampled <= last_sample_->sampled_mono_ms) {
        if (last_sample_->epoch != scope.runtime_epoch.bytes || last_sample_->source_revision != scope.site_revision) {
            unavailable(lifecycle, now);
        }
        return {};
    }
    const observability::AlarmSample sample{mx05_production_rule.source, scope.runtime_epoch.bytes,
        scope.site_revision, capture.sequence, sampled, observability::AlarmSampleQuality::good, *field.value};
    const auto result = lifecycle.observe(mx05_production_rule.id, sample, mono_ms(now));
    if (result.outcome != obs::accepted) { unavailable(lifecycle, now); return {}; }
    watermark_ = capture;
    last_sample_ = sample;
    reading_ = Mx05Reading{capture, *field.oldest_sample_at, *field.newest_sample_at, *field.value};
    return result.event;
}

class Mx05AlarmService::Impl final {
public:
    Impl(domain::RuntimeEpoch identity, std::optional<observability::AlarmActorId> actor, Poll poll,
        const std::optional<std::filesystem::path>& store)
        : epoch_(identity), actor_(actor), poll_(std::move(poll)) {
        if (!epoch_.valid() || !poll_ || (actor_ && *actor_ == 0) ||
            lifecycle_.set_rule(mx05_production_rule, mono_ms(Mx05Clock::now())).outcome != obs::accepted) {
            throw std::invalid_argument("mx05_startup");
        }
        view_.manager_epoch = epoch_;
        if (store) {
            store_.emplace(*store);
            if (!lifecycle_.restore(mx05_production_rule.id, store_->read())) {
                throw std::runtime_error("mx05_alarm_restore");
            }
            view_.active = lifecycle_.active(mx05_production_rule.id);
        }
        view_.running = true;
        worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
    }

    ~Impl() { stop(); }

    using Action = std::variant<Mx05Ack, bool>;

    Mx05CommandResult submit(Action action, Mx05Clock::time_point deadline) {
        auto admission = enqueue(std::move(action), actor_, deadline);
        if (auto* rejected = std::get_if<Mx05CommandResult>(&admission)) { return *rejected; }
        auto& result = std::get<std::future<Mx05CommandResult>>(admission);
        if (result.wait_until(deadline) == std::future_status::ready) { return result.get(); }
        return Mx05CommandResult::deadline_expired;
    }

    AckAdmission enqueue(Action action, std::optional<observability::AlarmActorId> actor, Mx05Clock::time_point deadline) {
        if (deadline <= Mx05Clock::now()) { return Mx05CommandResult::deadline_expired; }
        auto job = std::make_shared<Job>(Job{std::move(action), actor, deadline, {}});
        auto result = job->reply.get_future();
        {
            std::lock_guard lock{mutex_};
            if (stopping_) { return Mx05CommandResult::stopped; }
            if (jobs_.size() >= mx05_command_limit) { return Mx05CommandResult::busy; }
            jobs_.push_back(std::move(job));
            view_.queue_depth = jobs_.size();
            if (view_.queue_depth > view_.queue_peak) { view_.queue_peak = view_.queue_depth; }
        }
        wake_.notify_one();
        return result;
    }

    Mx05AlarmView view() const {
        std::lock_guard lock{mutex_};
        return view_;
    }

    void stop() {
        {
            std::lock_guard lock{mutex_};
            stopping_ = true;
        }
        worker_.request_stop();
        wake_.notify_one();
        if (worker_.joinable()) { worker_.join(); }
    }

private:
    struct Job {
        Action action;
        std::optional<observability::AlarmActorId> actor;
        Mx05Clock::time_point deadline;
        std::promise<Mx05CommandResult> reply;
    };

    void publish(const std::optional<observability::AlarmLifecycleEvent>& event) noexcept {
        std::lock_guard lock{mutex_};
        view_.reading = input_.reading();
        view_.active = lifecycle_.active(mx05_production_rule.id);
        if (!event) { return; }
        view_.last_event = event;
        switch (event->change) {
            case observability::AlarmChange::raised: increment(view_.raised); break;
            case observability::AlarmChange::acknowledged: increment(view_.acknowledged); break;
            case observability::AlarmChange::cleared: increment(view_.cleared); break;
            case observability::AlarmChange::rule_replaced:
            case observability::AlarmChange::rule_removed: break;
        }
    }

    bool persist(const observability::AlarmCheckpoint& before) {
        if (!store_) { return true; }
        const auto after = lifecycle_.checkpoint(mx05_production_rule.id);
        const auto result = store_->save(before, after);
        if (result == Mx05AlarmStore::Save::committed) { return true; }
        const bool restored = lifecycle_.restore(mx05_production_rule.id, before);
        storage_known_ = restored && result == Mx05AlarmStore::Save::unchanged;
        return false;
    }

    Mx05CommandResult execute(const Job& job, Mx05Clock::time_point now) {
        if (now >= job.deadline) { return Mx05CommandResult::deadline_expired; }
        if (!job.actor || *job.actor == 0) { return Mx05CommandResult::forbidden; }
        if (const auto* ack = std::get_if<Mx05Ack>(&job.action)) {
            if (ack->manager_epoch != epoch_) { return Mx05CommandResult::stale_manager; }
            const auto before = lifecycle_.checkpoint(mx05_production_rule.id);
            const auto result = lifecycle_.acknowledge(ack->rule, ack->occurrence, job.actor, mono_ms(now));
            if (result.outcome == obs::already_acknowledged) { return Mx05CommandResult::already_acknowledged; }
            if (result.outcome != obs::accepted) { return Mx05CommandResult::occurrence_not_active; }
            if (!persist(before)) { return Mx05CommandResult::storage_unavailable; }
            publish(result.event);
        } else {
            const bool enabled = std::get<bool>(job.action);
            (void)lifecycle_.set_maintenance(enabled, mono_ms(now));
            std::lock_guard lock{mutex_};
            view_.maintenance = enabled;
        }
        return Mx05CommandResult::accepted;
    }

    void run(std::stop_token stop) noexcept {
        try {
            auto poll_due = Mx05Clock::now();
            while (!stop.stop_requested()) {
                std::unique_lock lock{mutex_};
                wake_.wait_until(lock, poll_due, [&] { return stopping_ || !jobs_.empty(); });
                if (stopping_) { break; }
                // Poll at the configured cadence even if a client keeps the queue full.
                const auto now = Mx05Clock::now();
                if (now >= poll_due) {
                    lock.unlock();
                    const auto projection = poll_(now + poll_budget);
                    if (stop.stop_requested()) { break; }
                    const auto before = lifecycle_.checkpoint(mx05_production_rule.id);
                    auto event = input_.update(lifecycle_, projection, Mx05Clock::now());
                    if (event && !persist(before)) { event.reset(); }
                    if (!storage_known_) { break; }
                    publish(event);
                    poll_due = now + poll_interval;
                    lock.lock();
                    if (stopping_) { break; }
                }
                if (!jobs_.empty()) {
                    auto job = std::move(jobs_.front());
                    jobs_.pop_front();
                    view_.queue_depth = jobs_.size();
                    lock.unlock();
                    job->reply.set_value(execute(*job, Mx05Clock::now()));
                    if (!storage_known_) { break; }
                }
            }
        } catch (...) {
            // A failed adapter closes admission. Existing view is kept for the LAB observer.
        }
        std::lock_guard lock{mutex_};
        stopping_ = true;
        view_.running = false;
        view_.reading.reset();
        for (const auto& job : jobs_) { job->reply.set_value(Mx05CommandResult::stopped); }
        jobs_.clear();
        view_.queue_depth = 0;
    }

    const domain::RuntimeEpoch epoch_;
    const std::optional<observability::AlarmActorId> actor_;
    Poll poll_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_{};
    Mx05AlarmView view_;
    observability::AlarmLifecycle lifecycle_;
    Mx05TelemetryInput input_;
    std::optional<Mx05AlarmStore> store_;
    bool storage_known_{true};
    std::deque<std::shared_ptr<Job>> jobs_;
    std::jthread worker_;
};

Mx05AlarmService::Mx05AlarmService(domain::RuntimeEpoch epoch, std::optional<observability::AlarmActorId> actor, Poll poll,
    std::optional<std::filesystem::path> store)
    : impl_(std::make_unique<Impl>(epoch, actor, std::move(poll), store)) {}
Mx05AlarmService::~Mx05AlarmService() = default;
Mx05AlarmView Mx05AlarmService::view() const { return impl_->view(); }
Mx05CommandResult Mx05AlarmService::acknowledge(Mx05Ack ack, Mx05Clock::time_point deadline) {
    return impl_->submit(ack, deadline);
}
Mx05AlarmService::AckAdmission Mx05AlarmService::queue_ack(Mx05Ack ack, observability::AlarmActorId actor,
    Mx05Clock::time_point deadline) {
    return impl_->enqueue(ack, actor, deadline);
}
Mx05CommandResult Mx05AlarmService::set_maintenance(bool enabled, Mx05Clock::time_point deadline) {
    return impl_->submit(enabled, deadline);
}
void Mx05AlarmService::stop() { impl_->stop(); }

}  // namespace sbk::edge::manager
