#include <sbk_edge/manager/journal_completion_observer.hpp>

#include <sbk_edge/manager/confirmed_journal_service.hpp>
#include <sbk_edge/manager/journal_reset_participant.hpp>
#include <sbk_edge/manager/time_owner.hpp>

#include <chrono>
#include <utility>

namespace sbk::edge::manager {
namespace {
std::int64_t monotonic_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        development::TimeOwner::Clock::now().time_since_epoch()).count();
}
}

std::optional<std::int64_t> journal_utc_from_snapshot(
    const time::Snapshot* snapshot, std::int64_t now_ms) noexcept {
    if (!snapshot) { return std::nullopt; }
    const auto projected = time::project_utc(*snapshot, now_ms);
    return projected ? std::optional{static_cast<std::int64_t>(*projected)} : std::nullopt;
}

JournalCompletionObserver::JournalCompletionObserver(
    std::shared_ptr<ConfirmedJournalService> journal, ClockSource clock)
    : journal_(std::move(journal)), clock_(std::move(clock)) {}

JournalCompletionObserver::JournalCompletionObserver(
    std::shared_ptr<JournalResetParticipant> journal, ClockSource clock)
    : journal_(std::move(journal)), clock_(std::move(clock)) {}

JournalClockSample JournalCompletionObserver::sample_clock() const noexcept {
    if (const auto* owner = std::get_if<std::shared_ptr<const development::TimeOwner>>(&clock_)) {
        const auto snapshot = *owner ? (*owner)->view() : nullptr;
        const auto now_ms = monotonic_ms();
        return {now_ms, journal_utc_from_snapshot(snapshot.get(), now_ms)};
    }
    const auto now_ms = monotonic_ms();
    const auto utc_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return {now_ms, utc_ms};
}

void JournalCompletionObserver::observe(const OwnerResult& result) noexcept {
    if (result.action != OwnerAction::confirm || result.outcome != OwnerOutcome::saved) { return; }
    const auto* fixed = std::get_if<std::shared_ptr<ConfirmedJournalService>>(&journal_);
    const auto* reset = std::get_if<std::shared_ptr<JournalResetParticipant>>(&journal_);
    const auto service = fixed ? *fixed : (*reset ? (*reset)->service() : nullptr);
    if (service) { service->observe_at(result, sample_clock().utc_ms); }
}
}  // namespace sbk::edge::manager
