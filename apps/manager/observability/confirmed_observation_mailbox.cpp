#include <sbk_edge/manager/confirmed_observation_mailbox.hpp>

#include <limits>
#include <utility>

namespace sbk::edge::manager {

MailboxOffer ConfirmedObservationMailbox::try_offer(const ConfirmedObservation& observation) {
    std::lock_guard lock{mutex_};
    if (closed_ || pending_) {
        if (dropped_ != std::numeric_limits<std::uint64_t>::max()) { ++dropped_; }
        return closed_ ? MailboxOffer::closed : MailboxOffer::full;
    }
    pending_ = observation;
    changed_.notify_one();
    return MailboxOffer::queued;
}

bool ConfirmedObservationMailbox::take_locked(std::optional<ConfirmedObservation>& observation) {
    observation.reset();
    if (!pending_) { return false; }
    observation = std::move(pending_);
    pending_.reset();
    return true;
}

bool ConfirmedObservationMailbox::try_take(std::optional<ConfirmedObservation>& observation) {
    std::lock_guard lock{mutex_};
    return take_locked(observation);
}

bool ConfirmedObservationMailbox::wait_until(std::chrono::steady_clock::time_point deadline,
                                             std::optional<ConfirmedObservation>& observation) {
    std::unique_lock lock{mutex_};
    changed_.wait_until(lock, deadline, [this] { return pending_.has_value() || closed_; });
    return take_locked(observation);
}

void ConfirmedObservationMailbox::close() {
    {
        std::lock_guard lock{mutex_};
        closed_ = true;
    }
    changed_.notify_all();
}

std::uint64_t ConfirmedObservationMailbox::dropped_events() const {
    std::lock_guard lock{mutex_};
    return dropped_;
}

bool ConfirmedObservationMailbox::has_pending() const {
    std::lock_guard lock{mutex_};
    return pending_.has_value();
}

}  // namespace sbk::edge::manager
