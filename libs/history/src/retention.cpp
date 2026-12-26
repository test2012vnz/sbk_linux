#include <sbk_edge/history/retention.hpp>

#include <algorithm>
#include <limits>

namespace sbk::edge::history {
namespace {

constexpr std::int64_t floor_to_minute(std::int64_t value) noexcept {
    return value - ((value % minute_ms) + minute_ms) % minute_ms;
}

// Deletes everything below the cutoff, one bounded transaction per batch. Returns false on error.
bool drain(HistoryStore& store, std::int64_t cutoff, const RetentionPolicy& policy, std::uint32_t batches,
    std::size_t& deleted, Error& error) {
    for (std::uint32_t i = 0; i < batches; ++i) {
        const auto [count, result] = store.prune(cutoff, policy.max_prune_batch);
        if (result != Error::none) {
            error = result;
            return false;
        }
        deleted += count;
        if (count < policy.max_prune_batch) { break; }
    }
    return true;
}

// Truncating the WAL is best effort: a pinned reader only means the log stays until a later call.
void checkpoint_best_effort(HistoryStore& store, RetentionOutcome& outcome) {
    if (store.checkpoint() == Error::none) { outcome.checkpoint_ran = true; }
}

}  // namespace

bool valid(const RetentionPolicy& policy) noexcept {
    return policy.retention_window_ms > 0 && policy.max_prune_batch >= 1 &&
        policy.max_prune_batch <= max_batch_rows && policy.max_prune_rounds >= 1 &&
        policy.quota_prune_step_ms >= minute_ms;
}

RetentionOutcome enforce_age_retention(HistoryStore& store, std::int64_t now_utc_ms,
    const RetentionPolicy& policy) {
    RetentionOutcome outcome;
    if (!valid(policy) || now_utc_ms <= 0) {
        outcome.error = Error::invalid;
        return outcome;
    }
    const auto cutoff = floor_to_minute(now_utc_ms - std::min(policy.retention_window_ms, now_utc_ms));
    if (cutoff <= 0) { return outcome; }
    drain(store, cutoff, policy, policy.max_prune_rounds, outcome.pruned_by_age, outcome.error);
    if (outcome.error == Error::none && outcome.pruned_by_age != 0) { checkpoint_best_effort(store, outcome); }
    return outcome;
}

RetentionOutcome append_with_retention(HistoryStore& store, std::span<const Minute> minutes,
    std::span<const Gap> gaps, std::int64_t now_utc_ms, const RetentionPolicy& policy) {
    RetentionOutcome outcome;
    if (!valid(policy) || now_utc_ms <= 0) {
        outcome.error = Error::invalid;
        return outcome;
    }
    outcome.error = store.append(minutes, gaps);
    if (outcome.error != Error::full) { return outcome; }

    // The retirement cutoff is a store-wide watermark: rows of the new batch below it would conflict.
    auto protect = floor_to_minute(now_utc_ms);
    for (const auto& row : minutes) { protect = std::min(protect, row.start_utc_ms); }
    for (const auto& gap : gaps) { protect = std::min(protect, floor_to_minute(gap.start_utc_ms)); }

    for (std::uint32_t round = 0; round < policy.max_prune_rounds; ++round) {
        const auto [stats, stats_error] = store.stats();
        if (stats_error != Error::none) {
            outcome.error = stats_error;
            return outcome;
        }
        if (!stats.oldest_minute_utc_ms) { break; }
        const auto oldest = *stats.oldest_minute_utc_ms;
        auto cutoff = oldest > std::numeric_limits<std::int64_t>::max() - policy.quota_prune_step_ms ?
            std::numeric_limits<std::int64_t>::max() : oldest + policy.quota_prune_step_ms;
        // Keep the newest stored window and everything the new batch needs.
        cutoff = std::min({cutoff, protect, *stats.newest_minute_utc_ms});
        if (cutoff <= oldest) { break; }
        Error prune_error = Error::none;
        std::size_t deleted = 0;
        const bool drained = drain(store, cutoff, policy, std::numeric_limits<std::uint32_t>::max(), deleted,
            prune_error);
        outcome.pruned_by_quota += deleted;
        if (!drained) {
            outcome.error = prune_error;
            return outcome;
        }
        checkpoint_best_effort(store, outcome);
        outcome.error = store.append(minutes, gaps);
        if (outcome.error == Error::none) {
            outcome.recovered_from_full = true;
            return outcome;
        }
        if (outcome.error != Error::full) { return outcome; }
    }
    outcome.error = Error::full;
    return outcome;
}

}  // namespace sbk::edge::history
