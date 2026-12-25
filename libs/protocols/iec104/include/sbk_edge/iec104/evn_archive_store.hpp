#pragma once

#include <sbk_edge/iec104/evn_archive.hpp>

#include <filesystem>
#include <chrono>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>

struct sqlite3;

namespace sbk::edge::iec104 {

enum class ArchiveError { none, invalid, incompatible, corrupt, busy, quota, io, expired, conflict };

struct ArchiveLimits {
    std::uint32_t max_records;
    std::uint32_t max_db_pages;  // 4096-byte pages, in addition to the filesystem quota.
};

struct ArchiveState {
    std::uint64_t cursor{};
    std::uint64_t last_sequence{};
    std::uint64_t records{};
    std::uint64_t expired{};
};
using ArchiveLineageId = std::array<std::uint8_t, 16>;
enum class ArchiveLineageOrigin { created = 1, adopted };
struct ArchiveLineage {
    std::uint32_t format{1};
    ArchiveLineageId branch{}, operation{}; // operation is zero only for created.
    ArchiveLineageOrigin origin{ArchiveLineageOrigin::created};
    bool operator==(const ArchiveLineage&) const = default;
};
class ArchiveLineageSource {
public:
    virtual ~ArchiveLineageSource() = default;
    // Bounded/non-reentrant, outside SQLite transactions. No authority token.
    [[nodiscard]] virtual std::optional<ArchiveLineageId> create() = 0;
};
struct ArchiveLineageAdoption {
    ArchiveLineageId operation{};
    EvnArchiveStation expected_station;
    ArchiveState expected;
    std::chrono::steady_clock::time_point deadline;
    std::stop_token cancellation;
};

// One serial owner on a private, quota-bounded filesystem. Only a successful
// append or cursor transaction is durable. The caller supplies trusted UTC for
// retention, and checks transport admission before advancing the cursor.
class EvnArchiveStore final {
public:
    static constexpr std::size_t max_batch = 16;
    static constexpr std::uint32_t page_bytes = 4096;
    static constexpr std::uint32_t data_schema_version = 1;
    static constexpr std::uint32_t lineage_metadata_version = 1;

    EvnArchiveStore() = default;
    ~EvnArchiveStore();
    EvnArchiveStore(const EvnArchiveStore&) = delete;
    EvnArchiveStore& operator=(const EvnArchiveStore&) = delete;

    [[nodiscard]] ArchiveError open(const std::filesystem::path&, EvnArchiveStation, ArchiveLimits);
    // Creates lineage only for an empty new DB. Existing legacy DBs stay
    // unverified; failure to obtain a new ID never falls back to legacy.
    [[nodiscard]] ArchiveError open(const std::filesystem::path&, EvnArchiveStation, ArchiveLimits, ArchiveLineageSource&);
    // Distinguishes logical row backpressure from SQLite's physical quota and
    // sequence exhaustion. Existing callers still receive ArchiveError::quota.
    [[nodiscard]] ArchiveError append(std::span<const EvnArchiveSample>, std::uint64_t expire_before_utc_ms,
                                      bool* record_limit_reached = nullptr);
    [[nodiscard]] ArchiveError head(std::optional<EvnArchiveSample>&);
    // An ACK for a sequence pruned by retention finishes with expired and
    // leaves the persisted cursor where it was.
    [[nodiscard]] ArchiveError transport_accepted(std::uint64_t sequence);
    [[nodiscard]] ArchiveError state(ArchiveState&);
    [[nodiscard]] ArchiveError lineage(std::optional<ArchiveLineage>&);
    // Trusted serial owner only, AFTER caller authorization/maintenance and
    // quiescence. This method grants none of those permissions itself.
    [[nodiscard]] ArchiveError adopt_lineage(const ArchiveLineageAdoption&, ArchiveLineageSource&);

private:
    [[nodiscard]] ArchiveError open_impl(const std::filesystem::path&, EvnArchiveStation, ArchiveLimits, ArchiveLineageSource*);
    struct Close { void operator()(sqlite3*) const noexcept; };
    std::unique_ptr<sqlite3, Close> db_;
    EvnArchiveStation station_;
    ArchiveLimits limits_{};
};

}  // namespace sbk::edge::iec104
