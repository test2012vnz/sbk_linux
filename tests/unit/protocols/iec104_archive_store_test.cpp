#include <sbk_edge/iec104/evn_archive_store.hpp>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

namespace sbk::edge::iec104 {
namespace {

constexpr EvnArchiveStation station{{1, 2, 3}, 4660};
constexpr std::uint64_t utc = 1'788'393'600'000;

EvnArchiveSample sample(std::uint64_t timestamp, float kw) {
    EvnArchiveSample value{station, 1, timestamp, 420, 1};
    value.values.front() = kw;
    return value;
}

class EvnIec104ArchiveStore : public ::testing::Test {
protected:
    void SetUp() override {
        auto name = (std::filesystem::temp_directory_path() / "sbk-iec104-store.XXXXXX").string();
        const auto created = ::mkdtemp(name.data());
        ASSERT_NE(created, nullptr);
        directory = created;
    }
    void TearDown() override {
        if (directory.empty()) { return; }
        std::error_code error;
        std::filesystem::remove_all(directory, error);
        EXPECT_FALSE(error);
    }
    std::filesystem::path directory;
};

TEST_F(EvnIec104ArchiveStore, BoundedExpiryAndCursorSurviveReopenWithBackwardsClock) {
    const auto file = directory / "archive.db";
    const std::array batch{sample(utc + 400, -12.5F), sample(utc, 2.5F), sample(utc + 900, 6.0F)};
    {
        EvnArchiveStore store;
        ASSERT_EQ(store.open(file, station, {3, 64}), ArchiveError::none);
        ASSERT_EQ(store.append(batch, 0), ArchiveError::none);
        EXPECT_EQ(store.append(batch, 0), ArchiveError::quota);
        std::optional<EvnArchiveSample> head;
        ASSERT_EQ(store.head(head), ArchiveError::none);
        ASSERT_TRUE(head);
        EXPECT_EQ(head->sequence, 1U);
        EXPECT_EQ(head->values.front(), -12.5F);
        EXPECT_EQ(store.transport_accepted(3), ArchiveError::invalid);
        EXPECT_EQ(store.transport_accepted(1), ArchiveError::none);
        EXPECT_EQ(store.append({}, utc + 100), ArchiveError::none);
    }
    {
        EvnArchiveStore wrong;
        EXPECT_EQ(wrong.open(file, {{9}, station.common_address}, {3, 64}), ArchiveError::incompatible);
        EvnArchiveStore store;
        ASSERT_EQ(store.open(file, station, {3, 64}), ArchiveError::none);
        ArchiveState state;
        ASSERT_EQ(store.state(state), ArchiveError::none);
        EXPECT_EQ(state.cursor, 1U);
        EXPECT_EQ(state.last_sequence, 3U);
        EXPECT_EQ(state.records, 2U);
        EXPECT_EQ(state.expired, 1U);
        std::optional<EvnArchiveSample> head;
        ASSERT_EQ(store.head(head), ArchiveError::none);
        ASSERT_TRUE(head);
        EXPECT_EQ(head->sequence, 3U);
        EXPECT_EQ(head->utc_milliseconds, utc + 900);
        EXPECT_EQ(head->offset_minutes, 420);
        EXPECT_EQ(store.transport_accepted(3), ArchiveError::none);
        const std::array next{sample(utc + 1100, 3.0F)};
        EXPECT_EQ(store.append(next, 0), ArchiveError::none);
        ASSERT_EQ(store.head(head), ArchiveError::none);
        ASSERT_TRUE(head);
        EXPECT_EQ(head->sequence, 4U);
    }
}

TEST_F(EvnIec104ArchiveStore, RespectsDatabasePageCapAndExclusiveOwner) {
    const auto file = directory / "archive.db";
    EvnArchiveStore store;
    ASSERT_EQ(store.open(file, station, {3000, 16}), ArchiveError::none);
    EvnArchiveStore duplicate;
    EXPECT_EQ(duplicate.open(file, station, {3000, 16}), ArchiveError::busy);
    std::array<EvnArchiveSample, EvnArchiveStore::max_batch> batch;
    batch.fill(sample(utc, 4.0F));
    ArchiveError result{};
    bool record_limit = true;
    for (unsigned i = 0; i < 150 && result == ArchiveError::none; ++i) { result = store.append(batch, 0, &record_limit); }
    EXPECT_EQ(result, ArchiveError::quota);
    EXPECT_FALSE(record_limit);
    ArchiveState state;
    ASSERT_EQ(store.state(state), ArchiveError::none);
    EXPECT_GE(state.records, batch.size());
    EXPECT_EQ(state.records % batch.size(), 0U);
    EXPECT_LE(std::filesystem::file_size(file), 16U * EvnArchiveStore::page_bytes);
}

TEST_F(EvnIec104ArchiveStore, RetiresAckOfExpiredHeadAndCanCommitNextSample) {
    EvnArchiveStore store;
    ASSERT_EQ(store.open(directory / "archive.db", station, {3, 64}), ArchiveError::none);
    const std::array batch{sample(utc, 2.0F), sample(utc + 100, 3.0F)};
    ASSERT_EQ(store.append(batch, 0), ArchiveError::none);
    std::optional<EvnArchiveSample> in_flight;
    ASSERT_EQ(store.head(in_flight), ArchiveError::none);
    ASSERT_TRUE(in_flight);
    ASSERT_EQ(in_flight->sequence, 1U);

    ASSERT_EQ(store.append({}, utc + 100), ArchiveError::none);
    EXPECT_EQ(store.transport_accepted(in_flight->sequence), ArchiveError::expired);
    EXPECT_EQ(store.transport_accepted(3), ArchiveError::invalid);
    ArchiveState state;
    ASSERT_EQ(store.state(state), ArchiveError::none);
    EXPECT_EQ(state.cursor, 0U);
    EXPECT_EQ(state.expired, 1U);

    const auto expected_next = 2U;
    ASSERT_EQ(store.head(in_flight), ArchiveError::none);
    ASSERT_TRUE(in_flight);
    EXPECT_EQ(in_flight->sequence, expected_next);
    EXPECT_EQ(store.transport_accepted(expected_next), ArchiveError::none);
    EXPECT_EQ(store.transport_accepted(expected_next), ArchiveError::invalid);
    ASSERT_EQ(store.state(state), ArchiveError::none);
    EXPECT_EQ(state.cursor, expected_next);
}

TEST_F(EvnIec104ArchiveStore, LongFallbackFixtureFitsPageCapAndRetainsQuotaAcrossAckAndReopen) {
    constexpr std::uint32_t records = 4096, pages = 128;
    constexpr std::uint64_t capture_ms = 200;
    const auto file = directory / "archive.db";
    const std::array next{sample(utc + records * capture_ms, 2.5F)};
    {
        EvnArchiveStore store;
        ASSERT_EQ(store.open(file, station, {records, pages}), ArchiveError::none);
        std::array<EvnArchiveSample, EvnArchiveStore::max_batch> batch;
        for (std::size_t offset = 0; offset < records; offset += batch.size()) {
            for (std::size_t index = 0; index < batch.size(); ++index) {
                batch[index] = sample(utc + (offset + index) * capture_ms, 2.5F);
            }
            ASSERT_EQ(store.append(batch, 0), ArchiveError::none) << offset;
        }
        ArchiveState state;
        ASSERT_EQ(store.state(state), ArchiveError::none);
        EXPECT_EQ(state.records, records);
        EXPECT_EQ(state.last_sequence, records);
        EXPECT_EQ(state.cursor, 0U);
        EXPECT_EQ(store.append(next, 0), ArchiveError::quota);
        ASSERT_EQ(store.transport_accepted(1), ArchiveError::none);
        EXPECT_EQ(store.append(next, 0), ArchiveError::quota);
        ASSERT_EQ(store.state(state), ArchiveError::none);
        EXPECT_EQ(state.records, records);  // ACK advances replay, not retention.
        EXPECT_EQ(state.last_sequence, records);
        EXPECT_EQ(state.cursor, 1U);
    }
    {
        EvnArchiveStore store;
        ASSERT_EQ(store.open(file, station, {records, pages}), ArchiveError::none);
        EXPECT_EQ(store.append(next, 0), ArchiveError::quota);
        ASSERT_EQ(store.append({}, utc + capture_ms), ArchiveError::none);
        ASSERT_EQ(store.append(next, 0), ArchiveError::none);
    }
    {
        EvnArchiveStore store;
        ASSERT_EQ(store.open(file, station, {records, pages}), ArchiveError::none);
        ArchiveState state;
        ASSERT_EQ(store.state(state), ArchiveError::none);
        EXPECT_EQ(state.records, records);
        EXPECT_EQ(state.last_sequence, records + 1U);
        EXPECT_EQ(state.cursor, 1U);
        EXPECT_EQ(state.expired, 1U);
        std::optional<EvnArchiveSample> head;
        ASSERT_EQ(store.head(head), ArchiveError::none);
        ASSERT_TRUE(head);
        EXPECT_EQ(head->sequence, 2U);
        EXPECT_EQ(head->utc_milliseconds, utc + capture_ms);
        EXPECT_EQ(head->values.front(), 2.5F);
    }
    sqlite3* raw{};
    const auto opened = sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db(raw, sqlite3_close_v2);
    ASSERT_EQ(opened, SQLITE_OK);
    sqlite3_stmt* raw_query{};
    const auto prepared = sqlite3_prepare_v2(db.get(), "PRAGMA page_count", -1, &raw_query, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(raw_query, sqlite3_finalize);
    ASSERT_EQ(prepared, SQLITE_OK);
    ASSERT_EQ(sqlite3_step(query.get()), SQLITE_ROW);
    const auto actual_pages = sqlite3_column_int(query.get(), 0);
    EXPECT_GT(actual_pages, 0);
    EXPECT_LE(actual_pages, pages);
    const auto bytes = std::filesystem::file_size(file);
    EXPECT_EQ(bytes, static_cast<std::uint64_t>(actual_pages) * EvnArchiveStore::page_bytes);
    EXPECT_LE(bytes, pages * EvnArchiveStore::page_bytes);
    RecordProperty("records", records);
    RecordProperty("database_pages", actual_pages);
    RecordProperty("database_bytes", std::to_string(bytes));
}

}  // namespace
}  // namespace sbk::edge::iec104
