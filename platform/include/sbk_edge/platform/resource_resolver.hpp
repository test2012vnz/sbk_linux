#pragma once

#include <sbk_edge/domain/hardware.hpp>
#include <sbk_edge/domain/resource_resolution.hpp>

#include <chrono>
#include <optional>
#include <stop_token>

namespace sbk::edge::platform {

class MonotonicClock {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    virtual ~MonotonicClock() = default;
    [[nodiscard]] virtual TimePoint now() const noexcept = 0;
};

class SteadyClock final : public MonotonicClock {
public:
    [[nodiscard]] TimePoint now() const noexcept override { return std::chrono::steady_clock::now(); }
};

// Synchronous calls borrow the clock. The caller keeps it alive through the call.
// Deadlines must be finite and use this same monotonic clock; no automatic retries.
struct ResourceOperation {
    const MonotonicClock& clock;
    MonotonicClock::TimePoint deadline;
    std::stop_token cancellation{};

    [[nodiscard]] std::optional<domain::ResourceErrorCode> interruption() const noexcept {
        if (cancellation.stop_requested()) { return domain::ResourceErrorCode::resource_operation_cancelled; }
        if (deadline == MonotonicClock::TimePoint::max()) {
            return domain::ResourceErrorCode::resolution_contract_violation;
        }
        const auto observed = clock.now();
        if (cancellation.stop_requested()) { return domain::ResourceErrorCode::resource_operation_cancelled; }
        if (observed >= deadline) { return domain::ResourceErrorCode::resource_deadline_exceeded; }
        return std::nullopt;
    }
};

class ResourceResolver {
public:
    virtual ~ResourceResolver() = default;
    [[nodiscard]] virtual domain::ResolutionReport resolve(
        const domain::HardwareInventory& inventory, const ResourceOperation& operation) const = 0;
};

}  // namespace sbk::edge::platform
