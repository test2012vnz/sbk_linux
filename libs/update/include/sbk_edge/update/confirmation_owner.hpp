#pragma once
#include <sbk_edge/update/backend.hpp>
#include <sbk_edge/update/trial_journal.hpp>

namespace sbk::edge::update {
enum class ConfirmationPhase { idle, waiting_health, waiting_backend, confirmed, rollback_requested, rolled_back, needs_reconcile, cancelled, not_applied };
enum class ConfirmationReason { not_open, not_initialized, health_wait, health_rejected, backend_pending, backend_unavailable,
    context_mismatch, storage_failed, operation_id_unavailable, rate_limited, retry_exhausted, cancelled, receipt_verified, rollback_unavailable, clock_unavailable, not_applied };
struct ConfirmationOptions {
    std::int64_t operation_budget_ms{500}, retry_backoff_ms{500};
    std::uint32_t max_confirm_calls{4}, max_rollback_calls{4};
    // Opt-in admission before dispatch; never renew an already issued window.
    bool require_full_confirm_window{};
};
struct ConfirmationReport {
    ConfirmationPhase phase{ConfirmationPhase::needs_reconcile};
    ConfirmationReason reason{ConfirmationReason::not_open};
    TrialAssessment health;
    TrialJournalOutcome journal_outcome{TrialJournalOutcome::not_open};
    std::uint32_t confirm_calls{}, rollback_calls{};
    std::shared_ptr<const TrialJournalSnapshot> snapshot;
};
// One serial owner; adapters and journal outlive it. No background worker, mutex,
// network endpoint or install bootstrap is created by this component.
class ConfirmationOwner final {
public:
    ConfirmationOwner(TrialJournal&, UpdateBackend&, const UpdateClock&, UpdateOperationIds&,
        ConfirmationOptions = {}, std::stop_token = {});
    ~ConfirmationOwner();
    ConfirmationOwner(const ConfirmationOwner&) = delete;
    ConfirmationOwner& operator=(const ConfirmationOwner&) = delete;
    [[nodiscard]] ConfirmationReport enroll(bool provision_empty = false);
    [[nodiscard]] ConfirmationReport resume();
    [[nodiscard]] ConfirmationReport admit_next_attempt();
    [[nodiscard]] ConfirmationReport observe(const TrialHealthProof&);
    [[nodiscard]] ConfirmationReport tick();
    [[nodiscard]] ConfirmationReport request_rollback();
    [[nodiscard]] ConfirmationReport report() const;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
