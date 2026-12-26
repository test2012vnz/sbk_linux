#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::history {

inline constexpr std::int64_t minute_ms = 60'000;
inline constexpr std::size_t max_minute_samples = 3'602;
inline constexpr std::size_t max_batch_rows = 512;
inline constexpr std::size_t max_page_rows = 512;

struct Series {
    std::uint32_t device{};
    std::uint64_t identity_generation{};
    domain::PointKey point;
    std::uint32_t definition_revision{1};
    auto operator<=>(const Series&) const = default;
};

struct Segment {
    Series series;
    domain::RuntimeEpoch epoch;
    std::uint64_t config_revision{};
    auto operator<=>(const Segment&) const = default;
};

struct Observation {
    std::int64_t utc_ms{};
    std::uint64_t source_sequence{};
    domain::PointQuality quality{};
    std::optional<double> value;
};

struct Minute {
    Segment segment;
    std::int64_t start_utc_ms{};
    std::int64_t covered_ms{};
    std::uint32_t good_samples{};
    std::optional<double> minimum, maximum, last, mean, delta;
    bool discontinuity{};
};

// The caller maps the point's sampled_at to trusted UTC and verifies the binding.
[[nodiscard]] std::optional<Observation> observe(const domain::DeviceSnapshot&, const Segment&,
    domain::DeviceSnapshot::TimePoint now, domain::DeviceSnapshot::Duration max_age,
    std::int64_t sampled_utc_ms) noexcept;

// Input is ordered by UTC and source sequence, with at most one baseline before start
// and one observation at end. The caller finalizes the window before writing it.
[[nodiscard]] std::optional<Minute> summarize_minute(const Segment&, std::int64_t start_utc_ms,
    std::int64_t max_sample_age_ms, std::span<const Observation>) noexcept;

enum class GapReason { source_missing = 1, utc_untrusted, writer_unavailable, late_samples, restart };

struct Gap {
    std::optional<Series> series;
    std::int64_t start_utc_ms{}, end_utc_ms{};
    GapReason reason{};
    std::uint32_t lost_samples{};
};

enum class Error { none, invalid, foreign_store, conflict, busy, full, damaged, io, commit_unknown };
enum class OpenMode { read_only, read_write, create_new };

struct Cursor {
    std::int64_t start_utc_ms{}, segment_id{};
};

struct Page {
    Error error{};
    std::vector<Minute> rows;
    std::optional<Cursor> next;
};

struct Limits {
    std::uint32_t max_database_pages{65'536};
    std::uint64_t wal_checkpoint_bytes{8 * 1024 * 1024};
};

// Physical state of one store. Byte counts are file sizes on the filesystem, so a pruned but not yet
// vacuumed database keeps its size and shows the reusable pages in freelist_count. Row counts are
// physical rows, including rows already hidden by the retirement cutoff and not yet deleted.
struct StorageStats {
    std::uint64_t db_bytes{};
    std::uint64_t wal_bytes{};
    std::uint64_t shm_bytes{};
    std::uint64_t total_bytes{};
    std::uint32_t page_size{};
    std::uint32_t page_count{};
    std::uint32_t freelist_count{};
    std::uint64_t minute_rows{};
    std::uint64_t gap_rows{};
    std::optional<std::int64_t> oldest_minute_utc_ms;
    std::optional<std::int64_t> newest_minute_utc_ms;
};

// Each connection belongs to one thread. The writer and each reader use separate connections.
class HistoryStore final {
public:
    using OpenResult = std::pair<std::unique_ptr<HistoryStore>, Error>;
    [[nodiscard]] static OpenResult open(const std::filesystem::path&, std::string_view store_id,
        OpenMode, Limits = {});
    ~HistoryStore();
    HistoryStore(const HistoryStore&) = delete;
    HistoryStore& operator=(const HistoryStore&) = delete;

    [[nodiscard]] Error append(std::span<const Minute>, std::span<const Gap> = {});
    [[nodiscard]] Page read(const Series&, std::int64_t begin, std::int64_t end, std::size_t limit,
        std::optional<Cursor> after = {}) const;
    [[nodiscard]] std::pair<std::size_t, Error> prune(std::int64_t before_utc_ms, std::size_t limit);
    [[nodiscard]] std::pair<std::optional<std::int64_t>, Error> committed_through() const;
    // Read-only snapshot of sizes and row counts; usable from reader connections.
    [[nodiscard]] std::pair<StorageStats, Error> stats() const;
    // WAL checkpoint with truncation. Writer connections only. busy means a reader pins the WAL.
    [[nodiscard]] Error checkpoint();

private:
    struct Connection;
    explicit HistoryStore(std::unique_ptr<Connection>);
    std::unique_ptr<Connection> connection_;
};

}  // namespace sbk::edge::history
