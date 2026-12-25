#include <sbk_edge/platform/resource_worker.hpp>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::platform {
namespace {
using namespace domain;

void increment(std::uint64_t& value, std::size_t amount = 1) noexcept {
    const auto available = std::numeric_limits<std::uint64_t>::max() - value;
    value += std::min(available, static_cast<std::uint64_t>(amount));
}

class ThreadResourceWorker final : public ResourceWorker {
public:
    ThreadResourceWorker(std::unique_ptr<ResourceOwner> owner, std::shared_ptr<const ResourceProbe> probe,
                         WorkerPolicy policy, std::stop_token parent)
        : owner_(std::move(owner)), probe_(std::move(probe)), policy_(policy) {
        if (!owner_ || !probe_ || policy_.queue_capacity == 0 || policy_.queue_capacity > 64 ||
            policy_.interval < std::chrono::milliseconds(1) || policy_.interval > std::chrono::seconds(1) ||
            policy_.probe_timeout < std::chrono::milliseconds(1) || policy_.probe_timeout > std::chrono::seconds(2)) {
            throw std::invalid_argument("Invalid worker policy or dependencies.");
        }
        observed_.status.key = owner_->binding().key;
        observed_.status.simulated_link = owner_->binding().simulated_link;
        observed_.status.observed_at = clock_.now();
        parent_callback_.emplace(parent, ForwardStop{this});
    }
    ~ThreadResourceWorker() override {
        parent_callback_.reset();
        request_stop();
        join();
    }

    bool start() override {
        std::lock_guard lifecycle(lifecycle_mutex_);
        {
            std::lock_guard lock(mutex_);
            if (observed_.started || observed_.finished) { return false; }
            observed_.status.health = ResourceHealth::starting;
        }
        if (stop_.stop_requested()) { finish(); return false; }
        try {
            thread_ = std::jthread([this] { run(); });
            std::lock_guard lock(mutex_);
            observed_.started = true;
            return true;
        } catch (...) {
            {
                std::lock_guard lock(mutex_);
                observed_.status.health = ResourceHealth::failed;
                observed_.status.reason = ResourceErrorCode::resource_initialization_failed;
            }
            finish();
            return false;
        }
    }
    ProbeEnqueueResult enqueue_probe(MonotonicTime deadline) override {
        const auto now = clock_.now();
        if (deadline == MonotonicTime::max() || deadline <= now) { return ProbeEnqueueResult::expired; }
        {
            std::lock_guard lock(mutex_);
            if (stop_.stop_requested() || !observed_.started || observed_.finished) { return ProbeEnqueueResult::stopped; }
            if (queue_.size() >= policy_.queue_capacity) { return ProbeEnqueueResult::full; }
            queue_.push_back(deadline);
            observed_.queued = queue_.size();
        }
        wake_.notify_all();
        return ProbeEnqueueResult::accepted;
    }
    WorkerObservation observation() const override {
        std::lock_guard lock(mutex_);
        return observed_;
    }
    void request_stop() noexcept override {
        stop_.request_stop();
        wake_.notify_all();
    }
    bool wait_stopped(MonotonicTime deadline) override {
        std::unique_lock lock(mutex_);
        return wake_.wait_until(lock, deadline, [this] { return observed_.finished; });
    }
    void join() override {
        std::lock_guard lifecycle(lifecycle_mutex_);
        if (thread_.joinable()) { thread_.join(); }
        else {
            bool finished;
            { std::lock_guard lock(mutex_); finished = observed_.finished; }
            if (!finished) { finish(); }
        }
    }
private:
    struct ForwardStop {
        ThreadResourceWorker* worker;
        void operator()() const noexcept { worker->request_stop(); }
    };
    void finish() noexcept {
        owner_->release();
        {
            std::lock_guard lock(mutex_);
            increment(observed_.discarded, queue_.size());
            queue_.clear();
            observed_.queued = 0;
            observed_.finished = true;
            observed_.status.health = ResourceHealth::stopped;
            observed_.status.ethernet.reset();
            observed_.status.observed_at = clock_.now();
        }
        wake_.notify_all();
    }
    void run() noexcept {
        auto next = clock_.now();
        try {
            while (!stop_.stop_requested()) {
                MonotonicTime deadline;
                {
                    std::unique_lock lock(mutex_);
                    wake_.wait_until(lock, stop_.get_token(), next, [this] { return !queue_.empty(); });
                    if (stop_.stop_requested()) { break; }
                    const auto now = clock_.now();
                    while (!queue_.empty() && queue_.front() <= now) {
                        queue_.pop_front();
                        increment(observed_.discarded);
                    }
                    observed_.queued = queue_.size();
                    if (!queue_.empty()) {
                        deadline = std::min(queue_.front(), now + policy_.probe_timeout);
                        queue_.pop_front();
                        observed_.queued = queue_.size();
                    } else {
                        if (now < next) { continue; }
                        deadline = now + policy_.probe_timeout;
                    }
                }
                const ResourceOperation operation{clock_, deadline, stop_.get_token()};
                const auto result = probe_->probe(*owner_, operation);
                const auto completed = clock_.now();
                auto reason = operation.interruption();
                if (reason == ResourceErrorCode::resource_operation_cancelled) {
                    // Cancellation must not erase a genuine result already
                    // returned by the adapter. Pure cancellation/success does
                    // not publish another progress tick during shutdown.
                    reason = result.error;
                    if (!reason && result.availability == Availability::unavailable) {
                        reason = ResourceErrorCode::resource_unavailable;
                    }
                    if (!reason || reason == ResourceErrorCode::resource_operation_cancelled) { break; }
                } else if (!reason) { reason = result.error; }
                if (!reason && result.availability != Availability::available) {
                    reason = ResourceErrorCode::resource_unavailable;
                }
                {
                    std::lock_guard lock(mutex_);
                    observed_.status.observed_at = completed;
                    observed_.status.last_progress_at = completed;
                    observed_.status.availability = reason ? result.availability : Availability::available;
                    if (observed_.status.availability == Availability::not_applicable) {
                        observed_.status.availability = Availability::unknown;
                    }
                    observed_.status.health = reason ? ResourceHealth::failed : ResourceHealth::healthy;
                    observed_.status.reason = reason;
                    observed_.status.simulated_link = result.simulated_link;
                    observed_.status.ethernet = reason ? std::nullopt : result.ethernet;
                    increment(observed_.completed);
                }
                wake_.notify_all();
                if (reason) { break; }
                next = completed + policy_.interval;
            }
        } catch (...) {
            std::lock_guard lock(mutex_);
            observed_.status.health = ResourceHealth::failed;
            observed_.status.reason = ResourceErrorCode::resource_unavailable;
            observed_.status.ethernet.reset();
            observed_.status.observed_at = clock_.now();
        }
        finish();
    }

    std::unique_ptr<ResourceOwner> owner_;
    const std::shared_ptr<const ResourceProbe> probe_;
    const WorkerPolicy policy_;
    SteadyClock clock_;
    std::stop_source stop_;
    mutable std::mutex mutex_;
    std::mutex lifecycle_mutex_;
    std::condition_variable_any wake_;
    std::deque<MonotonicTime> queue_;
    WorkerObservation observed_;
    std::optional<std::stop_callback<ForwardStop>> parent_callback_;
    std::jthread thread_;
};
}  // namespace

std::unique_ptr<ResourceWorker> ThreadResourceWorkerFactory::create(std::unique_ptr<ResourceOwner> owner,
    std::shared_ptr<const ResourceProbe> probe, WorkerPolicy policy, std::stop_token parent_stop) const {
    return std::make_unique<ThreadResourceWorker>(std::move(owner), std::move(probe), policy, parent_stop);
}

}  // namespace sbk::edge::platform
