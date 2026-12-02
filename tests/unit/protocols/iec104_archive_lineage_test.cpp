#include <sbk_edge/iec104/evn_archive_store.hpp>
#include <sqlite3.h>
#include <gtest/gtest.h>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <thread>

namespace {
using namespace sbk::edge::iec104;
using namespace std::chrono_literals;
constexpr EvnArchiveStation station{{1, 2, 3}, 4660};
constexpr std::uint64_t utc = 1'788'393'600'000;
ArchiveLineageId id(unsigned char n) { ArchiveLineageId value{}; value.back() = n; return value; }
class Ids final : public ArchiveLineageSource {
public:
    unsigned calls{};
    unsigned char next{1};
    bool fail{}, zero{}, throws{};
    std::function<void()> observe;
    std::optional<ArchiveLineageId> create() override {
        ++calls; if (observe) { observe(); }
        if (throws) { throw std::runtime_error("injected ID failure"); }
        if (fail) { return {}; } return zero ? ArchiveLineageId{} : id(next++);
    }
};
class Raw final {
public:
    explicit Raw(const std::filesystem::path& path) {
        if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) { sqlite3_close(db); throw std::runtime_error("raw open"); }
    }
    ~Raw() { sqlite3_close(db); }
    void exec(const char* sql) { if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) { throw std::runtime_error("raw SQL"); } }
    int scalar(const char* sql) {
        sqlite3_stmt* query{}; const auto prepared = sqlite3_prepare_v2(db, sql, -1, &query, nullptr);
        const auto row = prepared == SQLITE_OK ? sqlite3_step(query) : prepared;
        const auto value = row == SQLITE_ROW ? sqlite3_column_int(query, 0) : -1; sqlite3_finalize(query);
        if (value < 0) { throw std::runtime_error("raw scalar"); } return value;
    }
private:
    sqlite3* db{};
};
EvnArchiveSample sample(std::uint64_t when = utc) {
    EvnArchiveSample result{station, 1, when, 420, 1}; result.values.front() = 2.5F; return result;
}
class ArchiveLineageTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto pattern = (std::filesystem::temp_directory_path() / "sbk-archive-lineage-XXXXXX").string();
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr); directory = pattern; file = directory / "archive.db";
    }
    void TearDown() override {
        if (directory.empty()) { return; }
        std::error_code error; std::filesystem::remove_all(directory, error); EXPECT_FALSE(error);
    }
    std::filesystem::path directory, file;
    Ids ids;
    std::optional<ArchiveLineage> lineage(EvnArchiveStore& store) {
        std::optional<ArchiveLineage> value; EXPECT_EQ(store.lineage(value), ArchiveError::none); return value;
    }
    void legacy() {
        EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none);
        const std::array batch{sample()}; ASSERT_EQ(store.append(batch, 0), ArchiveError::none);
    }
    ArchiveLineageAdoption request(EvnArchiveStore& store) {
        ArchiveState state; EXPECT_EQ(store.state(state), ArchiveError::none);
        return {id(99), station, state, std::chrono::steady_clock::now() + 2s, {}};
    }
};
TEST_F(ArchiveLineageTest, NewBranchSurvivesAppendPruneCursorAndReopenWithoutNewEntropy) {
    ArchiveLineage expected;
    {
        EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::none);
        const auto created = lineage(store); ASSERT_TRUE(created); expected = *created;
        EXPECT_EQ(expected.origin, ArchiveLineageOrigin::created); EXPECT_EQ(expected.branch, id(1)); EXPECT_EQ(expected.operation, ArchiveLineageId{});
        const std::array batch{sample(), sample(utc + 100)}; ASSERT_EQ(store.append(batch, 0), ArchiveError::none);
        ASSERT_EQ(store.transport_accepted(1), ArchiveError::none); ASSERT_EQ(store.append({}, utc + 1), ArchiveError::none);
        EXPECT_EQ(lineage(store), expected); EXPECT_EQ(ids.calls, 1U);
    }
    ids.fail = true;
    EvnArchiveStore reopened; ASSERT_EQ(reopened.open(file, station, {32, 64}, ids), ArchiveError::none);
    EXPECT_EQ(lineage(reopened), expected); EXPECT_EQ(ids.calls, 1U);
    ArchiveState state; ASSERT_EQ(reopened.state(state), ArchiveError::none); EXPECT_EQ(state.cursor, 1U); EXPECT_EQ(state.expired, 1U);
}
TEST_F(ArchiveLineageTest, RecreateSameStationChangesBranch) {
    ArchiveLineageId before;
    { EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::none); before = lineage(store)->branch; }
    ASSERT_FALSE(std::filesystem::exists(file.string() + "-wal")); ASSERT_TRUE(std::filesystem::remove(file));
    EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::none);
    EXPECT_NE(lineage(store)->branch, before); EXPECT_EQ(ids.calls, 2U);
}
TEST_F(ArchiveLineageTest, LegacyDataRemainsReadableAndNeverAutoAdopts) {
    legacy(); ids.fail = true;
    EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::none);
    EXPECT_FALSE(lineage(store)); EXPECT_EQ(ids.calls, 0U);
    std::optional<EvnArchiveSample> head; ASSERT_EQ(store.head(head), ArchiveError::none); ASSERT_TRUE(head); EXPECT_EQ(head->values.front(), 2.5F);
}
TEST_F(ArchiveLineageTest, NewEntropyFailureNeverCreatesLegacyFallbackOrPartialSchema) {
    for (int fault = 0; fault < 3; ++fault) {
        const auto target = directory / ("failure" + std::to_string(fault) + ".db"); Ids source;
        source.fail = fault == 0; source.zero = fault == 1; source.throws = fault == 2;
        EvnArchiveStore store; EXPECT_EQ(store.open(target, station, {32, 64}, source), ArchiveError::io);
        std::optional<ArchiveLineage> output = ArchiveLineage{}; EXPECT_EQ(store.lineage(output), ArchiveError::invalid); EXPECT_FALSE(output);
        Raw raw(target); EXPECT_EQ(raw.scalar("PRAGMA user_version"), 0); EXPECT_EQ(raw.scalar("SELECT count(*) FROM sqlite_schema"), 0);
    }
}
TEST_F(ArchiveLineageTest, OptionalColumnsDoNotAddPagesAndReadsDoNotWriteWal) {
    const auto old = directory / "legacy.db";
    { EvnArchiveStore store; ASSERT_EQ(store.open(old, station, {32, 16}), ArchiveError::none); }
    {
        EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 16}, ids), ArchiveError::none); ASSERT_TRUE(lineage(store));
        const auto wal = std::filesystem::path(file.string() + "-wal");
        const auto bytes = [&] { return std::filesystem::exists(wal) ? std::filesystem::file_size(wal) : 0U; };
        const auto before = bytes(); for (unsigned n = 0; n < 100; ++n) { ASSERT_TRUE(lineage(store)); }
        EXPECT_EQ(bytes(), before); EXPECT_EQ(ids.calls, 1U);
    }
    Raw raw(file), prior(old); EXPECT_EQ(raw.scalar("PRAGMA page_count"), prior.scalar("PRAGMA page_count"));
    EXPECT_EQ(raw.scalar("PRAGMA user_version"), 1); EXPECT_EQ(raw.scalar("SELECT count(*) FROM sqlite_schema"), prior.scalar("SELECT count(*) FROM sqlite_schema"));
}
TEST_F(ArchiveLineageTest, UnknownPartialAndMalformedMetadataCannotBecomeLegacy) {
    const std::array mutations{
        "UPDATE station SET sbk_lineage_format=2", "UPDATE station SET sbk_lineage_format=NULL",
        "UPDATE station SET sbk_lineage_id=zeroblob(16)", "UPDATE station SET sbk_lineage_id=x'01'",
        "UPDATE station SET sbk_lineage_origin=99", "UPDATE station SET sbk_lineage_operation=x'01'",
        "UPDATE station SET sbk_lineage_origin=2", "UPDATE station SET sbk_lineage_origin=2,sbk_lineage_operation=zeroblob(16)"};
    for (std::size_t n = 0; n < mutations.size(); ++n) {
        SCOPED_TRACE(n); const auto target = directory / ("bad" + std::to_string(n) + ".db");
        { EvnArchiveStore store; ASSERT_EQ(store.open(target, station, {32, 64}, ids), ArchiveError::none); }
        { Raw raw(target); raw.exec(mutations[n]); }
        EvnArchiveStore store; const auto error = store.open(target, station, {32, 64}, ids);
        EXPECT_TRUE(error == ArchiveError::corrupt || error == ArchiveError::incompatible);
    }
    legacy(); { Raw raw(file); raw.exec("ALTER TABLE station ADD COLUMN sbk_lineage_id BLOB"); }
    EvnArchiveStore store; EXPECT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::corrupt);
}
TEST_F(ArchiveLineageTest, ExplicitAdoptionIsCasBoundAndSameOperationRetryIsIdempotent) {
    legacy(); EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none); const auto r = request(store);
    ASSERT_EQ(store.adopt_lineage(r, ids), ArchiveError::none); const auto adopted = lineage(store); ASSERT_TRUE(adopted);
    EXPECT_EQ(adopted->origin, ArchiveLineageOrigin::adopted); EXPECT_EQ(adopted->operation, r.operation);
    const std::array batch{sample(utc + 200)}; ASSERT_EQ(store.append(batch, 0), ArchiveError::none);
    ASSERT_EQ(store.transport_accepted(1), ArchiveError::none);
    EXPECT_EQ(store.adopt_lineage(r, ids), ArchiveError::none); EXPECT_EQ(ids.calls, 1U); EXPECT_EQ(lineage(store), adopted);
    auto other = r; other.operation = id(98); EXPECT_EQ(store.adopt_lineage(other, ids), ArchiveError::conflict); EXPECT_EQ(lineage(store), adopted);
}
TEST_F(ArchiveLineageTest, UnknownGeneratedMetadataIsNotMistakenForLegacy) {
    legacy();
    { Raw raw(file); raw.exec("ALTER TABLE station ADD COLUMN sbk_lineage_future INTEGER GENERATED ALWAYS AS (1) VIRTUAL"); }
    EvnArchiveStore store; EXPECT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::incompatible);
    EXPECT_EQ(ids.calls, 0U);
}
TEST_F(ArchiveLineageTest, AdoptedReceiptSurvivesReopenAndNeverCallsProviderAgain) {
    legacy(); ArchiveLineage before;
    {
        EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none);
        ASSERT_EQ(store.adopt_lineage(request(store), ids), ArchiveError::none); before = *lineage(store);
    }
    ids.throws = true;
    EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}, ids), ArchiveError::none);
    EXPECT_EQ(lineage(store), before); EXPECT_EQ(store.adopt_lineage(request(store), ids), ArchiveError::none); EXPECT_EQ(ids.calls, 1U);
}
TEST_F(ArchiveLineageTest, ScopeStateCancellationDeadlineAndProviderFailureDoNotAnnotateLegacy) {
    legacy(); EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none); const auto r = request(store);
    auto changed = r; ++changed.expected.last_sequence; EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::conflict);
    changed = r; changed.expected_station.common_address = 1; EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::invalid);
    changed = r; changed.operation = {}; EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::invalid);
    changed = r; changed.deadline = std::chrono::steady_clock::now() - 1ms; EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::expired);
    changed = r; changed.deadline = std::chrono::steady_clock::now() + 6s; EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::invalid);
    EXPECT_EQ(ids.calls, 0U);
    std::stop_source cancel; changed = r; changed.cancellation = cancel.get_token(); ids.observe = [&] { cancel.request_stop(); };
    EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::expired); EXPECT_FALSE(lineage(store));
    ids.observe = {}; ids.fail = true; EXPECT_EQ(store.adopt_lineage(r, ids), ArchiveError::io); EXPECT_FALSE(lineage(store));
    ids.fail = false; ids.observe = [] { std::this_thread::sleep_for(30ms); }; changed = r; changed.deadline = std::chrono::steady_clock::now() + 10ms;
    EXPECT_EQ(store.adopt_lineage(changed, ids), ArchiveError::expired); EXPECT_FALSE(lineage(store));
}
TEST_F(ArchiveLineageTest, SqlAbortRollsBackAllOptionalColumnsAndPreservesRecords) {
    legacy(); { Raw raw(file); raw.exec("CREATE TRIGGER injected_abort BEFORE UPDATE ON station BEGIN SELECT RAISE(ABORT,'fault'); END"); }
    {
        EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none);
        EXPECT_NE(store.adopt_lineage(request(store), ids), ArchiveError::none); EXPECT_FALSE(lineage(store));
        std::optional<EvnArchiveSample> head; ASSERT_EQ(store.head(head), ArchiveError::none); ASSERT_TRUE(head); EXPECT_EQ(head->values.front(), 2.5F);
    }
    { Raw raw(file); EXPECT_EQ(raw.scalar("SELECT count(*) FROM pragma_table_info('station')"), 6); raw.exec("DROP TRIGGER injected_abort"); }
    EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none); EXPECT_EQ(store.adopt_lineage(request(store), ids), ArchiveError::none);
}
TEST_F(ArchiveLineageTest, CancellationRaceLeavesOnlyWholeSchemaAndConnectionUsable) {
    for (unsigned n = 0; n < 8; ++n) {
        file = directory / ("race" + std::to_string(n) + ".db"); legacy();
        EvnArchiveStore store; ASSERT_EQ(store.open(file, station, {32, 64}), ArchiveError::none); auto r = request(store); std::stop_source cancel; r.cancellation = cancel.get_token();
        std::jthread interrupt([&] { std::this_thread::sleep_for(50us); cancel.request_stop(); });
        const auto result = store.adopt_lineage(r, ids); interrupt.join();
        EXPECT_TRUE(result == ArchiveError::none || result == ArchiveError::expired);
        auto fresh = request(store); EXPECT_EQ(store.adopt_lineage(fresh, ids), ArchiveError::none); ASSERT_TRUE(lineage(store));
        const std::array batch{sample(utc + 100)}; EXPECT_EQ(store.append(batch, 0), ArchiveError::none);
    }
}
}
