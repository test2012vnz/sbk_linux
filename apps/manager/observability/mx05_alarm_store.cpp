#include "mx05_alarm_store.hpp"

#include <sqlite3.h>

#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::manager {
namespace {

constexpr int application_id = 0x5342414C; // SBAL
constexpr int schema_version = 1;
constexpr int busy_timeout_ms = 50;
constexpr int capacity_pages = 16;

void check(bool ok) {
    if (!ok) { throw std::runtime_error("mx05_alarm_store"); }
}

void exec(sqlite3* db, const char* sql) {
    check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

struct Finalize { void operator()(sqlite3_stmt* s) const noexcept { sqlite3_finalize(s); } };
using Statement = std::unique_ptr<sqlite3_stmt, Finalize>;

Statement prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    const int status = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Statement statement{raw};
    check(status == SQLITE_OK);
    return statement;
}

std::int64_t integer(sqlite3_stmt* query, int column, std::int64_t minimum = 0) {
    const auto value = sqlite3_column_int64(query, column);
    check(sqlite3_column_type(query, column) == SQLITE_INTEGER && value >= minimum);
    return value;
}

std::int64_t scalar(sqlite3* db, const char* sql) {
    const auto query = prepare(db, sql);
    check(sqlite3_step(query.get()) == SQLITE_ROW);
    const auto value = integer(query.get(), 0);
    check(sqlite3_step(query.get()) == SQLITE_DONE);
    return value;
}

std::uint64_t identifier(sqlite3_stmt* query, int column) {
    check(sqlite3_column_type(query, column) == SQLITE_TEXT);
    const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(query, column));
    const auto size = sqlite3_column_bytes(query, column);
    check(data && size > 0 && size <= 20 && (size == 1 || data[0] != '0'));
    std::uint64_t value = 0;
    const auto result = std::from_chars(data, data + size, value);
    check(result.ec == std::errc{} && result.ptr == data + size);
    return value;
}

void bind_id(sqlite3_stmt* statement, int index, std::uint64_t value) {
    char text[20];
    const auto result = std::to_chars(text, text + sizeof(text), value);
    check(result.ec == std::errc{} && sqlite3_bind_text(statement, index, text,
        static_cast<int>(result.ptr - text), SQLITE_TRANSIENT) == SQLITE_OK);
}

bool private_file(const struct stat& info) {
    return S_ISREG(info.st_mode) && info.st_nlink == 1 && info.st_uid == ::geteuid() && (info.st_mode & 0777) == 0600;
}

bool claim_file(const std::filesystem::path& path, int& owner) {
    struct stat parent{};
    check(path.is_absolute() && path.lexically_normal() == path && !path.filename().empty() &&
        ::lstat(path.parent_path().c_str(), &parent) == 0 && S_ISDIR(parent.st_mode) &&
        parent.st_uid == ::geteuid() && (parent.st_mode & 0777) == 0700);
    constexpr int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    auto lock = path;
    lock += ".lock";
    owner = ::open(lock.c_str(), flags | O_CREAT, 0600);
    struct stat existing{};
    check(owner >= 0 && ::fstat(owner, &existing) == 0 && private_file(existing));
    check(::flock(owner, LOCK_EX | LOCK_NB) == 0);
    const int file = ::open(path.c_str(), flags | O_CREAT | O_EXCL, 0600);
    if (file >= 0) {
        check(::close(file) == 0);
        return true;
    }
    check(errno == EEXIST && ::lstat(path.c_str(), &existing) == 0 && private_file(existing));
    return false;
}

}  // namespace

Mx05AlarmStore::Owner::~Owner() { if (fd >= 0) { ::close(fd); } }
void Mx05AlarmStore::Close::operator()(sqlite3* db) const noexcept { sqlite3_close(db); }

Mx05AlarmStore::Mx05AlarmStore(const std::filesystem::path& path) {
    const bool created = claim_file(path, owner_.fd);
    sqlite3* raw = nullptr;
    const auto status = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW, nullptr);
    connection_.reset(raw);
    check(status == SQLITE_OK);
    check(sqlite3_busy_timeout(raw, busy_timeout_ms) == SQLITE_OK);
    exec(raw, "PRAGMA trusted_schema=OFF; PRAGMA synchronous=EXTRA; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-64");
    if (created) {
        exec(raw, "PRAGMA page_size=4096; BEGIN IMMEDIATE;"
            "CREATE TABLE alarm_state(singleton INTEGER PRIMARY KEY CHECK(singleton=1), last_id TEXT NOT NULL,"
            "rule_id INTEGER, rule_revision TEXT, raised_mono_ms INTEGER, ack_actor INTEGER, ack_mono_ms INTEGER) STRICT;"
            "INSERT INTO alarm_state(singleton,last_id) VALUES(1,'0');"
            "PRAGMA application_id=1396851020; PRAGMA user_version=1; COMMIT");
    }
    check(scalar(raw, "PRAGMA application_id") == application_id && scalar(raw, "PRAGMA user_version") == schema_version);
    check(scalar(raw, "PRAGMA page_size") == 4096 && scalar(raw, "PRAGMA page_count") <= capacity_pages);
    check(scalar(raw, "PRAGMA max_page_count=16") == capacity_pages);
    const auto journal = prepare(raw, "PRAGMA journal_mode=DELETE");
    check(sqlite3_step(journal.get()) == SQLITE_ROW);
    const auto* mode = reinterpret_cast<const char*>(sqlite3_column_text(journal.get(), 0));
    check(mode && std::string_view{mode} == "delete" && sqlite3_step(journal.get()) == SQLITE_DONE);
}

observability::AlarmCheckpoint Mx05AlarmStore::read() const {
    const auto query = prepare(connection_.get(),
        "SELECT last_id,rule_id,rule_revision,raised_mono_ms,ack_actor,ack_mono_ms FROM alarm_state WHERE singleton=1");
    auto* row = query.get();
    check(sqlite3_step(row) == SQLITE_ROW);
    observability::AlarmCheckpoint result{identifier(row, 0), {}};
    const auto null = [row](int column) { return sqlite3_column_type(row, column) == SQLITE_NULL; };
    if (null(1)) {
        check(null(2) && null(3) && null(4) && null(5));
    } else {
        const auto rule = integer(row, 1, 1);
        const auto revision = identifier(row, 2);
        check(result.last_occurrence != 0 && revision != 0 && rule <= std::numeric_limits<observability::AlarmRuleId>::max());
        result.active.emplace(result.last_occurrence, static_cast<observability::AlarmRuleId>(rule), revision,
            integer(row, 3), std::nullopt);
        if (!null(4)) {
            const auto actor = integer(row, 4, 1);
            check(actor <= std::numeric_limits<observability::AlarmActorId>::max());
            result.active->acknowledgment.emplace(static_cast<observability::AlarmActorId>(actor), integer(row, 5));
        } else {
            check(null(5));
        }
    }
    check(sqlite3_step(row) == SQLITE_DONE);
    return result;
}

Mx05AlarmStore::Save Mx05AlarmStore::save(const observability::AlarmCheckpoint& before,
    const observability::AlarmCheckpoint& after) {
    try {
        const auto update = prepare(connection_.get(),
            "UPDATE alarm_state SET last_id=?,rule_id=?,rule_revision=?,raised_mono_ms=?,ack_actor=?,ack_mono_ms=? WHERE singleton=1");
        auto* statement = update.get();
        bind_id(statement, 1, after.last_occurrence);
        if (const auto& alarm = after.active) {
            check(alarm->id == after.last_occurrence);
            check(sqlite3_bind_int64(statement, 2, alarm->rule) == SQLITE_OK);
            bind_id(statement, 3, alarm->rule_revision);
            check(sqlite3_bind_int64(statement, 4, alarm->raised_mono_ms) == SQLITE_OK);
            if (const auto& ack = alarm->acknowledgment) {
                check(sqlite3_bind_int64(statement, 5, ack->actor) == SQLITE_OK);
                check(sqlite3_bind_int64(statement, 6, ack->acknowledged_mono_ms) == SQLITE_OK);
            }
        }
        if (sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(connection_.get()) == 1) {
            return Save::committed;
        }
    } catch (const std::runtime_error&) {
        // Reconcile an unsuccessful statement before publishing any state.
    }
    try {
        if (!sqlite3_get_autocommit(connection_.get())) { return Save::unknown; }
        const auto current = read();
        if (current.last_occurrence == before.last_occurrence && current.active == before.active) { return Save::unchanged; }
    } catch (const std::runtime_error&) {
        // The worker must stop issuing writes when commit cannot be determined.
    }
    return Save::unknown;
}

}  // namespace sbk::edge::manager
