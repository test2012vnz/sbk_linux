#pragma once

#include <sbk_edge/manager/confirmed_observation_mailbox.hpp>
#include <sbk_edge/manager/config_apply_alarm_source.hpp>
#include <sbk_edge/manager/config_owner.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>

namespace sbk::edge::manager {

enum class JournalServiceState { created, starting, running, stopping, stopped, failed };

struct JournalServiceStatus {
    JournalServiceState state{JournalServiceState::created};
    observability::JournalError error{observability::JournalError::none};
    std::uint64_t written{};
    std::uint64_t alarms_written{};
    std::uint64_t deferred{};
    std::uint64_t dropped{};
    std::uint64_t alarm_coalesced{};
    bool pending{};
};

// Opt-in, single-writer service. The caller owns the provisioned private data
// directory and must keep this object alive until all producers have stopped.
class ConfirmedJournalService final {
public:
    ConfirmedJournalService() = default;
    ConfirmedJournalService(const ConfirmedJournalService&) = delete;
    ConfirmedJournalService& operator=(const ConfirmedJournalService&) = delete;
    ~ConfirmedJournalService();

    [[nodiscard]] bool start(std::filesystem::path private_directory,
                             observability::JournalLimits limits = {});
    [[nodiscard]] MailboxOffer try_offer(const ConfirmedObservation& observation);
    [[nodiscard]] MailboxOffer try_offer_alarm(const ConfigApplyAlarmSample& sample);
    void observe_at(const OwnerResult& result, std::optional<std::int64_t> trusted_utc_ms) noexcept;
    [[nodiscard]] JournalServiceStatus status() const;
    [[nodiscard]] JournalServiceState wait_ready(std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] JournalServiceStatus stop(std::chrono::milliseconds drain_budget);

private:
    void run(std::filesystem::path private_directory, observability::JournalLimits limits) noexcept;
    void fail(observability::JournalError error) noexcept;

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    ConfirmedObservationMailbox mailbox_;
    AlarmSampleMailbox alarm_mailbox_;
    std::thread worker_;
    JournalServiceStatus status_;
    bool stop_requested_{};
    std::chrono::steady_clock::time_point stop_deadline_{};
};

}  // namespace sbk::edge::manager
