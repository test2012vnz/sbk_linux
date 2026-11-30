#include <gtest/gtest.h>
#include <sqlite3.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

namespace sbk::edge::iec104 {
namespace {

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

TEST(EvnIec104ArchiveStorageDependency, LinksPinnedAmalgamationWithArchiveOptions) {
    EXPECT_EQ(sqlite3_libversion_number(), SQLITE_VERSION_NUMBER);
    EXPECT_GE(SQLITE_VERSION_NUMBER, 3051003);
    EXPECT_STREQ(sqlite3_sourceid(), SQLITE_SOURCE_ID);
    EXPECT_TRUE(sqlite3_compileoption_used("OMIT_LOAD_EXTENSION"));
    EXPECT_TRUE(sqlite3_compileoption_used("DQS=0"));
}

class EvnIec104ArchiveStorage : public ::testing::Test {
protected:
    void SetUp() override {
        auto name = (std::filesystem::temp_directory_path() / "sbk-iec104-wal.XXXXXX").string();
        const auto path = ::mkdtemp(name.data());
        ASSERT_NE(path, nullptr);
        directory_ = path;
    }

    void TearDown() override {
        if (directory_.empty()) { return; }
        std::error_code error;
        std::filesystem::remove_all(directory_, error);
        EXPECT_FALSE(error);
    }

    void open(Database& database) const {
        sqlite3* handle{};
        const int result = sqlite3_open_v2((directory_ / "archive.db").c_str(), &handle,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, nullptr);
        database.reset(handle);
        ASSERT_EQ(result, SQLITE_OK);
    }

    void execute(sqlite3* database, const char* sql) const {
        ASSERT_EQ(sqlite3_exec(database, sql, nullptr, nullptr, nullptr), SQLITE_OK) << sqlite3_errmsg(database);
    }

    void expect_scalar(sqlite3* database, const char* sql, const char* expected) const {
        sqlite3_stmt* handle{};
        const int result = sqlite3_prepare_v2(database, sql, -1, &handle, nullptr);
        const Statement statement{handle, sqlite3_finalize};
        ASSERT_EQ(result, SQLITE_OK) << sqlite3_errmsg(database);
        ASSERT_EQ(sqlite3_step(handle), SQLITE_ROW);
        EXPECT_STREQ(reinterpret_cast<const char*>(sqlite3_column_text(handle, 0)), expected);
        EXPECT_EQ(sqlite3_step(handle), SQLITE_DONE);
    }

private:
    std::filesystem::path directory_;
};

TEST_F(EvnIec104ArchiveStorage, WalFullCommitsBatchAndDiscardsUnfinishedWrite) {
    Database database{nullptr, sqlite3_close_v2};
    ASSERT_NO_FATAL_FAILURE(open(database));
    ASSERT_NO_FATAL_FAILURE(expect_scalar(database.get(), "PRAGMA trusted_schema", "0"));
    ASSERT_NO_FATAL_FAILURE(expect_scalar(database.get(), "PRAGMA journal_mode=WAL", "wal"));
    ASSERT_NO_FATAL_FAILURE(execute(database.get(), "PRAGMA synchronous=FULL"));
    ASSERT_NO_FATAL_FAILURE(expect_scalar(database.get(), "PRAGMA synchronous", "2"));
    ASSERT_NO_FATAL_FAILURE(execute(database.get(),
        "CREATE TABLE samples(sequence INTEGER PRIMARY KEY);"
        "BEGIN IMMEDIATE; INSERT INTO samples VALUES (1),(2); COMMIT;"
        "BEGIN IMMEDIATE; INSERT INTO samples VALUES (3);"));
    database.reset();

    ASSERT_NO_FATAL_FAILURE(open(database));
    ASSERT_NO_FATAL_FAILURE(expect_scalar(database.get(), "PRAGMA journal_mode", "wal"));
    ASSERT_NO_FATAL_FAILURE(expect_scalar(database.get(), "SELECT MAX(sequence) FROM samples", "2"));
    int log_frames{};
    int checkpointed_frames{};
    EXPECT_EQ(sqlite3_wal_checkpoint_v2(database.get(), "main", SQLITE_CHECKPOINT_TRUNCATE,
        &log_frames, &checkpointed_frames), SQLITE_OK);
    EXPECT_EQ(log_frames, 0);
    EXPECT_EQ(checkpointed_frames, 0);
}

}  // namespace
}  // namespace sbk::edge::iec104
