#pragma once

#include <sbk_edge/northbound/evn_telemetry.hpp>

#include <atomic>
#include <memory>

namespace sbk::edge::runtime {

// Runtime's single writer publishes one immutable projection. IPC readers borrow
// a reference while encoding; publishing never requires a socket or state lock.
class EvnTelemetrySlot final {
public:
    [[nodiscard]] bool publish(northbound::EvnProjection sample) {
        const auto previous = current_.load();
        if (previous && !northbound::newer_evn_capture(sample.capture, previous->capture)) { return false; }
        current_.store(std::make_shared<const northbound::EvnProjection>(std::move(sample)));
        return true;
    }
    [[nodiscard]] std::shared_ptr<const northbound::EvnProjection> read() const noexcept { return current_.load(); }
    void clear() noexcept { current_.store(nullptr); }
private:
    std::atomic<std::shared_ptr<const northbound::EvnProjection>> current_;
};

}  // namespace sbk::edge::runtime
