#pragma once

#include <sbk_edge/history/history_store.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace sbk::edge::history {

struct RetentionPolicy {
    std::int64_t retention_window_ms{7LL * 24 * 60 * 60 * 1000};
    std::size_t max_prune_batch{512};
    std::uint32_t max_prune_rounds{16};
    std::int64_t quota_prune_step_ms{60LL * 60 * 1000};
};

struct RetentionOutcome {
    Error error{Error::none};
    // Minute rows and gap rows physically deleted.
    std::size_t pruned_by_age{};
    std::size_t pruned_by_quota{};
    bool recovered_from_full{};
    bool checkpoint_ran{};
};

[[nodiscard]] bool valid(const RetentionPolicy&) noexcept;

// Retires and deletes rows older than now - retention_window_ms (aligned down to a minute). Work is
// bounded by max_prune_rounds batches of max_prune_batch rows; the rest is left for the next call.
// Writer connection only. An invalid policy returns Error::invalid before the store is touched.
[[nodiscard]] RetentionOutcome enforce_age_retention(HistoryStore& store, std::int64_t now_utc_ms,
    const RetentionPolicy& policy = {});

// Appends the batch. On Error::full the oldest data is retired in quota_prune_step_ms steps (at most
// max_prune_rounds steps), the WAL is truncated and the append is retried. The cutoff never passes the
// oldest row of the new batch, the newest window already stored, or now_utc_ms. If the batch still does
// not fit, Error::full is returned and the database stays consistent.
[[nodiscard]] RetentionOutcome append_with_retention(HistoryStore& store, std::span<const Minute> minutes,
    std::span<const Gap> gaps, std::int64_t now_utc_ms, const RetentionPolicy& policy = {});

}  // namespace sbk::edge::history
