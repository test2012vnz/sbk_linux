#include "../registry_fixture.hpp"
#include <sbk_edge/platform/linux/runtime_identity.hpp>

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <barrier>
#include <cerrno>
#include <limits>
#include <thread>

namespace {
using namespace sbk::edge::test;
namespace linux_backend = sbk::edge::platform::linux;

TEST(RegistryStore, StatusRevisionChangesWithoutChangingTopologyOrPinnedView) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    HardwareRegistryStore store;
    auto update = initial_status(*registry, now);
    ASSERT_FALSE(store.publish_initial(registry, update, now));
    const auto old = store.acquire();
    ASSERT_NE(old, nullptr);
    update.lifecycle = RuntimeLifecycle::starting;
    ASSERT_FALSE(store.update_status(update, 1, now));
    auto running = progressed_status(*registry, now + 1ns);
    ASSERT_FALSE(store.update_status(running, 2, now + 1ns));
    const auto current = store.acquire(fixture.version);
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(current->status().revision(), 3);
    EXPECT_EQ(current->registry().version(), fixture.version);
    EXPECT_EQ(old->status().revision(), 1);
    EXPECT_EQ(old->status().lifecycle(), RuntimeLifecycle::created);
    EXPECT_EQ(&current->registry(), &old->registry());
    EXPECT_EQ(store.update_status(running, 2, now + 1ns), RegistryError::status_revision_conflict);
    EXPECT_EQ(store.publish_initial(registry, update, now), RegistryError::already_published);
}

TEST(RegistryStore, RejectsVersionMismatchTimeRegressionAndTerminalResurrection) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    auto now = MonotonicTime{} + 10s;
    HardwareRegistryStore store;
    auto update = initial_status(*registry, now);
    ASSERT_FALSE(store.publish_initial(registry, update, now));
    auto wrong = update;
    wrong.version.epoch.bytes[0] = 7;
    EXPECT_EQ(store.update_status(wrong, 1, now), RegistryError::registry_version_mismatch);
    EXPECT_EQ(store.acquire(wrong.version), nullptr);
    update.observed_at = now - 1ns;
    for (auto& status : update.resources) { status.observed_at = update.observed_at; }
    EXPECT_EQ(store.update_status(update, 1, now), RegistryError::invalid_status);
    update = initial_status(*registry, now);
    update.lifecycle = RuntimeLifecycle::stopping;
    ASSERT_FALSE(store.update_status(update, 1, now));
    update.lifecycle = RuntimeLifecycle::stopped;
    for (auto& status : update.resources) {
        if (status.health != ResourceHealth::not_applicable) { status.health = ResourceHealth::stopped; }
    }
    ASSERT_FALSE(store.update_status(update, 2, now));
    update = progressed_status(*registry, now);
    EXPECT_EQ(store.update_status(update, 3, now), RegistryError::invalid_status);
    EXPECT_EQ(store.acquire()->status().revision(), 3);
}

TEST(RegistryStore, PerResourceProgressCannotMoveBackOrDisappear) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    HardwareRegistryStore store;
    auto update = progressed_status(*registry, now);
    ASSERT_FALSE(store.publish_initial(registry, update, now));
    update.resources.front().last_progress_at = now - 1ns;
    EXPECT_EQ(store.update_status(update, 1, now), RegistryError::invalid_status);
    update.resources.front().health = ResourceHealth::failed;
    update.resources.front().reason = ResourceErrorCode::resource_unavailable;
    update.resources.front().last_progress_at.reset();
    update.lifecycle = RuntimeLifecycle::failed;
    EXPECT_EQ(store.update_status(update, 1, now), RegistryError::invalid_status);
}

TEST(RegistryStore, ClosingReleasesCurrentViewButPinnedMetadataNeverOwnsLease) {
    std::shared_ptr<const HardwareViewEnvelope> pinned;
    RegistryFixture fixture;
    TestClock clock;
    {
        const auto registry = fixture.registry();
        const auto* entry = registry->find_port("rs485_1");
        auto acquired = mock::MockResourceFactory(fixture.catalog).create(*entry->binding, {clock, clock.now() + 1s});
        ASSERT_TRUE(acquired.successful());
        HardwareRegistryStore store;
        const auto update = initial_status(*registry, clock.now());
        ASSERT_FALSE(store.publish_initial(registry, update, clock.now()));
        pinned = store.acquire();
        store.close();
        store.close();
        EXPECT_EQ(store.acquire(), nullptr);
        EXPECT_EQ(store.publish_initial(registry, update, clock.now()), RegistryError::store_closed);
        acquired.owner.reset();
        EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
    }
    fixture.catalog.reset();
    fixture.profile.reset();
    fixture.report.entries.clear();
    ASSERT_NE(pinned, nullptr);
    EXPECT_EQ(pinned->registry().find_port("rs485_1")->key.id, "rs485_1");
    EXPECT_EQ(pinned->status().revision(), 1);
}

TEST(RegistryStore, RestartEpochRejectsOldReference) {
    RegistryFixture first("lab-1rs485-1eth.hardware.json", 1);
    RegistryFixture second("lab-1rs485-1eth.hardware.json", 2);
    const auto registry = second.registry();
    HardwareRegistryStore store;
    TestClock clock;
    ASSERT_FALSE(store.publish_initial(registry, initial_status(*registry, clock.now()), clock.now()));
    EXPECT_EQ(store.acquire(first.version), nullptr);
    EXPECT_NE(store.acquire(second.version), nullptr);
}

TEST(RegistryStore, RevisionBoundariesDoNotWrap) {
    EXPECT_FALSE(next_status_revision(0));
    EXPECT_EQ(next_status_revision(1), 2);
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    EXPECT_EQ(next_status_revision(maximum - 1), maximum);
    EXPECT_FALSE(next_status_revision(maximum));
}

TEST(RegistryStore, ConcurrentWritersUsingSameRevisionHaveOneWinner) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    TestClock clock;
    HardwareRegistryStore store;
    const auto update = initial_status(*registry, clock.now());
    ASSERT_FALSE(store.publish_initial(registry, update, clock.now()));
    std::array<std::optional<RegistryError>, 2> results;
    std::barrier start(2);
    std::array<std::jthread, 2> writers;
    for (std::size_t i = 0; i < writers.size(); ++i) {
        writers[i] = std::jthread([&, i] { start.arrive_and_wait(); results[i] = store.update_status(update, 1, clock.now()); });
    }
    for (auto& writer : writers) { writer.join(); }
    EXPECT_EQ(std::count(results.begin(), results.end(), std::nullopt), 1);
    EXPECT_EQ(store.acquire()->status().revision(), 2);
}

TEST(RegistryStore, ConcurrentReadersAlwaysPinCoherentEnvelope) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    HardwareRegistryStore store;
    ASSERT_FALSE(store.publish_initial(registry, initial_status(*registry, now), now));
    std::atomic<bool> failed{false};
    std::barrier start(5);
    std::vector<std::jthread> threads;
    for (unsigned reader = 0; reader < 4; ++reader) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            std::uint64_t previous = 0;
            for (unsigned sample = 0; sample < 400; ++sample) {
                const auto view = store.acquire();
                if (!view || view->registry().version() != view->status().version() || view->status().revision() < previous) {
                    failed = true; continue;
                }
                const auto revision = view->status().revision();
                const auto expected_time = now + std::chrono::nanoseconds(static_cast<std::int64_t>(revision - 1));
                if (view->status().observed_at() != expected_time) { failed = true; }
                for (const auto& resource : view->status().resources()) {
                    if (resource.observed_at != expected_time) { failed = true; }
                }
                previous = revision;
            }
        });
    }
    threads.emplace_back([&] {
        start.arrive_and_wait();
        for (std::uint64_t i = 1; i <= 200; ++i) {
            const auto timestamp = now + std::chrono::nanoseconds(static_cast<std::int64_t>(i));
            if (store.update_status(initial_status(*registry, timestamp), i, timestamp)) { failed = true; }
        }
    });
    threads.clear();
    EXPECT_FALSE(failed.load());
    EXPECT_EQ(store.acquire()->status().revision(), 201);
}

class FakeEntropy final : public linux_backend::EntropySource {
public:
    explicit FakeEntropy(unsigned mode) : mode_(mode) {}
    linux_backend::EntropyReadResult read(std::span<std::uint8_t> bytes) const noexcept override {
        ++calls;
        if (mode_ == 0) { return {-1, EAGAIN}; }
        if (mode_ == 1) { return {-1, EINTR}; }
        if (mode_ == 2) { return {0, 0}; }
        if (mode_ == 3) { std::fill(bytes.begin(), bytes.end(), 0); return {static_cast<std::ptrdiff_t>(bytes.size()), 0}; }
        if (mode_ == 4) { return {1000, 0}; }
        if (mode_ == 5 && calls > 1) { return {-1, EIO}; }
        const auto count = std::min<std::size_t>(8, bytes.size());
        std::fill_n(bytes.begin(), count, 7);
        return {static_cast<std::ptrdiff_t>(count), 0};
    }
    mutable unsigned calls{};
private:
    unsigned mode_;
};

class EpochFailureTest : public testing::TestWithParam<unsigned> {};
TEST_P(EpochFailureTest, EntropyFailureNeverProducesFallbackIdentity) {
    auto source = std::make_shared<FakeEntropy>(GetParam());
    linux_backend::LinuxRuntimeEpochProvider provider(source);
    TestClock clock;
    const auto result = provider.create({clock, clock.now() + 1s});
    EXPECT_FALSE(result.successful());
    EXPECT_FALSE(result.epoch);
    EXPECT_TRUE(result.error);
    EXPECT_LE(source->calls, 32);
}
INSTANTIATE_TEST_SUITE_P(UnavailableInterruptedEmptyZeroOversizedAndPartial, EpochFailureTest, testing::Range(0U, 6U));

TEST(RuntimeEpoch, PartialReadsAreCombinedAndDeadlineCancellationAreRespected) {
    auto source = std::make_shared<FakeEntropy>(6);
    linux_backend::LinuxRuntimeEpochProvider provider(source);
    TestClock clock;
    auto result = provider.create({clock, clock.now() + 1s});
    ASSERT_TRUE(result.successful());
    EXPECT_EQ(source->calls, 2);
    EXPECT_TRUE(std::all_of(result.epoch->bytes.begin(), result.epoch->bytes.end(), [](auto byte) { return byte == 7; }));
    EXPECT_EQ(provider.create({clock, clock.now()}).error, EpochError::deadline_exceeded);
    EXPECT_EQ(provider.create({clock, MonotonicTime::max()}).error, EpochError::invalid_operation);
    std::stop_source stop;
    stop.request_stop();
    EXPECT_EQ(provider.create({clock, clock.now() + 1s, stop.get_token()}).error, EpochError::cancelled);
    EXPECT_EQ(source->calls, 2);
}

TEST(RuntimeEpoch, OSProviderCreatesNonzeroIndependentEpochs) {
    SteadyClock clock;
    linux_backend::LinuxRuntimeEpochProvider provider;
    const auto first = provider.create({clock, clock.now() + 1s});
    const auto second = provider.create({clock, clock.now() + 1s});
    ASSERT_TRUE(first.successful());
    ASSERT_TRUE(second.successful());
    EXPECT_NE(first.epoch, second.epoch);
}
}  // namespace
