#include <sbk_edge/history/history_store.hpp>

#include <sqlite3.h>

#include <cmath>
#include <limits>
#include <string>

namespace sbk::edge::history {
namespace {

constexpr int application_id = 0x53424831;
constexpr int schema_version = 1;
constexpr int busy_timeout_ms = 100;
constexpr int wal_auto_checkpoint_pages = 256;
constexpr auto max_sql_integer = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

// Joins below also check series_id because the same minute can have several segments.
constexpr auto ddl = R"sql(
    CREATE TABLE store_meta (
        id INTEGER PRIMARY KEY CHECK(id = 1), store_id TEXT NOT NULL,
        committed_through INTEGER, retired_before INTEGER NOT NULL DEFAULT 0
    ) STRICT;
    CREATE TABLE series (
        id INTEGER PRIMARY KEY, device INTEGER NOT NULL, identity_generation INTEGER NOT NULL,
        point INTEGER NOT NULL, channel INTEGER NOT NULL, definition_revision INTEGER NOT NULL, unit TEXT NOT NULL,
        UNIQUE(device, identity_generation, point, channel, definition_revision)
    ) STRICT;
    CREATE TABLE series_segments (
        id INTEGER PRIMARY KEY, series_id INTEGER NOT NULL REFERENCES series,
        epoch BLOB NOT NULL CHECK(length(epoch) = 16), config_revision INTEGER NOT NULL,
        UNIQUE(series_id, epoch, config_revision)
    ) STRICT;
    CREATE TABLE aggregate_1m (
        series_id INTEGER NOT NULL REFERENCES series, segment_id INTEGER NOT NULL REFERENCES series_segments,
        start_utc_ms INTEGER NOT NULL, covered_ms INTEGER NOT NULL CHECK(covered_ms BETWEEN 0 AND 60000),
        good_samples INTEGER NOT NULL, minimum REAL, maximum REAL, last REAL, mean REAL, delta REAL,
        discontinuity INTEGER NOT NULL CHECK(discontinuity IN (0,1)),
        PRIMARY KEY(series_id, start_utc_ms, segment_id)
    ) WITHOUT ROWID, STRICT;
    CREATE INDEX aggregate_expiry ON aggregate_1m(start_utc_ms);
    CREATE TABLE history_gaps (
        id INTEGER PRIMARY KEY, series_id INTEGER REFERENCES series, start_utc_ms INTEGER NOT NULL,
        end_utc_ms INTEGER NOT NULL CHECK(end_utc_ms > start_utc_ms), reason INTEGER NOT NULL, lost_samples INTEGER NOT NULL
    ) STRICT;
    CREATE UNIQUE INDEX gap_identity ON history_gaps(coalesce(series_id,0), start_utc_ms, end_utc_ms, reason);
    CREATE INDEX gap_expiry ON history_gaps(end_utc_ms);
)sql";

Error translate(int rc) noexcept {
    switch (rc & 0xff) {
    case SQLITE_BUSY:
    case SQLITE_LOCKED: return Error::busy;
    case SQLITE_FULL: return Error::full;
    case SQLITE_NOTADB:
    case SQLITE_CORRUPT: return Error::damaged;
    default: return Error::io;
    }
}

void check(int rc) {
    if (rc != SQLITE_OK) { throw translate(rc); }
}

void exec(sqlite3* db, const char* sql) { check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr)); }

class Statement {
public:
    Statement(sqlite3* db, const char* sql) {
        check(sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr));
    }
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void put(int i, std::int64_t value) { check(sqlite3_bind_int64(stmt_, i, value)); }
    void put(int i, std::string_view value) {
        check(sqlite3_bind_text(stmt_, i, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT));
    }
    void put(int i, const domain::RuntimeEpoch& value) {
        check(sqlite3_bind_blob(stmt_, i, value.bytes.data(), static_cast<int>(value.bytes.size()), SQLITE_TRANSIENT));
    }
    void put_real(int i, std::optional<double> value) {
        if (value) { check(sqlite3_bind_double(stmt_, i, *value)); }
        else { null(i); }
    }
    void null(int i) { check(sqlite3_bind_null(stmt_, i)); }
    bool step() {
        const int result = sqlite3_step(stmt_);
        if (result == SQLITE_ROW) { return true; }
        if (result == SQLITE_DONE) { return false; }
        throw translate(result);
    }
    void run() {
        if (step()) { throw Error::io; }
        check(sqlite3_reset(stmt_));
        check(sqlite3_clear_bindings(stmt_));
    }
    std::int64_t integer(int i) const { return sqlite3_column_int64(stmt_, i); }
    bool is_null(int i) const { return sqlite3_column_type(stmt_, i) == SQLITE_NULL; }
    std::optional<double> real(int i) const {
        if (is_null(i)) { return {}; }
        return sqlite3_column_double(stmt_, i);
    }
    bool text_equals(int i, std::string_view expected) const {
        const auto* bytes = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, i));
        return bytes && std::string_view{bytes, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, i))} == expected;
    }
    domain::RuntimeEpoch epoch(int i) const {
        domain::RuntimeEpoch result;
        const auto* blob = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt_, i));
        if (!blob || sqlite3_column_bytes(stmt_, i) != static_cast<int>(result.bytes.size())) { throw Error::damaged; }
        std::copy_n(blob, result.bytes.size(), result.bytes.begin());
        return result;
    }
    std::int64_t single_id() {
        if (!step()) { throw Error::conflict; }
        const auto id = integer(0);
        run();
        return id;
    }

private:
    sqlite3_stmt* stmt_{};
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { exec(db_, "BEGIN IMMEDIATE"); }
    ~Transaction() { if (!committed_) { sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr); } }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit() {
        if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) { throw Error::commit_unknown; }
        committed_ = true;
    }

private:
    sqlite3* db_;
    bool committed_{};
};

std::int64_t scalar(sqlite3* db, const char* sql) {
    Statement statement(db, sql);
    if (!statement.step()) { throw Error::damaged; }
    return statement.integer(0);
}

const domain::PointDefinition* definition(const Series& series) {
    const auto* point = domain::find_point_definition(series.point.id);
    const auto instance = series.point.instance;
    if (!point || (point->max_instances == 0 ? instance != 0 : instance == 0 || instance > point->max_instances) ||
        !series.device || !series.identity_generation ||
        series.identity_generation > max_sql_integer || !series.definition_revision) {
        return nullptr;
    }
    return point;
}

bool valid(const Minute& row) {
    const auto* point = definition(row.segment.series);
    if (!point || !row.segment.epoch.valid() || !row.segment.config_revision ||
        row.segment.config_revision > max_sql_integer || row.start_utc_ms <= 0 || row.start_utc_ms % minute_ms != 0 ||
        row.start_utc_ms > std::numeric_limits<std::int64_t>::max() - minute_ms || row.covered_ms < 0 ||
        row.covered_ms > minute_ms || row.good_samples > max_minute_samples) {
        return false;
    }
    const bool counter = point->unit == "Wh" || point->unit == "varh" || point->unit == "VAh";
    const bool gauge_fields = row.minimum || row.maximum || row.last || row.mean;
    if (counter) {
        if (gauge_fields) { return false; }
        if (row.discontinuity) { return !row.delta; }
        return row.covered_ms == minute_ms && row.delta && std::isfinite(*row.delta) && *row.delta >= 0;
    }
    if (row.delta || row.discontinuity) { return false; }
    if (row.covered_ms == 0) { return !gauge_fields; }
    return row.minimum && row.maximum && row.last && row.mean &&
        std::isfinite(*row.minimum) && std::isfinite(*row.maximum) &&
        *row.minimum <= *row.last && *row.last <= *row.maximum &&
        *row.minimum <= *row.mean && *row.mean <= *row.maximum;
}

bool valid(const Gap& gap) {
    return (!gap.series || definition(*gap.series)) && gap.start_utc_ms > 0 && gap.end_utc_ms > gap.start_utc_ms &&
        gap.reason >= GapReason::source_missing && gap.reason <= GapReason::restart;
}

void bind_series(Statement& statement, const Series& series) {
    statement.put(1, series.device);
    statement.put(2, static_cast<std::int64_t>(series.identity_generation));
    statement.put(3, static_cast<std::uint16_t>(series.point.id));
    statement.put(4, series.point.instance);
    statement.put(5, series.definition_revision);
}

class Writer {
public:
    explicit Writer(sqlite3* db) : db_(db),
        save_series_(db, "INSERT INTO series(device,identity_generation,point,channel,definition_revision,unit) "
            "VALUES (?1,?2,?3,?4,?5,?6) ON CONFLICT DO NOTHING"),
        load_series_(db, "SELECT id FROM series WHERE device=?1 AND identity_generation=?2 AND point=?3 "
            "AND channel=?4 AND definition_revision=?5 AND unit=?6"),
        save_segment_(db, "INSERT INTO series_segments(series_id,epoch,config_revision) VALUES (?1,?2,?3) ON CONFLICT DO NOTHING"),
        load_segment_(db, "SELECT id FROM series_segments WHERE series_id=?1 AND epoch=?2 AND config_revision=?3"),
        save_minute_(db, "INSERT INTO aggregate_1m VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11) ON CONFLICT DO NOTHING"),
        match_minute_(db, "SELECT 1 FROM aggregate_1m WHERE series_id=?1 AND segment_id=?2 AND start_utc_ms=?3 "
            "AND covered_ms=?4 AND good_samples=?5 AND minimum IS ?6 AND maximum IS ?7 AND last IS ?8 "
            "AND mean IS ?9 AND delta IS ?10 AND discontinuity=?11"),
        save_gap_(db, "INSERT INTO history_gaps(series_id,start_utc_ms,end_utc_ms,reason,lost_samples) "
            "VALUES (?1,?2,?3,?4,?5) ON CONFLICT DO NOTHING"),
        match_gap_(db, "SELECT id FROM history_gaps WHERE coalesce(series_id,0)=coalesce(?1,0) "
            "AND start_utc_ms=?2 AND end_utc_ms=?3 AND reason=?4 AND lost_samples=?5") {}

    void append(const Minute& row) {
        const auto series = series_id(row.segment.series);
        for (auto* stmt : {&save_segment_, &load_segment_}) {
            stmt->put(1, series);
            stmt->put(2, row.segment.epoch);
            stmt->put(3, static_cast<std::int64_t>(row.segment.config_revision));
        }
        save_segment_.run();
        const auto segment = load_segment_.single_id();
        bind_minute(save_minute_, row, series, segment);
        save_minute_.run();
        if (sqlite3_changes(db_) == 0) {
            bind_minute(match_minute_, row, series, segment);
            (void)match_minute_.single_id();
        }
    }

    void append(const Gap& gap) {
        const auto series = gap.series ? std::optional{series_id(*gap.series)} : std::nullopt;
        for (auto* stmt : {&save_gap_, &match_gap_}) {
            if (series) { stmt->put(1, *series); }
            else { stmt->null(1); }
            stmt->put(2, gap.start_utc_ms);
            stmt->put(3, gap.end_utc_ms);
            stmt->put(4, static_cast<int>(gap.reason));
            stmt->put(5, gap.lost_samples);
        }
        save_gap_.run();
        if (sqlite3_changes(db_) == 0) { (void)match_gap_.single_id(); }
    }

private:
    std::int64_t series_id(const Series& series) {
        for (auto* stmt : {&save_series_, &load_series_}) {
            bind_series(*stmt, series);
            stmt->put(6, definition(series)->unit);
        }
        save_series_.run();
        return load_series_.single_id();
    }
    static void bind_minute(Statement& stmt, const Minute& row, std::int64_t series, std::int64_t segment) {
        stmt.put(1, series);
        stmt.put(2, segment);
        stmt.put(3, row.start_utc_ms);
        stmt.put(4, row.covered_ms);
        stmt.put(5, row.good_samples);
        stmt.put_real(6, row.minimum);
        stmt.put_real(7, row.maximum);
        stmt.put_real(8, row.last);
        stmt.put_real(9, row.mean);
        stmt.put_real(10, row.delta);
        stmt.put(11, row.discontinuity);
    }

    sqlite3* db_;
    Statement save_series_, load_series_, save_segment_, load_segment_, save_minute_, match_minute_, save_gap_, match_gap_;
};

}  // namespace

struct HistoryStore::Connection {
    sqlite3* db{};
    std::filesystem::path path;
    std::filesystem::path wal;
    Limits limits;
    bool writable{};
    bool uncertain{};
    ~Connection() { sqlite3_close(db); }

    void guard_write() {
        if (uncertain) { throw Error::commit_unknown; }
        if (!writable) { throw Error::invalid; }
        std::error_code error;
        const auto bytes = std::filesystem::file_size(wal, error);
        if (error == std::errc::no_such_file_or_directory) { return; }
        if (error) { throw Error::io; }
        if (bytes >= limits.wal_checkpoint_bytes) {
            check(sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr));
        }
    }
};

HistoryStore::HistoryStore(std::unique_ptr<Connection> connection) : connection_(std::move(connection)) {}
HistoryStore::~HistoryStore() = default;

HistoryStore::OpenResult HistoryStore::open(const std::filesystem::path& path, std::string_view store_id,
    OpenMode mode, Limits limits) {
    if (!path.is_absolute() || store_id.empty() || store_id.size() > 128 || store_id.find('\0') != store_id.npos ||
        limits.max_database_pages < 16 || limits.max_database_pages > 1'000'000 ||
        limits.wal_checkpoint_bytes < 64 * 1024) {
        return {nullptr, Error::invalid};
    }
    std::error_code fs_error;
    const auto exists = std::filesystem::exists(path, fs_error);
    if (fs_error) { return {nullptr, Error::io}; }
    const bool create = mode == OpenMode::create_new;
    if (create && exists) { return {nullptr, Error::conflict}; }
    if (!create && !exists) { return {nullptr, Error::io}; }
    try {
        auto state = std::make_unique<Connection>();
        state->path = path;
        state->wal = path;
        state->wal += "-wal";
        state->limits = limits;
        state->writable = mode != OpenMode::read_only;
        const int access = state->writable ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY;
        const auto db_path = path.string();
        if (db_path.find('\0') != db_path.npos) { return {nullptr, Error::invalid}; }
        check(sqlite3_open_v2(db_path.c_str(), &state->db, access | SQLITE_OPEN_NOFOLLOW |
            (create ? SQLITE_OPEN_CREATE : 0), nullptr));
        auto* db = state->db;
        check(sqlite3_busy_timeout(db, busy_timeout_ms));
        check(sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr));
        exec(db, "PRAGMA foreign_keys=ON; PRAGMA cache_size=-1024; PRAGMA temp_store=FILE; PRAGMA mmap_size=0");
        if (create) {
            exec(db, "PRAGMA page_size=4096");
            Transaction transaction(db);
            if (scalar(db, "PRAGMA application_id") != 0 ||
                scalar(db, "SELECT count(*) FROM sqlite_schema") != 0) {
                throw Error::foreign_store;
            }
            exec(db, ddl);
            const auto stamp = "PRAGMA application_id=" + std::to_string(application_id) +
                "; PRAGMA user_version=" + std::to_string(schema_version);
            exec(db, stamp.c_str());
            Statement meta(db, "INSERT INTO store_meta(id,store_id) VALUES (1,?1)");
            meta.put(1, store_id);
            meta.run();
            transaction.commit();
        } else {
            if (scalar(db, "PRAGMA application_id") != application_id ||
                scalar(db, "PRAGMA user_version") != schema_version) { throw Error::foreign_store; }
            Statement meta(db, "SELECT store_id FROM store_meta WHERE id=1");
            if (!meta.step() || !meta.text_equals(0, store_id)) { throw Error::foreign_store; }
        }
        if (scalar(db, "PRAGMA page_size") != 4096) { throw Error::foreign_store; }
        if (state->writable) {
            {
                Statement journal(db, "PRAGMA journal_mode=WAL");
                if (!journal.step() || !journal.text_equals(0, "wal")) { throw Error::io; }
            }
            const auto page_limit = "PRAGMA max_page_count=" + std::to_string(limits.max_database_pages);
            if (scalar(db, page_limit.c_str()) > limits.max_database_pages) { throw Error::full; }
            exec(db, "PRAGMA synchronous=NORMAL; PRAGMA journal_size_limit=2097152");
            check(sqlite3_wal_autocheckpoint(db, wal_auto_checkpoint_pages));
        } else {
            exec(db, "PRAGMA query_only=ON");
        }
        return {std::unique_ptr<HistoryStore>(new HistoryStore(std::move(state))), Error::none};
    } catch (Error error) {
        return {nullptr, error};
    }
}

Error HistoryStore::append(std::span<const Minute> minutes, std::span<const Gap> gaps) {
    if (minutes.size() > max_batch_rows || gaps.size() > max_batch_rows - minutes.size() ||
        (minutes.empty() && gaps.empty()) ||
        std::ranges::any_of(minutes, [](const Minute& row) { return !valid(row); }) ||
        std::ranges::any_of(gaps, [](const Gap& gap) { return !valid(gap); })) {
        return Error::invalid;
    }
    auto* db = connection_->db;
    try {
        connection_->guard_write();
        Transaction transaction(db);
        const auto cutoff = scalar(db, "SELECT retired_before FROM store_meta WHERE id=1");
        Writer writer(db);
        std::int64_t through{};
        for (const auto& row : minutes) {
            if (row.start_utc_ms < cutoff) { throw Error::conflict; }
            writer.append(row);
            through = std::max(through, row.start_utc_ms + minute_ms);
        }
        for (const auto& gap : gaps) {
            if (gap.end_utc_ms <= cutoff) { throw Error::conflict; }
            writer.append(gap);
        }
        if (through != 0) {
            Statement update(db, "UPDATE store_meta SET committed_through=max(coalesce(committed_through,0),?1) WHERE id=1");
            update.put(1, through);
            update.run();
        }
        transaction.commit();
        return Error::none;
    } catch (Error error) {
        connection_->uncertain = error == Error::commit_unknown;
        return error;
    }
}

Page HistoryStore::read(const Series& series, std::int64_t begin, std::int64_t end, std::size_t limit,
    std::optional<Cursor> after) const {
    if (!definition(series) || begin <= 0 || end <= begin || limit == 0 || limit > max_page_rows ||
        (after && (after->start_utc_ms < begin || after->start_utc_ms >= end || after->segment_id <= 0))) {
        return {Error::invalid, {}, {}};
    }
    try {
        Statement query(connection_->db, R"sql(
            SELECT a.start_utc_ms,a.segment_id,b.epoch,b.config_revision,a.covered_ms,a.good_samples,
                a.minimum,a.maximum,a.last,a.mean,a.delta,a.discontinuity
            FROM series s JOIN aggregate_1m a ON a.series_id=s.id
                JOIN series_segments b ON b.id=a.segment_id AND b.series_id=s.id
            WHERE s.device=?1 AND s.identity_generation=?2 AND s.point=?3 AND s.channel=?4 AND s.definition_revision=?5
                AND a.start_utc_ms>=max(?6,(SELECT retired_before FROM store_meta WHERE id=1))
                AND a.start_utc_ms<?7 AND (a.start_utc_ms,a.segment_id)>(?8,?9)
            ORDER BY a.start_utc_ms,a.segment_id LIMIT ?10
        )sql");
        bind_series(query, series);
        query.put(6, begin);
        query.put(7, end);
        query.put(8, after ? after->start_utc_ms : begin);
        query.put(9, after ? after->segment_id : 0);
        query.put(10, static_cast<std::int64_t>(limit + 1));
        Page page;
        page.rows.reserve(limit);
        Cursor cursor{};
        while (query.step()) {
            if (page.rows.size() == limit) {
                page.next = cursor;
                break;
            }
            cursor = {query.integer(0), query.integer(1)};
            Minute minute{{series, query.epoch(2), static_cast<std::uint64_t>(query.integer(3))}, cursor.start_utc_ms,
                query.integer(4), static_cast<std::uint32_t>(query.integer(5)), query.real(6), query.real(7),
                query.real(8), query.real(9), query.real(10), query.integer(11) != 0};
            if (!valid(minute)) { throw Error::damaged; }
            page.rows.push_back(std::move(minute));
        }
        return page;
    } catch (Error error) {
        return {error, {}, {}};
    }
}

std::pair<std::size_t, Error> HistoryStore::prune(std::int64_t before, std::size_t limit) {
    if (before <= 0 || limit == 0 || limit > max_batch_rows) { return {0, Error::invalid}; }
    auto* db = connection_->db;
    try {
        connection_->guard_write();
        Transaction transaction(db);
        Statement mark(db, "UPDATE store_meta SET retired_before=max(retired_before,?1) WHERE id=1");
        mark.put(1, before);
        mark.run();
        Statement old_minutes(db, R"sql(
            DELETE FROM aggregate_1m WHERE (series_id,start_utc_ms,segment_id) IN (
                SELECT series_id,start_utc_ms,segment_id FROM aggregate_1m
                WHERE start_utc_ms<(SELECT retired_before FROM store_meta WHERE id=1) ORDER BY start_utc_ms LIMIT ?1)
        )sql");
        old_minutes.put(1, static_cast<std::int64_t>(limit));
        old_minutes.run();
        auto deleted = static_cast<std::size_t>(sqlite3_changes(db));
        if (deleted < limit) {
            Statement old_gaps(db, "DELETE FROM history_gaps WHERE id IN (SELECT id FROM history_gaps "
                "WHERE end_utc_ms<=(SELECT retired_before FROM store_meta WHERE id=1) ORDER BY end_utc_ms LIMIT ?1)");
            old_gaps.put(1, static_cast<std::int64_t>(limit - deleted));
            old_gaps.run();
            deleted += static_cast<std::size_t>(sqlite3_changes(db));
        }
        transaction.commit();
        return {deleted, Error::none};
    } catch (Error error) {
        connection_->uncertain = error == Error::commit_unknown;
        return {0, error};
    }
}

std::pair<std::optional<std::int64_t>, Error> HistoryStore::committed_through() const {
    try {
        Statement read(connection_->db, "SELECT committed_through FROM store_meta WHERE id=1");
        if (!read.step()) { throw Error::damaged; }
        return {read.is_null(0) ? std::nullopt : std::optional{read.integer(0)}, Error::none};
    } catch (Error error) {
        return {std::nullopt, error};
    }
}

namespace {

std::uint64_t file_bytes(const std::filesystem::path& path) {
    std::error_code error;
    const auto bytes = std::filesystem::file_size(path, error);
    if (error == std::errc::no_such_file_or_directory) { return 0; }
    if (error) { throw Error::io; }
    return bytes;
}

}  // namespace

std::pair<StorageStats, Error> HistoryStore::stats() const {
    try {
        auto* db = connection_->db;
        StorageStats result;
        const auto page_size = scalar(db, "PRAGMA page_size");
        const auto page_count = scalar(db, "PRAGMA page_count");
        const auto freelist = scalar(db, "PRAGMA freelist_count");
        if (page_size <= 0 || page_count < 0 || freelist < 0 ||
            page_count > std::numeric_limits<std::uint32_t>::max() ||
            freelist > std::numeric_limits<std::uint32_t>::max()) { throw Error::damaged; }
        result.page_size = static_cast<std::uint32_t>(page_size);
        result.page_count = static_cast<std::uint32_t>(page_count);
        result.freelist_count = static_cast<std::uint32_t>(freelist);
        {
            Statement minutes(db, "SELECT count(*), min(start_utc_ms), max(start_utc_ms) FROM aggregate_1m");
            if (!minutes.step()) { throw Error::damaged; }
            result.minute_rows = static_cast<std::uint64_t>(minutes.integer(0));
            if (!minutes.is_null(1)) {
                result.oldest_minute_utc_ms = minutes.integer(1);
                result.newest_minute_utc_ms = minutes.integer(2);
            }
        }
        result.gap_rows = static_cast<std::uint64_t>(scalar(db, "SELECT count(*) FROM history_gaps"));
        result.db_bytes = file_bytes(connection_->path);
        result.wal_bytes = file_bytes(connection_->wal);
        auto shm = connection_->path;
        shm += "-shm";
        result.shm_bytes = file_bytes(shm);
        result.total_bytes = result.db_bytes + result.wal_bytes + result.shm_bytes;
        return {result, Error::none};
    } catch (Error error) {
        return {{}, error};
    }
}

Error HistoryStore::checkpoint() {
    try {
        if (connection_->uncertain) { throw Error::commit_unknown; }
        if (!connection_->writable) { throw Error::invalid; }
        check(sqlite3_wal_checkpoint_v2(connection_->db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr));
        return Error::none;
    } catch (Error error) {
        return error;
    }
}

}  // namespace sbk::edge::history
