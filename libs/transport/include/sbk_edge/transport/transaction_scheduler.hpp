#pragma once

#include <sbk_edge/platform/resource_resolver.hpp>

#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <span>
#include <string_view>

namespace sbk::edge::transport {

struct SchedulerPolicy {
    std::size_t workers;
    std::size_t max_waiting;
    std::chrono::milliseconds time_limit;
};

enum class Admission { accepted, expired, cancelled, invalid_request, unknown_endpoint, busy, stopped };
enum class Completion { completed, expired, cancelled, failed };

struct Submission {
    Admission admission;
    std::future<Completion> completion; // Present only for accepted submissions.
};

// The clock and any references captured by Work outlive their use. The caller
// waits for completion before consuming data written by accepted Work.
class TransactionScheduler final {
public:
    using Work = std::function<void(const platform::ResourceOperation&)>;

    TransactionScheduler(const platform::MonotonicClock&, std::span<const std::string_view> endpoint_ids, SchedulerPolicy);
    ~TransactionScheduler();
    TransactionScheduler(const TransactionScheduler&) = delete;
    TransactionScheduler& operator=(const TransactionScheduler&) = delete;

    [[nodiscard]] Submission submit(std::string_view endpoint, const platform::ResourceOperation&, Work);
    [[nodiscard]] std::size_t waiting_high_watermark() const;

    // Call from the owner thread. Work must cooperate with its operation and
    // leave shutdown and scheduler destruction to the owner.
    void shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::transport
