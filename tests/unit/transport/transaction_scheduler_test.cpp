#include <sbk_edge/transport/transaction_scheduler.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::transport;
using namespace std::chrono_literals;
constexpr std::array endpoint_ids{std::string_view{"first"}, std::string_view{"second"}};

void require(bool condition, const char* message) {
    if (!condition) { throw std::runtime_error(message); }
}

void expect(Submission& result, Completion outcome) {
    require(result.admission == Admission::accepted && result.completion.valid(), "job was not accepted");
    require(result.completion.wait_for(2s) == std::future_status::ready, "missing job completion");
    require(result.completion.get() == outcome, "unexpected job completion");
}

class Gate {
public:
    void wait(const platform::ResourceOperation& operation) {
        started.set_value();
        std::unique_lock lock(mutex);
        wake.wait_until(lock, operation.cancellation, operation.deadline, [this] { return open; });
    }

    void wait_started() {
        require(started.get_future().wait_for(2s) == std::future_status::ready, "worker did not reach gate");
    }

    void release() {
        {
            const std::lock_guard lock(mutex);
            open = true;
        }
        wake.notify_all();
    }

private:
    std::promise<void> started;
    std::mutex mutex;
    std::condition_variable_any wake;
    bool open{};
};

void verify_parallelism() {
    platform::SteadyClock clock;
    Gate gate;
    std::atomic<unsigned> wrong_runs{};
    TransactionScheduler scheduler(clock, endpoint_ids, {2, 3, 4s});
    const platform::ResourceOperation request{clock, clock.now() + 8s};
    const auto forbidden = [&](const platform::ResourceOperation&) { ++wrong_runs; };
    auto held = scheduler.submit("first", request, [&](const auto& operation) { gate.wait(operation); });
    gate.wait_started();
    const auto expiry = clock.now() + 100ms;
    auto queued_expired = scheduler.submit("first", {clock, expiry}, forbidden);
    std::stop_source caller;
    auto queued_cancelled = scheduler.submit("first", {clock, request.deadline, caller.get_token()}, forbidden);
    caller.request_stop();
    auto independent = scheduler.submit("second", request, [&](const auto& operation) {
        require(operation.deadline < request.deadline, "operation limit was not applied");
    });
    expect(independent, Completion::completed);
    auto fails = scheduler.submit("second", request, [](const auto&) { throw std::runtime_error("test failure"); });
    expect(fails, Completion::failed);
    auto reuses_worker = scheduler.submit("second", request, [](const auto&) {});
    expect(reuses_worker, Completion::completed);
    require(held.completion.wait_for(0s) != std::future_status::ready, "independent job waited for first endpoint");
    std::this_thread::sleep_until(expiry);
    gate.release();
    expect(held, Completion::completed);
    expect(queued_expired, Completion::expired);
    expect(queued_cancelled, Completion::cancelled);
    require(wrong_runs == 0, "cancelled or expired queue entry ran");
}

void verify_limits_and_shutdown() {
    platform::SteadyClock clock;
    Gate gate;
    std::atomic<unsigned> wrong_runs{};
    TransactionScheduler scheduler(clock, endpoint_ids, {1, 2, 4s});
    const platform::ResourceOperation request{clock, clock.now() + 8s};
    const auto forbidden = [&](const platform::ResourceOperation&) { ++wrong_runs; };
    require(scheduler.submit("missing", request, forbidden).admission == Admission::unknown_endpoint,
        "unknown endpoint was accepted");
    require(scheduler.submit("first", {clock, clock.now()}, forbidden).admission == Admission::expired,
        "expired operation was accepted");
    auto active = scheduler.submit("first", request, [&](const auto& operation) { gate.wait(operation); });
    gate.wait_started();
    auto first = scheduler.submit("first", request, forbidden);
    auto second = scheduler.submit("second", request, forbidden);
    const auto overflow = scheduler.submit("second", request, forbidden);
    require(overflow.admission == Admission::busy && !overflow.completion.valid(), "waiting capacity exceeded");
    require(scheduler.waiting_high_watermark() == 2, "scheduler missed waiting high watermark");
    scheduler.shutdown();
    expect(active, Completion::cancelled);
    expect(first, Completion::cancelled);
    expect(second, Completion::cancelled);
    require(scheduler.submit("first", request, forbidden).admission == Admission::stopped && wrong_runs == 0,
        "shutdown accepted work");
    scheduler.shutdown();
}
}  // namespace

int main() {
    try {
        verify_parallelism();
        verify_limits_and_shutdown();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
