#pragma once

#include <sbk_edge/iec104/evn_archive.hpp>

#include <filesystem>
#include <memory>
#include <span>

struct sqlite3;

namespace sbk::edge::iec104 {

enum class ArchiveError { none, invalid, incompatible, corrupt, busy, quota, io, expired };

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

// One serial owner on a private, quota-bounded filesystem. Only a successful
// append or cursor transaction is durable. The caller supplies trusted UTC for
// retention, and checks transport admission before advancing the cursor.
class EvnArchiveStore final {
public:
    static constexpr std::size_t max_batch = 16;
    static constexpr std::uint32_t page_bytes = 4096;

    EvnArchiveStore() = default;
    ~EvnArchiveStore();
    EvnArchiveStore(const EvnArchiveStore&) = delete;
    EvnArchiveStore& operator=(const EvnArchiveStore&) = delete;

    [[nodiscard]] ArchiveError open(const std::filesystem::path&, EvnArchiveStation, ArchiveLimits);
    [[nodiscard]] ArchiveError append(std::span<const EvnArchiveSample>, std::uint64_t expire_before_utc_ms);
    [[nodiscard]] ArchiveError head(std::optional<EvnArchiveSample>&);
    // An ACK for a sequence pruned by retention finishes with expired and
    // leaves the persisted cursor where it was.
    [[nodiscard]] ArchiveError transport_accepted(std::uint64_t sequence);
    [[nodiscard]] ArchiveError state(ArchiveState&);

private:
    struct Close { void operator()(sqlite3*) const noexcept; };
    std::unique_ptr<sqlite3, Close> db_;
    EvnArchiveStation station_;
    ArchiveLimits limits_{};
};

}  // namespace sbk::edge::iec104
