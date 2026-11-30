#include <sbk_edge/transport/transaction_scheduler.hpp>

#include <algorithm>
#include <condition_variable>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sbk::edge::transport {
namespace {
using namespace std::chrono_literals;
using TimePoint = platform::MonotonicClock::TimePoint;
using EndpointStates = std::map<std::string, bool, std::less<>>;

struct Job {
    EndpointStates::iterator endpoint;
    TimePoint deadline;
    std::stop_token cancellation;
    TransactionScheduler::Work work;
    std::promise<Completion> completion;

    std::optional<Completion> interruption(TimePoint now) const noexcept {
        if (cancellation.stop_requested()) { return Completion::cancelled; }
        if (now >= deadline) { return Completion::expired; }
        return std::nullopt;
    }

    void finish(Completion result) {
        work = {};
        completion.set_value(result);
    }
};

Completion run_job(Job& job, const platform::MonotonicClock& clock, std::stop_token worker) try {
    std::stop_source cancel;
    const auto forward = [&cancel] { cancel.request_stop(); };
    const std::stop_callback on_worker_stop(worker, forward);
    const std::stop_callback on_caller_stop(job.cancellation, forward);
    const platform::ResourceOperation operation{clock, job.deadline, cancel.get_token()};
    if (operation.cancellation.stop_requested()) { return Completion::cancelled; }
    if (clock.now() >= job.deadline) { return Completion::expired; }
    job.work(operation);
    if (operation.cancellation.stop_requested()) { return Completion::cancelled; }
    return clock.now() >= job.deadline ? Completion::expired : Completion::completed;
} catch (...) { return Completion::failed; }
}  // namespace

struct TransactionScheduler::Impl {
    Impl(const platform::MonotonicClock& source, std::span<const std::string_view> ids, SchedulerPolicy limits)
        : clock(source), policy(limits) {
        if (policy.workers == 0 || policy.workers > ids.size() || policy.max_waiting == 0 ||
            policy.time_limit <= 0ms || policy.time_limit > 1min) {
            throw std::invalid_argument("invalid transaction scheduler budget");
        }
        for (const auto id : ids) {
            if (id.empty() || !endpoints.try_emplace(std::string(id), false).second) {
                throw std::invalid_argument("invalid or duplicate scheduler endpoint ID");
            }
        }
        workers.reserve(policy.workers);
        for (std::size_t index = 0; index < policy.workers; ++index) {
            workers.emplace_back([this](std::stop_token stop) { run(stop); });
        }
    }

    ~Impl() { shutdown(); }

    Submission submit(std::string_view id, const platform::ResourceOperation& request, Work work) {
        if (&clock != &request.clock || request.deadline == TimePoint::max() || !work) { return {Admission::invalid_request, {}}; }
        if (request.cancellation.stop_requested()) { return {Admission::cancelled, {}}; }
        const auto now = clock.now();
        if (now >= request.deadline) { return {Admission::expired, {}}; }
        const auto cap = std::min(now, TimePoint::max() - policy.time_limit) + policy.time_limit;
        Job job{endpoints.find(id), std::min(request.deadline, cap), request.cancellation, std::move(work), {}};
        if (job.endpoint == endpoints.end()) { return {Admission::unknown_endpoint, {}}; }
        auto result = job.completion.get_future();
        {
            const std::lock_guard lock(state);
            if (closed) { return {Admission::stopped, {}}; }
            if (queue.size() >= policy.max_waiting) { return {Admission::busy, {}}; }
            queue.push_back(std::move(job));
            waiting_peak = std::max(waiting_peak, queue.size());
        }
        ready.notify_all();
        return {Admission::accepted, std::move(result)};
    }

    void shutdown() {
        const std::lock_guard lifecycle(shutdown_mutex);
        std::list<Job> retired;
        {
            const std::lock_guard lock(state);
            closed = true;
            retired.splice(retired.end(), queue);
        }
        for (auto& worker : workers) { worker.request_stop(); }
        ready.notify_all();
        for (auto& job : retired) { job.finish(Completion::cancelled); }
        workers.clear();
    }

    [[nodiscard]] std::size_t waiting_high_watermark() {
        const std::lock_guard lock(state);
        return waiting_peak;
    }

    void run(std::stop_token stop) {
        std::list<Job> dispatched;
        while (!stop.stop_requested()) {
            std::optional<Completion> discarded;
            {
                std::unique_lock lock(state);
                auto selected = queue.end();
                ready.wait(lock, stop, [&] {
                    const auto now = clock.now();
                    selected = std::ranges::find_if(queue, [&](const Job& job) {
                        return !job.endpoint->second || job.interruption(now).has_value();
                    });
                    return closed || selected != queue.end();
                });
                if (closed || stop.stop_requested()) { return; }
                discarded = selected->interruption(clock.now());
                if (!discarded) { selected->endpoint->second = true; }
                dispatched.splice(dispatched.end(), queue, selected);
            }

            auto& job = dispatched.front();
            if (discarded) { job.finish(*discarded); }
            else {
                const auto result = run_job(job, clock, stop);
                {
                    const std::lock_guard lock(state);
                    job.endpoint->second = false;
                }
                ready.notify_all();
                job.finish(result);
            }
            dispatched.pop_front();
        }
    }

    const platform::MonotonicClock& clock;
    const SchedulerPolicy policy;
    EndpointStates endpoints;
    std::list<Job> queue;
    std::mutex state, shutdown_mutex;
    std::condition_variable_any ready;
    bool closed{};
    std::size_t waiting_peak{};
    std::vector<std::jthread> workers;
};

TransactionScheduler::TransactionScheduler(const platform::MonotonicClock& clock, std::span<const std::string_view> ids,
    SchedulerPolicy policy) : impl_(std::make_unique<Impl>(clock, ids, policy)) {}
TransactionScheduler::~TransactionScheduler() = default;

Submission TransactionScheduler::submit(std::string_view endpoint, const platform::ResourceOperation& operation, Work work) {
    return impl_->submit(endpoint, operation, std::move(work));
}

std::size_t TransactionScheduler::waiting_high_watermark() const { return impl_->waiting_high_watermark(); }

void TransactionScheduler::shutdown() { impl_->shutdown(); }

}  // namespace sbk::edge::transport
