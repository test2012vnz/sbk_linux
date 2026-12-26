#pragma once

#include <sbk_edge/history/history_store.hpp>
#include <sbk_edge/history/retention.hpp>
#include <sbk_edge/history/telemetry_feed.hpp>
#include <sbk_edge/platform/linux/storage_volume.hpp>

#include <atomic>
#include <chrono>
#include <thread>

namespace sbk::edge::manager {

struct HistoryClock {
    std::int64_t monotonic_ms{};
    std::optional<std::int64_t> utc_ms;
};

[[nodiscard]] HistoryClock history_clock() noexcept;

struct HistoryIngestOptions {
    std::filesystem::path socket;
    uid_t runtime_uid{};
    platform::linux::VolumeLocation history_volume;
    platform::linux::VolumeLocation journal_volume;
    std::string store_id;
    HistoryClock (*clock)() noexcept{history_clock};
    std::shared_ptr<std::atomic<std::uint64_t>> confirmed_revision{};
    // OP01: production defaults. Invalid retention or a non-positive prune_interval makes the constructor throw
    // std::invalid_argument("history_retention_policy") before any socket or thread exists.
    history::Limits database_limits{30'208, 4 * 1024 * 1024};
    history::RetentionPolicy retention{};
    std::chrono::milliseconds prune_interval{std::chrono::minutes(1)};
};

struct HistoryIngestStatus {
    bool online{};
    std::uint64_t accepted{}, dropped{}, committed{}, gaps{};
    std::uint64_t pruned_by_age{}, pruned_by_quota{}, quota_recoveries{};
};

class HistoryIngest {
public:
    explicit HistoryIngest(HistoryIngestOptions);
    ~HistoryIngest();
    HistoryIngest(const HistoryIngest&) = delete;
    HistoryIngest& operator=(const HistoryIngest&) = delete;
    [[nodiscard]] HistoryIngestStatus status() const noexcept;

private:
    class Worker;
    std::unique_ptr<Worker> worker_;
};

}  // namespace sbk::edge::manager
