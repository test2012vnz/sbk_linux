#pragma once

#include <sbk_edge/observability/event_journal.hpp>
#include <sbk_edge/observability/alarm_filter.hpp>

#include <cstdint>
#include <optional>

namespace sbk::edge::manager {

struct OwnerResult;

enum class ConfirmationCapture { ignored, invalid, observed };

// Capture a compact DTO while the trusted completion is borrowed. Keeping the
// DTO in a mailbox does not extend the lifetime of OwnerResult or its payload.
class ConfirmedObservation final {
public:
    [[nodiscard]] static ConfirmationCapture capture(const OwnerResult&, std::optional<std::int64_t> observed_utc_ms,
                                                     std::optional<ConfirmedObservation>&) noexcept;

private:
    friend class ConfirmedEventProjection;
    ConfirmedObservation(std::uint64_t revision, std::int64_t observed_utc_ms) noexcept
        : revision_(revision), observed_utc_ms_(observed_utc_ms) {}
    std::uint64_t revision_;
    std::int64_t observed_utc_ms_;
};

class ProjectionWriter {
public:
    virtual ~ProjectionWriter() = default;
    [[nodiscard]] virtual observability::JournalError append(const observability::Event&,
                                                             observability::AppendReceipt&) noexcept = 0;
};

class EventJournalWriter final : public ProjectionWriter {
public:
    explicit EventJournalWriter(observability::EventJournal& journal) noexcept : journal_(journal) {}
    [[nodiscard]] observability::JournalError append(const observability::Event&,
                                                     observability::AppendReceipt&) noexcept override;

private:
    observability::EventJournal& journal_;
};

enum class ProjectionOffer { queued, full, stopped, fenced, invalid };
enum class ProjectionFlush { empty, written, deferred, fenced };

struct ProjectionFlushResult {
    ProjectionFlush outcome{ProjectionFlush::empty};
    observability::JournalError error{observability::JournalError::none};
    std::optional<std::uint64_t> sequence;
};

// Serial worker only. This object holds no Manager job, view, config document
// or operation handle.
class ConfirmedEventProjection final {
public:
    ConfirmedEventProjection() = default;
    ConfirmedEventProjection(const ConfirmedEventProjection&) = delete;
    ConfirmedEventProjection& operator=(const ConfirmedEventProjection&) = delete;

    [[nodiscard]] ProjectionOffer offer(const ConfirmedObservation&) noexcept;
    [[nodiscard]] ProjectionOffer offer_alarm(const observability::AlarmTransition&) noexcept;
    [[nodiscard]] ProjectionFlushResult flush_once(ProjectionWriter&) noexcept;
    void stop_accepting() noexcept { accepting_ = false; }
    [[nodiscard]] bool has_pending() const noexcept { return pending_.has_value(); }
    [[nodiscard]] std::uint64_t dropped_events() const noexcept { return dropped_; }

private:
    [[nodiscard]] ProjectionOffer offer_event(const observability::Event&) noexcept;
    std::optional<observability::Event> pending_;
    observability::JournalError fence_{observability::JournalError::none};
    std::uint64_t dropped_{};
    bool accepting_{true};
};

}  // namespace sbk::edge::manager
