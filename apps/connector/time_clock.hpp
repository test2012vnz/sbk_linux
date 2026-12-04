#pragma once
#include <sbk_edge/ipc/time.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <atomic>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace sbk::edge::connector {
// One continuity anchor outlives all replaceable IPC/archive sessions. Missing
// or overwide samples do not erase its baseline; identity/suspend faults latch.
class TimeClock final : public platform::linux::HostClockSource {
public:
    explicit TimeClock(std::shared_ptr<const platform::linux::HostClockSource> source) : source_(std::move(source)) {
        if (!source_) { throw std::invalid_argument("time_clock_source"); }
    }
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        if (failure() != ipc::ClockFailure::none) { return {}; }
        const auto next = source_->sample();
        if (!next) { return {}; }
        std::lock_guard lock(mutex_);
        if (failure() != ipc::ClockFailure::none) { return {}; }
        if (next->boot == ipc::Uuid{} || !next->namespace_inode ||
            (identity_ && (next->boot != identity_->boot || next->namespace_device != identity_->namespace_device ||
                next->namespace_inode != identity_->namespace_inode))) {
            failure_.store(ipc::ClockFailure::identity); return {};
        }
        // Let each transport apply its existing three-attempt transient policy.
        if (next->monotonic_before_ns >= 0 && next->monotonic_after_ns >= next->monotonic_before_ns &&
            next->monotonic_after_ns - next->monotonic_before_ns > ipc::limits::bracket_ns) { return next; }
        if (const auto error = guard_.observe({next->monotonic_before_ns, next->boottime_ns, next->monotonic_after_ns})) {
            failure_.store(*error == ipc::CodecError::clock_discontinuity ? ipc::ClockFailure::discontinuity : ipc::ClockFailure::invalid_sample);
            return {};
        }
        if (!identity_) { identity_ = *next; }
        return next;
    }
    ipc::ClockFailure failure() const noexcept { return failure_.load(); }
private:
    const std::shared_ptr<const platform::linux::HostClockSource> source_;
    mutable std::mutex mutex_;
    mutable ipc::ClockGuard guard_;
    mutable std::optional<platform::linux::HostClockSample> identity_;
    mutable std::atomic<ipc::ClockFailure> failure_{ipc::ClockFailure::none};
};
}
