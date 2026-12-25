// RL06 acceptance: bounded downloader staging, quota, identity/hash, interrupted-transfer
// retry-from-scratch and abandoned-package cleanup. Complements ota_staging_test.cpp.
#include <sbk_edge/platform/linux/ota_staging.hpp>
#include <sbk_edge/update/ota_ingress.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <filesystem>
#include <string>

namespace sbk::edge::platform::linux {
namespace {
using Error = StagingError;

class Clock final : public update::UpdateClock {
public:
    update::ClockPair value{1000, 1100};
    std::optional<update::ClockPair> now() const noexcept override { return value; }
};

// Counts bytes actually written to staging so a retry can be shown to restart from zero.
class CountingIo final : public StagingIo {
public:
    std::size_t written{};
    std::ptrdiff_t write(int fd, const char* b, std::size_t n) override {
        const auto r = StagingIo::write(fd, b, n);
        if (r > 0) { written += static_cast<std::size_t>(r); }
        return r;
    }
};

class Rl06Test : public ::testing::Test {
protected:
    void SetUp() override {
        bytes.assign(200000, 'r'); bytes[7] = 'Q';
        id.job[0] = 6; id.bytes = bytes.size(); unsigned count{};
        ASSERT_EQ(::EVP_Digest(bytes.data(), bytes.size(), id.sha256.data(), &count, ::EVP_sha256(), nullptr), 1);
        open(limits);
    }
    void open(StagingLimits value) {
        store.reset(); limits = value;
        auto result = open_artifact_staging(root.path, limits, io);
        ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.store); store = std::move(result.store);
    }
    update::UpdateWindow window() { return {clock, {1000, 1100}, 10000, 5, stop.get_token()}; }
    StagingResult stream_all() {
        return store->import_stream(id, window(), [&](const auto& sink) {
            constexpr std::size_t split = 65536;
            return sink({bytes.data(), split}) && sink({bytes.data() + split, bytes.size() - split});
        });
    }
    file_test::TempRoot root;
    StagingLimits limits{1024 * 1024, 2 * 1024 * 1024, 0};
    std::shared_ptr<CountingIo> io = std::make_shared<CountingIo>();
    std::unique_ptr<ArtifactStaging> store;
    ArtifactIdentity id;
    std::string bytes;
    Clock clock;
    std::stop_source stop;
};

TEST_F(Rl06Test, DeclaredSizeQuotaAndFreeSpaceAreRejectedBeforeAnyByteIsStaged) {
    auto oversize = id; oversize.bytes = limits.maximum_artifact_bytes + 1;
    EXPECT_EQ(store->import_stream(oversize, window(), [](const auto&) {
        ADD_FAILURE() << "oversize job must not start a transport"; return false; }).error, Error::invalid_input);
    EXPECT_FALSE(std::filesystem::exists(root.path / "incoming"));

    // Free-space reserve that cannot be met blocks the job before incoming is created.
    auto reserve = limits; reserve.reserve_free_bytes = 1ULL << 50U;
    open(reserve);
    EXPECT_EQ(store->import_stream(id, window(), [](const auto&) {
        ADD_FAILURE() << "no-space job must not start a transport"; return false; }).error, Error::no_space);
    EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
    EXPECT_EQ(io->written, 0U);

    // A producer that sends more than the declared size is refused and nothing is published.
    open(StagingLimits{1024 * 1024, 2 * 1024 * 1024, 0});
    const auto overrun = store->import_stream(id, window(), [&](const auto& sink) {
        std::string extra(bytes.size() + 1, 'x');
        return sink({extra.data(), extra.size()});
    });
    EXPECT_EQ(overrun.error, Error::limit);
    EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
}

TEST_F(Rl06Test, WrongHashOrTruncatedStreamNeverPublishesAndRetryStartsFromZero) {
    // A truncated but "successful" transport is not an artifact.
    const auto truncated = store->import_stream(id, window(), [&](const auto& sink) {
        return sink({bytes.data(), bytes.size() / 2});
    });
    EXPECT_NE(truncated.error, Error::none);
    EXPECT_FALSE(truncated.artifact);
    EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
    ASSERT_EQ(store->recover(window()), Error::none);

    // Interrupted after half: lost connection is reported and only incoming remains.
    io->written = 0;
    const auto interrupted = store->import_stream(id, window(), [&](const auto& sink) {
        EXPECT_TRUE(sink({bytes.data(), bytes.size() / 2}));
        return false;
    });
    EXPECT_EQ(interrupted.error, Error::transfer_interrupted);
    EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
    EXPECT_EQ(stream_all().error, Error::recovery_required);  // no implicit resume
    ASSERT_EQ(store->recover(window()), Error::none);
    EXPECT_FALSE(std::filesystem::exists(root.path / "incoming"));

    // Retry rewrites the full artifact from byte zero, then publishes the exact identity.
    io->written = 0;
    const auto retried = stream_all();
    ASSERT_EQ(retried.error, Error::none);
    ASSERT_TRUE(retried.artifact);
    EXPECT_EQ(retried.artifact->identity(), id);
    EXPECT_GE(io->written, bytes.size());
    EXPECT_EQ(retried.artifact->check(window()), Error::none);
}

TEST_F(Rl06Test, RecoveryRemovesAbandonedIncomingButNeverTouchesReadyOrLock) {
    // Abandoned partial package: removed on recover, root keeps owner.lock.
    const auto partial = store->import_stream(id, window(), [&](const auto& sink) {
        (void)sink({bytes.data(), 1000});
        return false;
    });
    EXPECT_EQ(partial.error, Error::transfer_interrupted);
    ASSERT_TRUE(std::filesystem::exists(root.path / "incoming"));
    ASSERT_EQ(store->recover(window()), Error::none);
    EXPECT_FALSE(std::filesystem::exists(root.path / "incoming"));
    EXPECT_TRUE(std::filesystem::exists(root.path / "owner.lock"));

    // A published artifact survives recover() and still verifies against its identity.
    auto ready = stream_all();
    ASSERT_EQ(ready.error, Error::none);
    ready.artifact.reset();
    EXPECT_EQ(store->recover(window()), Error::none);
    EXPECT_TRUE(std::filesystem::exists(root.path / "ready/artifact.raucb"));
    EXPECT_EQ(store->acquire(id, window()).error, Error::none);

    // Explicit discard returns the slot; a new job may then be staged.
    EXPECT_EQ(store->discard(id, window()), Error::none);
    EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
    EXPECT_EQ(stream_all().error, Error::none);
}

TEST(Rl06IngressBudgetTest, TransferBudgetAndStagingReserveStayWithinDocumentedBounds) {
    namespace ingress = sbk::edge::update::ingress;
    using std::chrono::seconds;
    EXPECT_EQ(ingress::transfer_budget(0), seconds(300));
    EXPECT_EQ(ingress::transfer_budget(ingress::maximum_bytes), seconds(3600));
    seconds previous{0};
    for (std::uint64_t mib = 0; mib <= 512; mib += 16) {
        const auto budget = ingress::transfer_budget(mib * 1024ULL * 1024ULL);
        EXPECT_GE(budget, previous);
        EXPECT_GE(budget, seconds(300));
        EXPECT_LE(budget, seconds(3600));
        previous = budget;
    }
    EXPECT_EQ(ingress::staging_reserve(0), 1ULL << 20U);
    EXPECT_EQ(ingress::staging_reserve(1ULL << 40U), 32ULL << 20U);
    EXPECT_EQ(ingress::staging_reserve(100ULL << 20U), (100ULL << 20U) / 20U);
}

}  // namespace
}  // namespace sbk::edge::platform::linux
