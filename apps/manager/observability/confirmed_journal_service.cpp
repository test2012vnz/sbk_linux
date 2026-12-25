#include <sbk_edge/manager/confirmed_journal_service.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <limits.h>
#include <limits>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::manager {
namespace {

constexpr auto retry_delay = std::chrono::milliseconds{25};
constexpr auto alarm_poll_delay = std::chrono::milliseconds{50};

std::int64_t monotonic_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right) noexcept {
    return std::numeric_limits<std::uint64_t>::max() - left < right
        ? std::numeric_limits<std::uint64_t>::max() : left + right;
}

observability::JournalError inspect_private_directory(const std::filesystem::path& directory,
                                                       observability::JournalOpenMode& mode) {
    if (!directory.is_absolute() || directory != directory.lexically_normal()) {
        return observability::JournalError::invalid;
    }
    char resolved[PATH_MAX]{};
    if (directory.native().size() >= sizeof(resolved) || !::realpath(directory.c_str(), resolved)) {
        return observability::JournalError::io;
    }
    if (directory.native() != resolved) { return observability::JournalError::invalid; }
    struct stat parent{};
    if (::lstat(directory.c_str(), &parent) != 0) { return observability::JournalError::io; }
    if (!S_ISDIR(parent.st_mode) || parent.st_uid != ::geteuid() || (parent.st_mode & 0777) != 0700) {
        return observability::JournalError::invalid;
    }
    const auto db = directory / "events.db";
    struct stat file{};
    if (::lstat(db.c_str(), &file) == 0) {
        if (!S_ISREG(file.st_mode) || file.st_uid != ::geteuid() || (file.st_mode & 0777) != 0600) {
            return observability::JournalError::invalid;
        }
        mode = observability::JournalOpenMode::open_existing;
        return observability::JournalError::none;
    }
    if (errno != ENOENT) { return observability::JournalError::io; }
    mode = observability::JournalOpenMode::create_new;
    return observability::JournalError::none;
}

}  // namespace

ConfirmedJournalService::~ConfirmedJournalService() { (void)stop(std::chrono::milliseconds{0}); }

bool ConfirmedJournalService::start(std::filesystem::path private_directory,
                                    observability::JournalLimits limits) {
    std::lock_guard lock{mutex_};
    if (status_.state != JournalServiceState::created || !private_directory.is_absolute()) { return false; }
    status_.state = JournalServiceState::starting;
    try {
        worker_ = std::thread{[this, directory = std::move(private_directory), limits]() mutable {
            run(std::move(directory), limits);
        }};
    } catch (...) {
        status_.state = JournalServiceState::failed;
        status_.error = observability::JournalError::capacity;
        mailbox_.close();
        changed_.notify_all();
        return false;
    }
    return true;
}

MailboxOffer ConfirmedJournalService::try_offer(const ConfirmedObservation& observation) {
    {
        std::lock_guard lock{mutex_};
        if (status_.state != JournalServiceState::starting && status_.state != JournalServiceState::running) {
            return MailboxOffer::closed;
        }
    }
    return mailbox_.try_offer(observation);
}

MailboxOffer ConfirmedJournalService::try_offer_alarm(const ConfigApplyAlarmSample& sample) {
    {
        std::lock_guard lock{mutex_};
        if (status_.state != JournalServiceState::starting && status_.state != JournalServiceState::running) {
            return MailboxOffer::closed;
        }
    }
    return alarm_mailbox_.try_offer(sample);
}

void ConfirmedJournalService::observe_at(const OwnerResult& result,
                                        std::optional<std::int64_t> trusted_utc_ms) noexcept {
    if (result.action != OwnerAction::confirm || result.outcome != OwnerOutcome::saved) { return; }
    try {
        std::optional<ConfirmedObservation> observation;
        if (ConfirmedObservation::capture(result, trusted_utc_ms, observation) == ConfirmationCapture::observed) {
            (void)try_offer(*observation);
        }
    } catch (...) {
        // Projection failure never changes the POSIX config outcome.
    }
}

JournalServiceStatus ConfirmedJournalService::status() const {
    JournalServiceStatus snapshot;
    {
        std::lock_guard lock{mutex_};
        snapshot = status_;
    }
    const auto confirmation_dropped = mailbox_.dropped_events();
    const auto alarm_dropped = alarm_mailbox_.dropped_events();
    snapshot.dropped = saturating_add(confirmation_dropped, alarm_dropped);
    snapshot.pending = snapshot.pending || mailbox_.has_pending() || alarm_mailbox_.has_pending();
    return snapshot;
}

JournalServiceState ConfirmedJournalService::wait_ready(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock{mutex_};
    changed_.wait_until(lock, deadline, [this] {
        return status_.state != JournalServiceState::created && status_.state != JournalServiceState::starting;
    });
    return status_.state;
}

JournalServiceStatus ConfirmedJournalService::stop(std::chrono::milliseconds drain_budget) {
    {
        std::lock_guard lock{mutex_};
        if (status_.state == JournalServiceState::created) { status_.state = JournalServiceState::stopped; }
        else if (status_.state == JournalServiceState::starting || status_.state == JournalServiceState::running) {
            status_.state = JournalServiceState::stopping;
        }
        stop_requested_ = true;
        stop_deadline_ = std::chrono::steady_clock::now() + std::max(drain_budget, std::chrono::milliseconds{0});
    }
    mailbox_.close();
    alarm_mailbox_.close();
    if (worker_.joinable()) { worker_.join(); }
    return status();
}

void ConfirmedJournalService::fail(observability::JournalError error) noexcept {
    {
        std::lock_guard lock{mutex_};
        status_.state = JournalServiceState::failed;
        status_.error = error;
    }
    mailbox_.close();
    alarm_mailbox_.close();
    changed_.notify_all();
}

void ConfirmedJournalService::run(std::filesystem::path directory, observability::JournalLimits limits) noexcept {
    try {
        observability::JournalOpenMode mode{};
        auto error = inspect_private_directory(directory, mode);
        if (error != observability::JournalError::none) { fail(error); return; }
        observability::EventJournal journal;
        error = journal.open(directory / "events.db", mode, limits);
        if (error != observability::JournalError::none) { fail(error); return; }
        EventJournalWriter writer{journal};
        ConfirmedEventProjection projection;
        observability::AlarmFilter alarm_filter;
        std::optional<storage::ConfigVersion> alarm_version;
        std::uint64_t alarm_coalesced_base{};
        bool alarm_pending{};
        {
            std::lock_guard lock{mutex_};
            if (!stop_requested_) { status_.state = JournalServiceState::running; }
        }
        changed_.notify_all();

        for (;;) {
            bool stopping{};
            std::chrono::steady_clock::time_point deadline;
            {
                std::lock_guard lock{mutex_};
                stopping = stop_requested_;
                deadline = stop_deadline_;
            }
            if (stopping && std::chrono::steady_clock::now() >= deadline) { break; }
            std::optional<ConfigApplyAlarmSample> alarm_sample;
            if (alarm_mailbox_.try_take(alarm_sample)) {
                if (alarm_sample->version && (!alarm_version || *alarm_version != *alarm_sample->version)) {
                    alarm_coalesced_base = saturating_add(alarm_coalesced_base,
                        alarm_filter.coalesced_transitions());
                    alarm_filter = observability::AlarmFilter{};
                    alarm_version = alarm_sample->version;
                }
                if (alarm_filter.observe(alarm_sample->observation) != observability::AlarmError::none) {
                    fail(observability::JournalError::invalid);
                    break;
                }
            }
            if (!projection.has_pending()) {
                std::optional<ConfirmedObservation> item;
                if (mailbox_.try_take(item)) {
                    if (projection.offer(*item) != ProjectionOffer::queued) {
                        fail(observability::JournalError::invalid);
                        break;
                    }
                    alarm_pending = false;
                } else {
                    std::optional<observability::AlarmTransition> transition;
                    if (alarm_filter.drain(monotonic_ms(), transition) != observability::AlarmError::none) {
                        fail(observability::JournalError::invalid);
                        break;
                    }
                    if (transition) {
                        if (projection.offer_alarm(*transition) != ProjectionOffer::queued) {
                            fail(observability::JournalError::invalid);
                            break;
                        }
                        alarm_pending = true;
                    }
                }
            }
            if (!projection.has_pending()) {
                {
                    std::lock_guard lock{mutex_};
                    status_.pending = alarm_filter.has_pending();
                    status_.alarm_coalesced = saturating_add(alarm_coalesced_base,
                        alarm_filter.coalesced_transitions());
                }
                if (stopping && !mailbox_.has_pending() && !alarm_mailbox_.has_pending() &&
                    !alarm_filter.has_pending()) { break; }
                std::optional<ConfirmedObservation> item;
                const auto wait_deadline = std::min(stopping ? deadline : std::chrono::steady_clock::time_point::max(),
                    std::chrono::steady_clock::now() + alarm_poll_delay);
                if (stopping) { std::this_thread::sleep_until(wait_deadline); }
                else if (mailbox_.wait_until(wait_deadline, item)) {
                    if (projection.offer(*item) != ProjectionOffer::queued) {
                        fail(observability::JournalError::invalid);
                        break;
                    }
                    alarm_pending = false;
                }
                continue;
            }
            const auto result = projection.flush_once(writer);
            {
                std::lock_guard lock{mutex_};
                if (result.outcome == ProjectionFlush::written) {
                    ++status_.written;
                    if (alarm_pending) { ++status_.alarms_written; }
                }
                if (result.outcome == ProjectionFlush::deferred) { ++status_.deferred; }
                status_.pending = projection.has_pending() || alarm_filter.has_pending();
                status_.alarm_coalesced = saturating_add(alarm_coalesced_base,
                    alarm_filter.coalesced_transitions());
            }
            if (result.outcome == ProjectionFlush::fenced) { fail(result.error); break; }
            if (result.outcome == ProjectionFlush::deferred) { std::this_thread::sleep_for(retry_delay); }
            if (result.outcome == ProjectionFlush::written) { alarm_pending = false; }
        }
        {
            std::lock_guard lock{mutex_};
            if (status_.state != JournalServiceState::failed) { status_.state = JournalServiceState::stopped; }
            status_.pending = projection.has_pending() || alarm_filter.has_pending();
            status_.alarm_coalesced = saturating_add(alarm_coalesced_base,
                alarm_filter.coalesced_transitions());
        }
        changed_.notify_all();
    } catch (...) {
        fail(observability::JournalError::io);
    }
}

}  // namespace sbk::edge::manager
