#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

struct sqlite3;

namespace sbk::edge::observability {

enum class EventSource : std::uint8_t { manager = 1, runtime = 2, connector = 3, network = 4, updater = 5 };
enum class Severity : std::uint8_t { info = 1, warning = 2, error = 3 };
enum class EventCode : std::uint8_t {
    service_failed = 1, service_recovered = 2, resource_unavailable = 3, resource_recovered = 4,
    config_applied = 5, config_rejected = 6, alarm_raised = 7, alarm_cleared = 8,
};
enum class AlarmCondition : std::uint8_t { service_health = 1, resource_availability = 2, config_apply = 3 };

struct Event {
    EventSource source{};
    EventCode code{};
    Severity severity{};
    std::int64_t observed_utc_ms{};
    std::optional<std::uint64_t> revision;
    std::optional<std::uint64_t> generation;
    std::optional<AlarmCondition> alarm_condition{};
    bool operator==(const Event&) const = default;
};

inline constexpr std::size_t max_journal_batch = 64;
inline constexpr std::size_t max_journal_page = 128;
inline constexpr std::uint32_t max_retained_events = 4096;
inline constexpr std::uint32_t max_journal_db_pages = 1024;

struct JournalLimits {
    std::uint32_t retained_events{max_retained_events};
    std::uint32_t db_pages{max_journal_db_pages};
};

enum class JournalError { none, invalid, incompatible, corrupt, busy, capacity, io, commit_unknown };
enum class JournalOpenMode { create_new, open_existing };

struct AppendReceipt {
    std::uint64_t first_sequence{}, last_sequence{};
    std::uint32_t evicted{};
};

struct JournalRecord {
    std::uint64_t sequence{};
    Event event;
};

struct JournalPage {
    std::array<JournalRecord, max_journal_page> entries{};
    std::size_t count{};
    std::optional<std::uint64_t> first_available_sequence;
    bool truncated_before{};
    bool has_more{};

    [[nodiscard]] std::span<const JournalRecord> records() const noexcept {
        return std::span{entries}.first(count);
    }
};

// One serial owner on Linux. The caller provides a private directory and the
// exact path. An uncertain commit closes the handle; reopen and inspect it.
class EventJournal final {
public:
    EventJournal() = default;
    EventJournal(const EventJournal&) = delete;
    EventJournal& operator=(const EventJournal&) = delete;
    ~EventJournal();

    [[nodiscard]] JournalError open(const std::filesystem::path&, JournalOpenMode, JournalLimits = {});
    [[nodiscard]] JournalError append(std::span<const Event>, AppendReceipt&) noexcept;
    [[nodiscard]] JournalError read_after(std::uint64_t after, std::size_t limit, JournalPage&) noexcept;

private:
    struct Close { void operator()(sqlite3*) const noexcept; };
    std::unique_ptr<sqlite3, Close> db_;
    JournalLimits limits_;
};

}  // namespace sbk::edge::observability
