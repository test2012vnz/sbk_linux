#include <sbk_edge/iec104/evn_archive_store.hpp>

#include <gtest/gtest.h>

#include <cstdlib>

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
    for (unsigned i = 0; i < 150 && result == ArchiveError::none; ++i) { result = store.append(batch, 0); }
    EXPECT_EQ(result, ArchiveError::quota);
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

}  // namespace
}  // namespace sbk::edge::iec104
