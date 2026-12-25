#pragma once

#include <sbk_edge/manager/config_owner.hpp>
#include <sbk_edge/time/time_service.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

namespace sbk::edge::manager {
namespace development { class TimeOwner; }
class ConfirmedJournalService;
class JournalResetParticipant;

struct TrustLabVmClock {};

struct JournalClockSample {
    std::int64_t monotonic_ms;
    std::optional<std::int64_t> utc_ms;
};

[[nodiscard]] std::optional<std::int64_t> journal_utc_from_snapshot(
    const time::Snapshot* snapshot, std::int64_t monotonic_ms) noexcept;

class JournalCompletionObserver final : public OwnerCompletionObserver {
public:
    using ClockSource = std::variant<TrustLabVmClock, std::shared_ptr<const development::TimeOwner>>;

    JournalCompletionObserver(std::shared_ptr<ConfirmedJournalService> journal, ClockSource clock);
    JournalCompletionObserver(std::shared_ptr<JournalResetParticipant> journal, ClockSource clock);
    [[nodiscard]] JournalClockSample sample_clock() const noexcept;
    void observe(const OwnerResult& result) noexcept override;

private:
    using Destination = std::variant<std::shared_ptr<ConfirmedJournalService>, std::shared_ptr<JournalResetParticipant>>;
    const Destination journal_;
    const ClockSource clock_;
};
}  // namespace sbk::edge::manager
