#include "telemetry_outbox.hpp"
#include <sqlite3.h>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <sys/statvfs.h>
#include <utility>

namespace sbk::edge::connector {
namespace {

constexpr std::size_t max_payload_bytes = 64 * 1024;
constexpr auto max_counter = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
constexpr int application = 0x53424f31;
constexpr std::uint64_t ack_reserve_bytes = 1024 * 1024;

OutboxResult error(int rc) {
    return (rc & 0xff) == SQLITE_FULL ? OutboxResult::full : OutboxResult::io;
}

bool stream_valid(std::string_view stream) {
    return !stream.empty() && stream.size() <= 64 && std::ranges::all_of(stream, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

struct Statement {
    ~Statement() { sqlite3_finalize(value); }
    sqlite3_stmt* value{};
};

int prepare(sqlite3* db, Statement& stmt, const char* sql, std::string_view stream) {
    const auto code = sqlite3_prepare_v2(db, sql, -1, &stmt.value, nullptr);
    if (code != SQLITE_OK || stream.empty()) { return code; }
    return sqlite3_bind_text(stmt.value, 1, stream.data(), static_cast<int>(stream.size()), SQLITE_TRANSIENT);
}

int exec(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}

bool scalar_equal(sqlite3* db, const char* sql, int expected) {
    Statement stmt;
    return prepare(db, stmt, sql, {}) == SQLITE_OK && sqlite3_step(stmt.value) == SQLITE_ROW &&
        sqlite3_column_int(stmt.value, 0) == expected;
}

}  // namespace

TelemetryOutbox::TelemetryOutbox(platform::linux::VolumeLocation location, OutboxLimits limits)
    : media_(std::move(location), "outbox"), limits_(limits) {
    if (limits.pages < 32 || limits.pages > 14'848 || !limits.stream_bytes || limits.stream_bytes > 24 * 1024 * 1024 ||
        !limits.stream_records || limits.stream_records > 4096) {
        throw std::invalid_argument("outbox_quota");
    }
}
TelemetryOutbox::~TelemetryOutbox() { close(); }

void TelemetryOutbox::close() noexcept {
    sqlite3_close_v2(std::exchange(db_, nullptr));
    location_.reset();
}

OutboxResult TelemetryOutbox::ready() {
    if (location_ && !media_.matches(*location_)) { close(); }
    if (db_) { return OutboxResult::ok; }
    const auto location = media_.locate();
    if (!location) { return OutboxResult::unavailable; }
    const auto path = location->directory / "delivery.db";
    std::error_code fs_error;
    const auto exists = std::filesystem::exists(path, fs_error);
    if (fs_error) { return OutboxResult::io; }
    const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW | (exists ? 0 : SQLITE_OPEN_CREATE);
    if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr) != SQLITE_OK ||
        sqlite3_busy_timeout(db_, 100) != SQLITE_OK ||
        sqlite3_db_config(db_, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr) != SQLITE_OK) {
        close();
        return OutboxResult::io;
    }
    if (!exists && (!scalar_equal(db_, "SELECT count(*) FROM sqlite_schema", 0) ||
        exec(db_, R"sql(
            BEGIN EXCLUSIVE;
            PRAGMA application_id=1396854577;
            PRAGMA user_version=1;
            PRAGMA page_size=4096;
            CREATE TABLE streams(id TEXT PRIMARY KEY, last_capture INTEGER NOT NULL, next_sequence INTEGER NOT NULL,
                acknowledged INTEGER NOT NULL) STRICT;
            CREATE TABLE messages(stream TEXT NOT NULL REFERENCES streams, sequence INTEGER NOT NULL,
                capture INTEGER NOT NULL, payload BLOB NOT NULL,
                PRIMARY KEY(stream,sequence), UNIQUE(stream,capture)) WITHOUT ROWID, STRICT;
            COMMIT;
        )sql") != SQLITE_OK)) {
        close();
        return OutboxResult::io;
    }
    const auto limit = "PRAGMA max_page_count=" + std::to_string(limits_.pages);
    if (!scalar_equal(db_, "PRAGMA application_id", application) || !scalar_equal(db_, "PRAGMA user_version", 1) ||
        !scalar_equal(db_, "PRAGMA page_size", 4096) || !scalar_equal(db_, limit.c_str(), static_cast<int>(limits_.pages)) ||
        exec(db_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA wal_autocheckpoint=64; "
                  "PRAGMA journal_size_limit=524288; PRAGMA cache_size=-512; PRAGMA foreign_keys=ON; PRAGMA mmap_size=0") != SQLITE_OK ||
        !media_.matches(*location)) {
        close();
        return OutboxResult::io;
    }
    location_ = location;
    return OutboxResult::ok;
}

OutboxResult TelemetryOutbox::finish(OutboxResult result) {
    if (result == OutboxResult::ok) {
        if (!location_ || !media_.matches(*location_) || exec(db_, "COMMIT") != SQLITE_OK) {
            close();
            return OutboxResult::io;
        }
    } else {
        (void)exec(db_, "ROLLBACK");
    }
    return result;
}

OutboxResult TelemetryOutbox::store(std::string_view stream, std::uint64_t capture,
    std::span<const std::uint8_t> bytes, bool& duplicate) {
    if (!stream_valid(stream) || capture == 0 || capture > max_counter || bytes.empty() || bytes.size() > max_payload_bytes) {
        return OutboxResult::conflict;
    }
    if (const auto state = ready(); state != OutboxResult::ok) { return state; }
    struct statvfs fs{};
    if (::statvfs(location_->directory.c_str(), &fs) != 0) { return OutboxResult::io; }
    const auto free_bytes = static_cast<std::uint64_t>(fs.f_bavail) * fs.f_frsize;
    std::error_code fs_error;
    const auto wal_size = std::filesystem::file_size(location_->directory / "delivery.db-wal", fs_error);
    if (!fs_error && wal_size > 4 * 1024 * 1024 &&
        sqlite3_wal_checkpoint_v2(db_, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr) != SQLITE_OK) {
        return OutboxResult::full;
    }
    if (const auto start = exec(db_, "BEGIN IMMEDIATE"); start != SQLITE_OK) { return error(start); }
    const auto append = [&] {
        Statement stream_row;
        if (prepare(db_, stream_row, "INSERT INTO streams VALUES (?1,0,1,0) ON CONFLICT DO NOTHING", stream) != SQLITE_OK) {
            return OutboxResult::io;
        }
        const auto initialized = sqlite3_step(stream_row.value);
        if (initialized != SQLITE_DONE) { return error(initialized); }
        {
            Statement existing;
            if (prepare(db_, existing, "SELECT payload IS ?3 FROM messages WHERE stream=?1 AND capture=?2", stream) != SQLITE_OK ||
                sqlite3_bind_int64(existing.value, 2, static_cast<std::int64_t>(capture)) != SQLITE_OK ||
                sqlite3_bind_blob(existing.value, 3, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
                return OutboxResult::io;
            }
            const auto matched = sqlite3_step(existing.value);
            if (matched == SQLITE_ROW) {
                duplicate = sqlite3_column_int(existing.value, 0) == 1;
                return duplicate ? OutboxResult::ok : OutboxResult::conflict;
            }
            if (matched != SQLITE_DONE) { return error(matched); }
        }
        {
            Statement budget;
            if (prepare(db_, budget, "SELECT coalesce(sum(length(payload)),0),count(*) FROM messages WHERE stream=?1",
                stream) != SQLITE_OK || sqlite3_step(budget.value) != SQLITE_ROW) {
                return OutboxResult::io;
            }
            if (free_bytes < ack_reserve_bytes + bytes.size() ||
                static_cast<std::uint64_t>(sqlite3_column_int64(budget.value, 0)) + bytes.size() > limits_.stream_bytes ||
                sqlite3_column_int64(budget.value, 1) >= limits_.stream_records) {
                return OutboxResult::full;
            }
        }
        Statement write;
        if (prepare(db_, write, "INSERT INTO messages SELECT id,next_sequence,?2,?3 FROM streams "
            "WHERE id=?1 AND last_capture<?2 AND next_sequence<9223372036854775807", stream) != SQLITE_OK ||
            sqlite3_bind_int64(write.value, 2, static_cast<std::int64_t>(capture)) != SQLITE_OK ||
            sqlite3_bind_blob(write.value, 3, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
            return OutboxResult::io;
        }
        const auto inserted = sqlite3_step(write.value);
        if (inserted != SQLITE_DONE) { return error(inserted); }
        if (sqlite3_changes(db_) == 0) { return OutboxResult::conflict; }
        Statement advance;
        if (prepare(db_, advance, "UPDATE streams SET last_capture=?2,next_sequence=next_sequence+1 WHERE id=?1", stream) != SQLITE_OK ||
            sqlite3_bind_int64(advance.value, 2, static_cast<std::int64_t>(capture)) != SQLITE_OK) { return OutboxResult::io; }
        const auto advanced = sqlite3_step(advance.value);
        return advanced == SQLITE_DONE ? OutboxResult::ok : error(advanced);
    };
    return finish(append());
}

TelemetryOutbox::Counters* TelemetryOutbox::counters(std::string_view stream) {
    constexpr std::size_t max_tracked_streams = 256;
    if (!stream_valid(stream)) { return nullptr; }
    if (const auto found = counters_.find(stream); found != counters_.end()) { return &found->second; }
    if (counters_.size() >= max_tracked_streams) { return nullptr; }
    return &counters_.emplace(std::string{stream}, Counters{}).first->second;
}

OutboxResult TelemetryOutbox::put(std::string_view stream, std::uint64_t capture, std::span<const std::uint8_t> bytes) {
    bool duplicate = false;
    const auto result = store(stream, capture, bytes, duplicate);
    if (auto* tally = counters(stream)) {
        if (duplicate) { ++tally->duplicate_replays; }
        if (result == OutboxResult::full) { ++tally->dropped_full; }
    }
    return result;
}

OutboxResult TelemetryOutbox::put_record(std::string_view stream, OutboxRecordKind kind, std::uint64_t capture,
    std::span<const std::uint8_t> bytes) {
    if (kind == OutboxRecordKind::control_command) {
        if (auto* tally = counters(stream)) { ++tally->control_rejected; }
        return OutboxResult::control_forbidden;
    }
    if (kind != OutboxRecordKind::telemetry) { return OutboxResult::conflict; }
    return put(stream, capture, bytes);
}

std::pair<OutboxStreamStats, OutboxResult> TelemetryOutbox::stream_stats(std::string_view stream) {
    OutboxStreamStats stats;
    if (!stream_valid(stream)) { return {stats, OutboxResult::conflict}; }
    if (const auto* tally = counters(stream)) {
        stats.duplicate_replays = tally->duplicate_replays;
        stats.dropped_full = tally->dropped_full;
        stats.control_rejected = tally->control_rejected;
    }
    if (const auto state = ready(); state != OutboxResult::ok) { return {stats, state}; }
    {
        Statement row;
        if (prepare(db_, row, "SELECT last_capture,next_sequence,acknowledged FROM streams WHERE id=?1", stream) != SQLITE_OK) {
            return {stats, OutboxResult::io};
        }
        const auto step = sqlite3_step(row.value);
        if (step == SQLITE_ROW) {
            stats.last_capture = static_cast<std::uint64_t>(sqlite3_column_int64(row.value, 0));
            stats.next_sequence = static_cast<std::uint64_t>(sqlite3_column_int64(row.value, 1));
            stats.acknowledged_sequence = static_cast<std::uint64_t>(sqlite3_column_int64(row.value, 2));
        } else if (step == SQLITE_DONE) {
            stats.next_sequence = 1;
        } else {
            return {stats, error(step)};
        }
    }
    Statement pending;
    if (prepare(db_, pending, "SELECT count(*),coalesce(sum(length(payload)),0) FROM messages WHERE stream=?1", stream) != SQLITE_OK) {
        return {stats, OutboxResult::io};
    }
    const auto step = sqlite3_step(pending.value);
    if (step != SQLITE_ROW) { return {stats, error(step)}; }
    stats.pending_records = static_cast<std::uint64_t>(sqlite3_column_int64(pending.value, 0));
    stats.pending_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(pending.value, 1));
    return {stats, OutboxResult::ok};
}

OutboxResult TelemetryOutbox::peek(std::string_view stream, OutboxMessage& row) {
    row = {};
    if (!stream_valid(stream)) { return OutboxResult::conflict; }
    if (const auto state = ready(); state != OutboxResult::ok) { return state; }
    Statement read;
    if (prepare(db_, read, "SELECT sequence,capture,payload FROM messages WHERE stream=?1 ORDER BY sequence LIMIT 1", stream) != SQLITE_OK) {
        return OutboxResult::io;
    }
    const auto result = sqlite3_step(read.value);
    if (result == SQLITE_DONE) { return OutboxResult::empty; }
    if (result != SQLITE_ROW) { return error(result); }
    const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(read.value, 2));
    const auto bytes = sqlite3_column_bytes(read.value, 2);
    if (!data || bytes <= 0 || static_cast<std::size_t>(bytes) > max_payload_bytes ||
        !media_.matches(*location_)) { return OutboxResult::io; }
    row = {static_cast<std::uint64_t>(sqlite3_column_int64(read.value, 0)),
        static_cast<std::uint64_t>(sqlite3_column_int64(read.value, 1)), {data, data + bytes}, location_->mount_id};
    return OutboxResult::ok;
}

OutboxResult TelemetryOutbox::ack(std::string_view stream, std::uint64_t sequence) {
    return acknowledge(stream, sequence, nullptr);
}

OutboxResult TelemetryOutbox::ack(std::string_view stream, const OutboxMessage& message) {
    return acknowledge(stream, message.sequence, &message);
}

OutboxResult TelemetryOutbox::acknowledge(std::string_view stream, std::uint64_t sequence, const OutboxMessage* expected) {
    if (!stream_valid(stream) || sequence == 0 || sequence > max_counter) { return OutboxResult::conflict; }
    if (const auto state = ready(); state != OutboxResult::ok) { return state; }
    if (expected && (expected->mount_id != location_->mount_id || expected->capture == 0 || expected->capture > max_counter)) {
        return OutboxResult::conflict;
    }
    if (const auto start = exec(db_, "BEGIN IMMEDIATE"); start != SQLITE_OK) { return error(start); }
    const auto apply = [&] {
        Statement query;
        if (prepare(db_, query, "SELECT acknowledged FROM streams WHERE id=?1", stream) != SQLITE_OK) { return OutboxResult::io; }
        const auto current = sqlite3_step(query.value);
        if (current != SQLITE_ROW) { return current == SQLITE_DONE ? OutboxResult::conflict : error(current); }
        const auto acknowledged = static_cast<std::uint64_t>(sqlite3_column_int64(query.value, 0));
        if (sequence <= acknowledged) { return OutboxResult::ok; }
        if (sequence != acknowledged + 1) { return OutboxResult::conflict; }
        if (expected) {
            Statement match;
            if (prepare(db_, match, "SELECT capture FROM messages WHERE stream=?1 AND sequence=?2", stream) != SQLITE_OK ||
                sqlite3_bind_int64(match.value, 2, static_cast<std::int64_t>(sequence)) != SQLITE_OK) {
                return OutboxResult::io;
            }
            const auto row = sqlite3_step(match.value);
            if (row != SQLITE_ROW || static_cast<std::uint64_t>(sqlite3_column_int64(match.value, 0)) != expected->capture) {
                return row == SQLITE_ROW || row == SQLITE_DONE ? OutboxResult::conflict : error(row);
            }
        }
        for (const auto* sql : {"DELETE FROM messages WHERE stream=?1 AND sequence=?2",
            "UPDATE streams SET acknowledged=?2 WHERE id=?1"}) {
            Statement stmt;
            if (prepare(db_, stmt, sql, stream) != SQLITE_OK ||
                sqlite3_bind_int64(stmt.value, 2, static_cast<std::int64_t>(sequence)) != SQLITE_OK) { return OutboxResult::io; }
            const auto step = sqlite3_step(stmt.value);
            if (step != SQLITE_DONE) { return error(step); }
            if (sqlite3_changes(db_) != 1) { return OutboxResult::conflict; }
        }
        return OutboxResult::ok;
    };
    return finish(apply());
}

}  // namespace sbk::edge::connector
