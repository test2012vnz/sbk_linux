#pragma once

#include <sbk_edge/manager/confirmed_event_projection.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>

namespace sbk::edge::manager {

enum class MailboxOffer { queued, full, closed };

// One-slot handoff between ConfigOwner completion and a Manager-owned worker.
// No callback, journal access or other I/O runs while its mutex is held.
class ConfirmedObservationMailbox final {
public:
    ConfirmedObservationMailbox() = default;
    ConfirmedObservationMailbox(const ConfirmedObservationMailbox&) = delete;
    ConfirmedObservationMailbox& operator=(const ConfirmedObservationMailbox&) = delete;

    [[nodiscard]] MailboxOffer try_offer(const ConfirmedObservation& observation);
    [[nodiscard]] bool try_take(std::optional<ConfirmedObservation>& observation);
    [[nodiscard]] bool wait_until(std::chrono::steady_clock::time_point deadline,
                                  std::optional<ConfirmedObservation>& observation);
    void close();
    [[nodiscard]] std::uint64_t dropped_events() const;
    [[nodiscard]] bool has_pending() const;

private:
    [[nodiscard]] bool take_locked(std::optional<ConfirmedObservation>& observation);

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<ConfirmedObservation> pending_;
    std::uint64_t dropped_{};
    bool closed_{};
};

}  // namespace sbk::edge::manager
