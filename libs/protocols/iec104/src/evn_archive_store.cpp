#include <sbk_edge/iec104/evn_archive_store.hpp>

#include <sqlite3.h>

#include <bit>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace sbk::edge::iec104 {
namespace {

constexpr sqlite3_int64 application_id = 0x53424945;  // SBIE
constexpr sqlite3_int64 schema_version = 1;
constexpr auto max_sequence = static_cast<std::uint64_t>(std::numeric_limits<sqlite3_int64>::max());
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
using Payload = std::array<std::uint8_t, 4 * northbound::evn_metric_count>;

ArchiveError sqlite_error(int code) noexcept {
    switch (code & 0xff) {
        case SQLITE_OK: return ArchiveError::none;
        case SQLITE_BUSY: case SQLITE_LOCKED: return ArchiveError::busy;
        case SQLITE_FULL: return ArchiveError::quota;
        case SQLITE_CORRUPT: case SQLITE_NOTADB: case SQLITE_CONSTRAINT: return ArchiveError::corrupt;
        default: return ArchiveError::io;
    }
}

int exec(sqlite3* db, const char* sql) noexcept {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}

class Statement final {
public:
    Statement(sqlite3* db, const char* sql) noexcept : status(sqlite3_prepare_v2(db, sql, -1, &handle, nullptr)) {}
    ~Statement() { sqlite3_finalize(handle); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    [[nodiscard]] int step() noexcept { return status == SQLITE_OK ? sqlite3_step(handle) : status; }
    [[nodiscard]] sqlite3_int64 integer(int col) const noexcept { return sqlite3_column_int64(handle, col); }
    sqlite3_stmt* handle{};
    int status;
};

class Transaction final {
public:
    explicit Transaction(sqlite3* db) : db_(db), status_(exec(db, "BEGIN IMMEDIATE")) {}
    ~Transaction() { if (status_ == SQLITE_OK && !committed_) { exec(db_, "ROLLBACK"); } }
    [[nodiscard]] int status() const noexcept { return status_; }
    [[nodiscard]] ArchiveError commit() noexcept {
        const auto result = exec(db_, "COMMIT");
        committed_ = result == SQLITE_OK;
        return sqlite_error(result);
    }
private:
    sqlite3* db_;
    int status_;
    bool committed_{};
};

ArchiveError scalar(sqlite3* db, const char* sql, sqlite3_int64& value) noexcept {
    Statement query{db, sql};
    const auto result = query.step();
    if (result != SQLITE_ROW) { return result == SQLITE_DONE ? ArchiveError::corrupt : sqlite_error(result); }
    value = query.integer(0);
    return ArchiveError::none;
}

Payload encode_values(const EvnArchiveSample& sample) noexcept {
    Payload payload{};
    for (std::size_t i = 0; i < sample.values.size(); ++i) {
        if ((sample.valid_bitmap & (1U << i)) == 0) { continue; }
        const auto bits = std::bit_cast<std::uint32_t>(sample.values[i]);
        for (unsigned j = 0; j != 4; ++j) {
            payload[4 * i + j] = static_cast<std::uint8_t>(bits >> (8 * j));
        }
    }
    return payload;
}

ArchiveError read_state(sqlite3* db, ArchiveState& output) noexcept {
    Statement query{db, "SELECT cursor,last_seq,expired FROM station WHERE id=1"};
    const auto result = query.step();
    if (result != SQLITE_ROW) { return result == SQLITE_DONE ? ArchiveError::corrupt : sqlite_error(result); }
    const auto cursor = query.integer(0);
    const auto last = query.integer(1);
    const auto expired = query.integer(2);
    if (cursor < 0 || last < cursor || expired < 0 || expired > last) {
        return ArchiveError::corrupt;
    }
    output = {static_cast<std::uint64_t>(cursor), static_cast<std::uint64_t>(last),
        static_cast<std::uint64_t>(last - expired), static_cast<std::uint64_t>(expired)};
    return ArchiveError::none;
}

ArchiveError initialize(sqlite3* db, EvnArchiveStation station) noexcept {
    Transaction transaction{db};
    if (transaction.status() != SQLITE_OK) { return sqlite_error(transaction.status()); }
    sqlite3_int64 app{}, version{};
    auto result = scalar(db, "PRAGMA application_id", app);
    if (result != ArchiveError::none) { return result; }
    result = scalar(db, "PRAGMA user_version", version);
    if (result != ArchiveError::none) { return result; }
    if (app == 0 && version == 0) {
        sqlite3_int64 tables{};
        result = scalar(db, "SELECT count(*) FROM sqlite_schema", tables);
        if (result != ArchiveError::none) { return result; }
        if (tables != 0) { return ArchiveError::incompatible; }
        const int create = exec(db,
            "CREATE TABLE station(id INTEGER PRIMARY KEY CHECK(id=1), identity BLOB NOT NULL CHECK(length(identity)=16),"
            " ca INTEGER NOT NULL, cursor INTEGER NOT NULL, last_seq INTEGER NOT NULL, expired INTEGER NOT NULL) STRICT;"
            "CREATE TABLE sample(seq INTEGER PRIMARY KEY CHECK(seq>0), utc_ms INTEGER NOT NULL, offset_min INTEGER NOT NULL,"
            " valid INTEGER NOT NULL, payload BLOB NOT NULL CHECK(length(payload)=48)) STRICT;"
            "CREATE INDEX sample_by_utc ON sample(utc_ms);"
            "PRAGMA application_id=1396853061; PRAGMA user_version=1");
        if (create != SQLITE_OK) { return sqlite_error(create); }
        Statement insert{db, "INSERT INTO station VALUES(1,?1,?2,0,0,0)"};
        if (insert.status != SQLITE_OK) { return sqlite_error(insert.status); }
        const int identity = sqlite3_bind_blob(insert.handle, 1, station.identity.data(), 16, SQLITE_STATIC);
        if (identity != SQLITE_OK) { return sqlite_error(identity); }
        const int ca = sqlite3_bind_int(insert.handle, 2, station.common_address);
        if (ca != SQLITE_OK) { return sqlite_error(ca); }
        const int inserted = insert.step();
        if (inserted != SQLITE_DONE) { return sqlite_error(inserted); }
    } else if (app != application_id || version != schema_version) {
        return ArchiveError::incompatible;
    } else {
        Statement identity{db, "SELECT identity,ca FROM station WHERE id=1"};
        const auto row = identity.step();
        if (row != SQLITE_ROW) { return row == SQLITE_DONE ? ArchiveError::corrupt : sqlite_error(row); }
        const auto stored = sqlite3_column_blob(identity.handle, 0);
        if (!stored || sqlite3_column_bytes(identity.handle, 0) != 16) { return ArchiveError::corrupt; }
        if (identity.integer(1) != station.common_address || std::memcmp(stored, station.identity.data(), 16) != 0) {
            return ArchiveError::incompatible;
        }
    }
    ArchiveState state;
    result = read_state(db, state);
    if (result != ArchiveError::none) { return result; }
    sqlite3_int64 count{};
    result = scalar(db, "SELECT count(*) FROM sample", count);
    if (result != ArchiveError::none) { return result; }
    return count >= 0 && static_cast<std::uint64_t>(count) == state.records ? transaction.commit() : ArchiveError::corrupt;
}

ArchiveError prune(sqlite3* db, std::uint64_t cutoff, std::uint64_t& removed) noexcept {
    removed = 0;
    if (!cutoff) { return ArchiveError::none; }
    Statement statement{db, "DELETE FROM sample WHERE seq IN (SELECT seq FROM sample WHERE utc_ms<?1 ORDER BY utc_ms LIMIT ?2)"};
    if (statement.status != SQLITE_OK) { return sqlite_error(statement.status); }
    int result = sqlite3_bind_int64(statement.handle, 1, static_cast<sqlite3_int64>(cutoff));
    if (result == SQLITE_OK) { result = sqlite3_bind_int(statement.handle, 2, static_cast<int>(EvnArchiveStore::max_batch)); }
    if (result == SQLITE_OK) { result = statement.step(); }
    if (result != SQLITE_DONE) { return sqlite_error(result); }
    removed = static_cast<std::uint64_t>(sqlite3_changes(db));
    return ArchiveError::none;
}

}  // namespace

void EvnArchiveStore::Close::operator()(sqlite3* db) const noexcept { sqlite3_close_v2(db); }
EvnArchiveStore::~EvnArchiveStore() = default;

ArchiveError EvnArchiveStore::open(const std::filesystem::path& path, EvnArchiveStation station, ArchiveLimits limits) {
    if (db_ || !path.is_absolute() || !valid_evn_archive_station(station) ||
        limits.max_records == 0 || limits.max_records > 1'000'000 || limits.max_db_pages < 16 || limits.max_db_pages > 65'536) {
        return ArchiveError::invalid;
    }
    sqlite3* handle{};
    const int opened = sqlite3_open_v2(path.c_str(), &handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, nullptr);
    std::unique_ptr<sqlite3, Close> candidate{handle};
    if (opened != SQLITE_OK) { return sqlite_error(opened); }
    if (const auto result = exec(handle,
        "PRAGMA locking_mode=EXCLUSIVE; PRAGMA synchronous=FULL; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-256; PRAGMA mmap_size=0");
        result != SQLITE_OK) { return sqlite_error(result); }
    sqlite3_int64 pages{}, bytes{};
    auto result = scalar(handle, "PRAGMA page_size", bytes);
    if (result != ArchiveError::none) { return result; }
    if (bytes != page_bytes) { return ArchiveError::incompatible; }
    const auto cap = "PRAGMA max_page_count=" + std::to_string(limits.max_db_pages);
    result = scalar(handle, cap.c_str(), pages);
    if (result != ArchiveError::none) { return result; }
    if (pages != limits.max_db_pages) { return ArchiveError::quota; }
    result = initialize(handle, station);
    if (result != ArchiveError::none) { return result; }
    {
        Statement wal{handle, "PRAGMA journal_mode=WAL"};
        const int row = wal.step();
        if (row != SQLITE_ROW) { return row == SQLITE_DONE ? ArchiveError::io : sqlite_error(row); }
        const auto mode = sqlite3_column_text(wal.handle, 0);
        if (!mode || std::string_view{reinterpret_cast<const char*>(mode)} != "wal") { return ArchiveError::io; }
    }
    const int configured = exec(handle, "PRAGMA wal_autocheckpoint=64; PRAGMA journal_size_limit=262144");
    if (configured != SQLITE_OK) { return sqlite_error(configured); }
    station_ = station;
    limits_ = limits;
    db_ = std::move(candidate);
    return ArchiveError::none;
}

ArchiveError EvnArchiveStore::append(std::span<const EvnArchiveSample> samples, std::uint64_t cutoff) {
    if (!db_ || samples.size() > max_batch || cutoff > max_sequence) { return ArchiveError::invalid; }
    for (const auto& sample : samples) {
        if (!valid_evn_archive_sample(sample, station_) || sample.utc_milliseconds < cutoff) { return ArchiveError::invalid; }
    }
    auto* db = db_.get();
    Transaction transaction{db};
    if (transaction.status() != SQLITE_OK) { return sqlite_error(transaction.status()); }
    ArchiveState current;
    auto result = read_state(db, current);
    if (result != ArchiveError::none) { return result; }
    std::uint64_t removed{};
    result = prune(db, cutoff, removed);
    if (result != ArchiveError::none) { return result; }
    if (samples.empty() && !removed) { return ArchiveError::none; }
    if (!samples.empty() && (current.records - removed + samples.size() > limits_.max_records ||
        max_sequence - current.last_sequence < samples.size())) { return ArchiveError::quota; }

    Statement insert{db, "INSERT INTO sample(seq,utc_ms,offset_min,valid,payload) VALUES(?1,?2,?3,?4,?5)"};
    if (insert.status != SQLITE_OK) { return sqlite_error(insert.status); }
    auto sequence = current.last_sequence;
    for (const auto& sample : samples) {
        const auto payload = encode_values(sample);
        int code = sqlite3_bind_int64(insert.handle, 1, static_cast<sqlite3_int64>(++sequence));
        if (code == SQLITE_OK) { code = sqlite3_bind_int64(insert.handle, 2, static_cast<sqlite3_int64>(sample.utc_milliseconds)); }
        if (code == SQLITE_OK) { code = sqlite3_bind_int(insert.handle, 3, sample.offset_minutes); }
        if (code == SQLITE_OK) { code = sqlite3_bind_int(insert.handle, 4, sample.valid_bitmap); }
        if (code == SQLITE_OK) { code = sqlite3_bind_blob(insert.handle, 5, payload.data(), static_cast<int>(payload.size()), SQLITE_TRANSIENT); }
        if (code == SQLITE_OK) { code = insert.step(); }
        if (code != SQLITE_DONE) { return sqlite_error(code); }
        code = sqlite3_reset(insert.handle);
        if (code != SQLITE_OK) { return sqlite_error(code); }
    }
    Statement update{db, "UPDATE station SET last_seq=?1, expired=expired+?2 WHERE id=1"};
    if (update.status != SQLITE_OK) { return sqlite_error(update.status); }
    int code = sqlite3_bind_int64(update.handle, 1, static_cast<sqlite3_int64>(sequence));
    if (code == SQLITE_OK) { code = sqlite3_bind_int64(update.handle, 2, static_cast<sqlite3_int64>(removed)); }
    if (code == SQLITE_OK) { code = update.step(); }
    return code == SQLITE_DONE ? transaction.commit() : sqlite_error(code);
}

ArchiveError EvnArchiveStore::head(std::optional<EvnArchiveSample>& output) {
    output.reset();
    if (!db_) { return ArchiveError::invalid; }
    Statement query{db_.get(),
        "SELECT seq,utc_ms,offset_min,valid,payload FROM sample WHERE seq>(SELECT cursor FROM station WHERE id=1) ORDER BY seq LIMIT 1"};
    const int row = query.step();
    if (row == SQLITE_DONE) { return ArchiveError::none; }
    if (row != SQLITE_ROW) { return sqlite_error(row); }
    const auto seq = query.integer(0);
    const auto utc = query.integer(1);
    const auto offset = query.integer(2);
    const auto valid = query.integer(3);
    const auto bytes = static_cast<const std::uint8_t*>(sqlite3_column_blob(query.handle, 4));
    if (seq <= 0 || utc <= 0 || offset < -840 || offset > 840 || valid < 0 || valid > UINT16_MAX ||
        !bytes || sqlite3_column_bytes(query.handle, 4) != static_cast<int>(Payload{}.size())) { return ArchiveError::corrupt; }
    EvnArchiveSample sample{station_, static_cast<std::uint64_t>(seq), static_cast<std::uint64_t>(utc),
        static_cast<std::int16_t>(offset), static_cast<std::uint16_t>(valid)};
    for (std::size_t i = 0; i < sample.values.size(); ++i) {
        std::uint32_t bits{};
        for (unsigned j = 0; j != 4; ++j) { bits |= static_cast<std::uint32_t>(bytes[4 * i + j]) << (8 * j); }
        sample.values[i] = std::bit_cast<float>(bits);
    }
    if (!valid_evn_archive_sample(sample, station_)) { return ArchiveError::corrupt; }
    output = sample;
    return ArchiveError::none;
}

ArchiveError EvnArchiveStore::transport_accepted(std::uint64_t sequence) {
    if (!db_ || !sequence || sequence > max_sequence) { return ArchiveError::invalid; }
    Statement update{db_.get(), "UPDATE station SET cursor=?1 WHERE id=1 AND ?1=(SELECT min(seq) FROM sample WHERE seq>cursor)"};
    if (update.status != SQLITE_OK) { return sqlite_error(update.status); }
    const int bound = sqlite3_bind_int64(update.handle, 1, static_cast<sqlite3_int64>(sequence));
    if (bound != SQLITE_OK) { return sqlite_error(bound); }
    const int result = update.step();
    if (result != SQLITE_DONE) { return sqlite_error(result); }
    if (sqlite3_changes(db_.get()) == 1) { return ArchiveError::none; }

    Statement expired{db_.get(), "SELECT ?1>cursor AND ?1<=last_seq AND NOT EXISTS"
        " (SELECT 1 FROM sample WHERE seq=?1) FROM station WHERE id=1"};
    if (expired.status != SQLITE_OK) { return sqlite_error(expired.status); }
    const int probe_bound = sqlite3_bind_int64(expired.handle, 1, static_cast<sqlite3_int64>(sequence));
    if (probe_bound != SQLITE_OK) { return sqlite_error(probe_bound); }
    const int row = expired.step();
    if (row != SQLITE_ROW) { return row == SQLITE_DONE ? ArchiveError::corrupt : sqlite_error(row); }
    return expired.integer(0) == 1 ? ArchiveError::expired : ArchiveError::invalid;
}

ArchiveError EvnArchiveStore::state(ArchiveState& output) {
    output = {};
    return db_ ? read_state(db_.get(), output) : ArchiveError::invalid;
}

}  // namespace sbk::edge::iec104
