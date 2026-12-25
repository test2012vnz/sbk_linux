#include <sbk_edge/observability/event_journal.hpp>

#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <string_view>
#include <type_traits>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::observability {
namespace {

constexpr sqlite3_int64 application_id = 0x53424F4A; // SBOJ
constexpr sqlite3_int64 schema_version = 1;
constexpr sqlite3_int64 page_bytes = 4096;
constexpr std::uint32_t min_db_pages = 8;
constexpr auto max_sequence = static_cast<std::uint64_t>(std::numeric_limits<sqlite3_int64>::max());
constexpr char schema[] =
    "CREATE TABLE op02_event("
    "seq INTEGER PRIMARY KEY AUTOINCREMENT,"
    "source INTEGER NOT NULL CHECK(source BETWEEN 1 AND 5),"
    "code INTEGER NOT NULL CHECK(code BETWEEN 1 AND 8),"
    "severity INTEGER NOT NULL CHECK(severity BETWEEN 1 AND 3),"
    "utc_ms INTEGER NOT NULL CHECK(utc_ms>=0),"
    "revision BLOB CHECK(length(revision)=8),"
    "generation BLOB CHECK(length(generation)=8),"
    "alarm_condition INTEGER CHECK(alarm_condition BETWEEN 1 AND 3),"
    "CHECK((code IN (7,8))=(alarm_condition IS NOT NULL))) STRICT";

using CounterBytes = std::array<unsigned char, 8>;

JournalError error(int code) noexcept {
    switch (code & 0xff) {
        case SQLITE_OK: return JournalError::none;
        case SQLITE_BUSY: case SQLITE_LOCKED: return JournalError::busy;
        case SQLITE_FULL: case SQLITE_NOMEM: return JournalError::capacity;
        case SQLITE_CORRUPT: case SQLITE_NOTADB: case SQLITE_CONSTRAINT: return JournalError::corrupt;
        default: return JournalError::io;
    }
}

int exec(sqlite3* db, const char* sql) noexcept {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}

class Statement final {
public:
    Statement(sqlite3* db, const char* sql) noexcept : status_(sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr)) {}
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int index, sqlite3_int64 value) noexcept {
        if (status_ == SQLITE_OK) { status_ = sqlite3_bind_int64(stmt_, index, value); }
    }
    void bind_null(int index) noexcept {
        if (status_ == SQLITE_OK) { status_ = sqlite3_bind_null(stmt_, index); }
    }
    void bind_counter(int index, std::optional<std::uint64_t> value) noexcept {
        if (status_ != SQLITE_OK) { return; }
        if (!value) { bind_null(index); return; }
        CounterBytes bytes{};
        for (std::size_t i = bytes.size(); i != 0; --i) {
            bytes[i - 1] = static_cast<unsigned char>(*value & 0xffU);
            *value >>= 8;
        }
        status_ = sqlite3_bind_blob(stmt_, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT);
    }
    int step() noexcept { return status_ == SQLITE_OK ? sqlite3_step(stmt_) : status_; }
    int reset() noexcept { return status_ = sqlite3_reset(stmt_); }
    int type(int column) const noexcept { return sqlite3_column_type(stmt_, column); }
    sqlite3_int64 integer(int column) const noexcept { return sqlite3_column_int64(stmt_, column); }
    std::string_view text(int column) const noexcept {
        const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
        return data ? std::string_view{data, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, column))} : std::string_view{};
    }
    bool read_counter(int column, std::optional<std::uint64_t>& value) const noexcept {
        value.reset();
        if (type(column) == SQLITE_NULL) { return true; }
        if (type(column) != SQLITE_BLOB || sqlite3_column_bytes(stmt_, column) != static_cast<int>(sizeof(CounterBytes))) {
            return false;
        }
        const auto* data = static_cast<const unsigned char*>(sqlite3_column_blob(stmt_, column));
        if (!data) { return false; }
        std::uint64_t decoded{};
        for (std::size_t i = 0; i < sizeof(CounterBytes); ++i) { decoded = (decoded << 8) | data[i]; }
        value = decoded;
        return decoded != 0;
    }

private:
    sqlite3_stmt* stmt_{};
    int status_;
};

class Transaction final {
public:
    explicit Transaction(sqlite3* db) noexcept : db_(db), begin_(exec(db, "BEGIN IMMEDIATE")) {}
    ~Transaction() {
        if (begin_ == SQLITE_OK && !sqlite3_get_autocommit(db_)) { (void)exec(db_, "ROLLBACK"); }
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    JournalError status() const noexcept { return error(begin_); }
    JournalError commit() noexcept {
        return exec(db_, "COMMIT") == SQLITE_OK ? JournalError::none : JournalError::commit_unknown;
    }

private:
    sqlite3* db_;
    int begin_;
};

JournalError integer_query(sqlite3* db, const char* sql, sqlite3_int64& value) noexcept {
    Statement query{db, sql};
    const int rc = query.step();
    if (rc != SQLITE_ROW) { return rc == SQLITE_DONE ? JournalError::corrupt : error(rc); }
    if (query.type(0) != SQLITE_INTEGER) { return JournalError::corrupt; }
    value = query.integer(0);
    return JournalError::none;
}

JournalError verify_schema(sqlite3* db) noexcept {
    sqlite3_int64 id{}, version{}, objects{};
    auto rc = integer_query(db, "PRAGMA application_id", id);
    if (rc != JournalError::none) { return rc; }
    rc = integer_query(db, "PRAGMA user_version", version);
    if (rc != JournalError::none) { return rc; }
    if (id != application_id || version != schema_version) { return JournalError::incompatible; }
    rc = integer_query(db, "SELECT count(*) FROM sqlite_schema", objects);
    if (rc != JournalError::none) { return rc; }
    if (objects != 2) { return JournalError::corrupt; }
    Statement definition{db, "SELECT sql FROM sqlite_schema WHERE type='table' AND name='op02_event'"};
    const auto result = definition.step();
    if (result == SQLITE_DONE) { return JournalError::corrupt; }
    if (result != SQLITE_ROW) { return error(result); }
    return definition.type(0) == SQLITE_TEXT && definition.text(0) == schema
        ? JournalError::none : JournalError::corrupt;
}

JournalError create_schema(sqlite3* db) noexcept {
    Transaction tx{db};
    if (tx.status() != JournalError::none) { return tx.status(); }
    auto rc = error(exec(db, schema));
    if (rc != JournalError::none) { return rc; }
    rc = error(exec(db, "PRAGMA application_id=1396854602; PRAGMA user_version=1"));
    return rc == JournalError::none ? tx.commit() : rc;
}

JournalError preflight_path(const std::filesystem::path& path, bool create) noexcept {
    const int flags = create ? (O_CREAT | O_EXCL | O_RDWR) : O_PATH;
    const int fd = ::open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
    if (fd < 0) { return create && errno == EEXIST ? JournalError::invalid : JournalError::io; }
    struct stat info{};
    const bool regular = ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode);
    const int closed = ::close(fd);
    return closed != 0 ? JournalError::io : (regular ? JournalError::none : JournalError::invalid);
}

template<class Enum>
constexpr auto enum_value(Enum value) noexcept {
    return static_cast<std::underlying_type_t<Enum>>(value);
}

bool valid_event(const Event& event) noexcept {
    const bool alarm = event.code == EventCode::alarm_raised || event.code == EventCode::alarm_cleared;
    if (alarm != event.alarm_condition.has_value() ||
        (event.alarm_condition && (*event.alarm_condition < AlarmCondition::service_health ||
                                   *event.alarm_condition > AlarmCondition::config_apply))) { return false; }
    return event.source >= EventSource::manager && event.source <= EventSource::updater &&
        event.code >= EventCode::service_failed && event.code <= EventCode::alarm_cleared &&
        event.severity >= Severity::info && event.severity <= Severity::error && event.observed_utc_ms >= 0 &&
        (!event.revision || *event.revision != 0) && (!event.generation || *event.generation != 0);
}

JournalError append_batch(sqlite3* db, std::uint32_t retention, std::span<const Event> events,
                          AppendReceipt& receipt) noexcept {
    Transaction tx{db};
    if (tx.status() != JournalError::none) { return tx.status(); }
    sqlite3_int64 before{};
    auto status = integer_query(db, "SELECT count(*) FROM op02_event", before);
    if (status != JournalError::none) { return status; }
    if (before < 0 || before > retention) { return JournalError::corrupt; }
    const auto overflow = before + static_cast<sqlite3_int64>(events.size()) - retention;
    if (overflow > 0) {
        Statement trim{db, "DELETE FROM op02_event WHERE seq IN (SELECT seq FROM op02_event ORDER BY seq LIMIT ?1)"};
        trim.bind(1, overflow);
        const int rc = trim.step();
        if (rc != SQLITE_DONE) { return error(rc); }
        if (sqlite3_changes(db) != overflow) { return JournalError::corrupt; }
    }

    AppendReceipt result{};
    result.evicted = static_cast<std::uint32_t>(std::max<sqlite3_int64>(0, overflow));
    {
        Statement insert{db, "INSERT INTO op02_event(source,code,severity,utc_ms,revision,generation,alarm_condition) "
                             "VALUES(?1,?2,?3,?4,?5,?6,?7)"};
        for (const auto& event : events) {
            insert.bind(1, enum_value(event.source));
            insert.bind(2, enum_value(event.code));
            insert.bind(3, enum_value(event.severity));
            insert.bind(4, event.observed_utc_ms);
            insert.bind_counter(5, event.revision);
            insert.bind_counter(6, event.generation);
            if (event.alarm_condition) { insert.bind(7, enum_value(*event.alarm_condition)); }
            else { insert.bind_null(7); }
            const int rc = insert.step();
            if (rc != SQLITE_DONE) { return error(rc); }
            const auto seq = sqlite3_last_insert_rowid(db);
            if (seq <= 0 || static_cast<std::uint64_t>(seq) <= result.last_sequence) { return JournalError::corrupt; }
            result.last_sequence = static_cast<std::uint64_t>(seq);
            if (!result.first_sequence) { result.first_sequence = result.last_sequence; }
            if (const auto reset = insert.reset(); reset != SQLITE_OK) { return error(reset); }
        }
    }
    status = tx.commit();
    if (status == JournalError::none) { receipt = result; }
    return status;
}

bool read_record(const Statement& row, JournalRecord& out) noexcept {
    for (int column = 0; column < 5; ++column) {
        if (row.type(column) != SQLITE_INTEGER) { return false; }
    }
    const auto seq = row.integer(0), source = row.integer(1), code = row.integer(2), severity = row.integer(3);
    if (seq <= 0 || source < enum_value(EventSource::manager) || source > enum_value(EventSource::updater) ||
        code < enum_value(EventCode::service_failed) || code > enum_value(EventCode::alarm_cleared) ||
        severity < enum_value(Severity::info) || severity > enum_value(Severity::error)) { return false; }
    out.sequence = static_cast<std::uint64_t>(seq);
    out.event = {static_cast<EventSource>(source), static_cast<EventCode>(code), static_cast<Severity>(severity),
                 row.integer(4), std::nullopt, std::nullopt};
    if (row.type(7) != SQLITE_NULL) {
        const auto condition = row.integer(7);
        if (row.type(7) != SQLITE_INTEGER || condition < enum_value(AlarmCondition::service_health) ||
            condition > enum_value(AlarmCondition::config_apply)) { return false; }
        out.event.alarm_condition = static_cast<AlarmCondition>(condition);
    }
    return row.read_counter(5, out.event.revision) && row.read_counter(6, out.event.generation) && valid_event(out.event);
}

}  // namespace

void EventJournal::Close::operator()(sqlite3* db) const noexcept { (void)sqlite3_close_v2(db); }
EventJournal::~EventJournal() = default;

JournalError EventJournal::open(const std::filesystem::path& path, JournalOpenMode mode, JournalLimits limits) {
    if (db_ || !path.is_absolute() || path.native().find('\0') != std::string::npos ||
        limits.retained_events == 0 || limits.retained_events > max_retained_events ||
        limits.db_pages < min_db_pages || limits.db_pages > max_journal_db_pages ||
        (mode != JournalOpenMode::create_new && mode != JournalOpenMode::open_existing)) { return JournalError::invalid; }
    if (sqlite3_libversion_number() != SQLITE_VERSION_NUMBER || std::string_view{sqlite3_sourceid()} != SQLITE_SOURCE_ID) {
        return JournalError::incompatible;
    }
    const bool create = mode == JournalOpenMode::create_new;
    auto rc = preflight_path(path, create);
    if (rc != JournalError::none) { return rc; }
    sqlite3* raw{};
    const auto opened = sqlite3_open_v2(path.c_str(), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW | SQLITE_OPEN_PRIVATECACHE, nullptr);
    std::unique_ptr<sqlite3, Close> db{raw};
    if (opened != SQLITE_OK) { return error(opened); }
    if (!create) {
        rc = verify_schema(raw);
        if (rc != JournalError::none) { return rc; }
    }

    rc = error(exec(raw, "PRAGMA locking_mode=EXCLUSIVE; PRAGMA synchronous=FULL; PRAGMA temp_store=MEMORY; "
                         "PRAGMA cache_size=-256; PRAGMA mmap_size=0"));
    if (rc != JournalError::none) { return rc; }
    if (create) {
        rc = error(exec(raw, "PRAGMA page_size=4096"));
        if (rc != JournalError::none) { return rc; }
    }
    sqlite3_int64 value{};
    rc = integer_query(raw, "PRAGMA page_size", value);
    if (rc != JournalError::none) { return rc; }
    if (value != page_bytes) { return JournalError::incompatible; }
    char pragma[64]{};
    std::snprintf(pragma, sizeof(pragma), "PRAGMA max_page_count=%u", static_cast<unsigned>(limits.db_pages));
    rc = integer_query(raw, pragma, value);
    if (rc != JournalError::none) { return rc; }
    if (value != limits.db_pages) { return JournalError::capacity; }
    if (create) {
        rc = create_schema(raw);
        if (rc != JournalError::none) { return rc; }
        rc = verify_schema(raw);
        if (rc != JournalError::none) { return rc; }
    } else {
        rc = integer_query(raw, "SELECT count(*) FROM op02_event", value);
        if (rc != JournalError::none) { return rc; }
        if (value > limits.retained_events) { return JournalError::capacity; }
    }
    {
        Statement wal{raw, "PRAGMA journal_mode=WAL"};
        const auto result = wal.step();
        if (result != SQLITE_ROW) { return result == SQLITE_DONE ? JournalError::io : error(result); }
        if (wal.text(0) != "wal") { return JournalError::io; }
    }
    rc = error(exec(raw, "PRAGMA wal_autocheckpoint=64; PRAGMA journal_size_limit=262144"));
    if (rc != JournalError::none) { return rc; }
    limits_ = limits;
    db_ = std::move(db);
    return JournalError::none;
}

JournalError EventJournal::append(std::span<const Event> events, AppendReceipt& receipt) noexcept {
    receipt = {};
    if (!db_ || events.empty() || events.size() > max_journal_batch || events.size() > limits_.retained_events ||
        !std::all_of(events.begin(), events.end(), valid_event)) { return JournalError::invalid; }
    const auto result = append_batch(db_.get(), limits_.retained_events, events, receipt);
    if (result == JournalError::commit_unknown) { db_.reset(); }
    else if (!sqlite3_get_autocommit(db_.get())) { db_.reset(); return JournalError::io; }
    return result;
}

JournalError EventJournal::read_after(std::uint64_t after, std::size_t limit, JournalPage& page) noexcept {
    page = {};
    if (!db_ || limit == 0 || limit > max_journal_page || after > max_sequence) { return JournalError::invalid; }
    JournalPage result;
    {
        Statement first{db_.get(), "SELECT min(seq) FROM op02_event"};
        const auto rc = first.step();
        if (rc != SQLITE_ROW) { return rc == SQLITE_DONE ? JournalError::corrupt : error(rc); }
        if (first.type(0) == SQLITE_NULL) { return JournalError::none; }
        if (first.type(0) != SQLITE_INTEGER || first.integer(0) <= 0) { return JournalError::corrupt; }
        result.first_available_sequence = static_cast<std::uint64_t>(first.integer(0));
        result.truncated_before = after < *result.first_available_sequence - 1;
    }
    Statement query{db_.get(), "SELECT seq,source,code,severity,utc_ms,revision,generation,alarm_condition "
                              "FROM op02_event WHERE seq>?1 ORDER BY seq LIMIT ?2"};
    query.bind(1, static_cast<sqlite3_int64>(after));
    query.bind(2, static_cast<sqlite3_int64>(limit + 1));
    auto last = after;
    for (;;) {
        const auto rc = query.step();
        if (rc == SQLITE_DONE) { break; }
        if (rc != SQLITE_ROW) { return error(rc); }
        JournalRecord record;
        if (!read_record(query, record) || record.sequence <= last) { return JournalError::corrupt; }
        if (result.count == limit) { result.has_more = true; break; }
        last = record.sequence;
        result.entries[result.count++] = record;
    }
    page = result;
    return JournalError::none;
}

}  // namespace sbk::edge::observability
