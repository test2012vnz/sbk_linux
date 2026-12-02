#pragma once
#include <sbk_edge/update/trial_health.hpp>
#include <sbk_edge/platform/durable_files.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace sbk::edge::update {
inline constexpr std::size_t trial_journal_record_max_bytes = 8192;
inline constexpr std::uint32_t trial_journal_format_version = 1;
inline constexpr std::int64_t trial_journal_inspection_max_ms = 500;
enum class TrialPhase { trial = 1, confirm_intent, confirmed, rollback_intent, rolled_back };
struct TrialRecord {
    TrialBinding binding;
    TrialPolicy policy;
    ClockPair begin;
    TrialPhase phase{TrialPhase::trial};
    Identity operation{};
    bool operator==(const TrialRecord&) const = default;
};
struct TrialJournalSnapshot {
    std::uint64_t revision{};
    std::optional<TrialRecord> trial;
    bool operator==(const TrialJournalSnapshot&) const = default;
};
struct TrialJournalLimits { std::uint64_t free_space_floor_bytes{64U * 1024U}; };
enum class TrialJournalState { closed, uninitialized, ready, reconcile_required, recovery_required };
enum class TrialJournalOutcome { empty, loaded, saved, no_change, invalid_input, conflict, busy,
    not_open, capacity, revision_exhausted, io_failed, commit_indeterminate, recovery_required, window_closed };
struct TrialJournalResult {
    TrialJournalOutcome outcome{TrialJournalOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    // Last verified durable current, never an uncommitted target. Null when fenced.
    std::shared_ptr<const TrialJournalSnapshot> snapshot;
};
struct UpdateWindow;
struct TrialJournalObservation {
    std::uint32_t format_version{};
    Digest record_sha256{}; // Raw bytes read from the owner root, not a branch/store identity.
    std::shared_ptr<const TrialJournalSnapshot> snapshot;
    ClockPair sampled;
    std::int64_t valid_until_ms{}; // Original monotonic deadline, never renewed.
};
struct TrialJournalInspection {
    TrialJournalOutcome outcome{TrialJournalOutcome::not_open};
    platform::FileError file_error{platform::FileError::none};
    std::optional<TrialJournalObservation> observation;
};
// Dedicated private root and one serial owner. No health proof, eligibility,
// install/confirm side effect, backend authority or signature verification here.
class TrialJournal final {
public:
    explicit TrialJournal(std::unique_ptr<platform::DurableFiles>, TrialJournalLimits = {});
    ~TrialJournal();
    TrialJournal(const TrialJournal&) = delete;
    TrialJournal& operator=(const TrialJournal&) = delete;
    [[nodiscard]] TrialJournalResult open();
    [[nodiscard]] TrialJournalResult reconcile();
    // Explicit provisioning only; an empty durable revision0 has no active trial.
    [[nodiscard]] TrialJournalResult initialize();
    [[nodiscard]] TrialJournalResult begin(const TrialJournalSnapshot& expected, TrialBinding, TrialPolicy, ClockPair origin);
    [[nodiscard]] TrialJournalResult transition(const TrialJournalSnapshot& expected, TrialPhase, Identity operation);
    // Trusted bootloader admission only: same image/data/job, attempt +1, new boot.
    [[nodiscard]] TrialJournalResult next_attempt(const TrialJournalSnapshot& expected, TrialBinding, ClockPair origin);
    // Same serial owner; rechecks actual disk against the full expected value.
    // No initialize/reconcile/write, physical pin, completeness or install grant.
    // Original window <=500ms. Expiry cannot interrupt a blocked kernel read.
    [[nodiscard]] TrialJournalInspection inspect(const TrialJournalSnapshot& expected, const UpdateWindow&);
    [[nodiscard]] TrialJournalState state() const noexcept;
    [[nodiscard]] std::shared_ptr<const TrialJournalSnapshot> current() const noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
