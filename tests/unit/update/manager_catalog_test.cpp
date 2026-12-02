#include <sbk_edge/update/development/manager_catalog.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <atomic>
#include <functional>
#include <thread>
#include <sys/stat.h>

namespace {
using namespace sbk::edge;
using namespace update::development;
using namespace std::chrono_literals;
namespace mc = ipc::manager_config;
using Clock = std::chrono::steady_clock;
ipc::Uuid cid(unsigned char n) { ipc::Uuid out{}; out.back() = n; return out; }
class SourceClock final : public platform::linux::HostClockSource {
public:
    std::atomic<std::int64_t> suspend_ns{};
    std::atomic<std::uint64_t> namespace_delta{};
    std::function<void()> owner_sample_hook;
    mutable std::atomic<bool> hook_failed{};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        // Only the test's capture owner may invoke this hook. The transport
        // clock also samples concurrently and must never access its callback.
        if (std::this_thread::get_id() == owner_thread && owner_sample_hook) {
            try { owner_sample_hook(); } catch (...) { hook_failed.store(true); return {}; }
        }
        auto s = real.sample(); if (s) { s->boottime_ns += suspend_ns.load(); s->namespace_inode += namespace_delta.load(); } return s;
    }
private:
    platform::linux::LinuxHostClock real;
    const std::thread::id owner_thread = std::this_thread::get_id();
};
class SourceHandler final : public mc::Handler {
public:
    std::atomic<unsigned char> producer{10};
    std::array<std::atomic<std::uint64_t>, 3> sequences{};
    std::atomic<bool> frozen{}, wrong_hardware{}, partial{};
    std::atomic<bool> time_partial{}, time_frozen{}, time_wrong_hardware{};
    std::atomic<std::int64_t> time_offset_ns{};
    std::array<std::atomic<int>, 3> delay_ms{};
    std::atomic<unsigned> calls{};
    std::atomic<std::shared_ptr<const mc::ArchiveCatalogData>> archive;
    std::atomic<int> archive_delay_ms{};
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
    std::optional<mc::Payload> handle(const mc::RequestContext& context, const mc::Payload& payload) override {
        ++calls;
        if (std::holds_alternative<mc::ArchiveCatalogQuery>(payload)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(archive_delay_ms.load()));
            const auto value = archive.load();
            return value ? mc::Payload{mc::ArchiveCatalogReply{*value}} : mc::Payload{mc::Error{ipc::ErrorCode::view_unavailable}};
        }
        const auto* query = std::get_if<mc::GetConfigCatalog>(&payload);
        if (!query) { return mc::Error{ipc::ErrorCode::bad_request}; }
        const std::size_t index = query->owner == mc::CatalogOwner::primary ? 0 : query->owner == mc::CatalogOwner::polling ? 1 : 2;
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms[index].load()));
        if (partial.load() && index == 1) { return mc::Error{ipc::ErrorCode::view_unavailable}; }
        if (index == 2 && time_partial.load()) { return mc::Error{ipc::ErrorCode::view_unavailable}; }
        const auto sequence = frozen.load() || (index == 2 && time_frozen.load()) ? sequences[index].load() : ++sequences[index];
        if (index == 2) {
            return mc::ConfigCatalog{query->owner, cid(static_cast<unsigned char>(producer.load() + index)), sequence, context.now_ns + time_offset_ns.load(),
                {cid(5), "time-policy-v1", cid(6), 1, cid(7)}, time_wrong_hardware.load() ? ipc::ProfileHash{99} : ipc::ProfileHash{9},
                {8}, 2, 3, {{"time.json", "sbk.config.time", "1"}}};
        }
        return mc::ConfigCatalog{query->owner, cid(static_cast<unsigned char>(producer.load() + index)), sequence, context.now_ns,
            {cid(5), index ? "polling" : "site", cid(6), 1, cid(7)}, wrong_hardware.load() ? ipc::ProfileHash{99} : ipc::ProfileHash{9},
            {8}, 1, 2, {{index ? "devices.json" : "site.json", index ? "sbk.polling" : "sbk.site", "1"}}};
    }
};
class ManagerCatalogReader : public ::testing::Test {
protected:
    file_test::TempRoot endpoint, keys;
    struct Mask { mode_t old{::umask(0177)}; ~Mask() { ::umask(old); } } mask;
    std::shared_ptr<SourceHandler> handler = std::make_shared<SourceHandler>();
    std::shared_ptr<SourceClock> clock = std::make_shared<SourceClock>();
    std::unique_ptr<mc::Server> server;
    void SetUp() override { for (auto* name : {"server", "catalog"}) { ipc::create_lab_keypair(keys.path, name); } }
    void start(bool enabled = true, bool archive = false, bool time_policy = false, ipc::ResourceProfile profile = ipc::ResourceProfile::standard) {
        mc::ServerOptions settings{endpoint.path, keys.path / "server.secret", {{keys.path / "catalog.public", "catalog", static_cast<unsigned>(mc::Role::catalog_reader)}}, handler, {}, "test"};
        settings.enable_config_catalog = enabled; settings.enable_archive_catalog = archive;
        settings.enable_time_policy_catalog = time_policy;
        settings.resource_profile = profile;
        server = std::make_unique<mc::Server>(settings); server->start();
    }
    std::unique_ptr<ManagerCatalogClient> reader(bool archive = false, bool time_policy = false) {
        if (!server) { start(true, archive, time_policy); }
        return std::make_unique<ManagerCatalogClient>(mc::ClientOptions{endpoint.path, keys.path / "catalog.secret", keys.path / "catalog.public", keys.path / "server.public", clock, {}}, ipc::ProfileHash{9}, CatalogRequirements{archive, time_policy});
    }
    mc::ArchiveCatalogData archive_sample(std::uint64_t sequence = 1) {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        return {cid(30), sequence, now, now + 400'000'000, {9}, cid(31), 4660, 1, mc::ArchiveLineageMetadata{1, cid(32), mc::ArchiveOrigin::created, {}}};
    }
};
TEST_F(ManagerCatalogReader, ActualTransportRetainsBothSourceProgressAndOriginalWindow) {
    auto client = reader(); const auto begin = Clock::now(); auto first = client->capture(begin + 500ms);
    ASSERT_TRUE(first.catalog); EXPECT_EQ(first.failure, CatalogReadFailure::none);
    EXPECT_LT(first.catalog->captured_ns, first.catalog->valid_until_ns);
    EXPECT_LE(first.catalog->valid_until_ns, std::chrono::duration_cast<std::chrono::nanoseconds>((begin + 500ms).time_since_epoch()).count());
    EXPECT_EQ(first.catalog->owners[0].owner, mc::CatalogOwner::primary); EXPECT_EQ(first.catalog->owners[1].owner, mc::CatalogOwner::polling);
    const auto again = client->capture(Clock::now() + 2s); ASSERT_TRUE(again.catalog);
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(again.catalog->owners[i].producer, first.catalog->owners[i].producer);
        EXPECT_GT(again.catalog->owners[i].sequence, first.catalog->owners[i].sequence);
        EXPECT_GE(again.catalog->owners[i].sampled_ns, first.catalog->owners[i].sampled_ns);
    }
}
TEST_F(ManagerCatalogReader, LowMemoryUsesOneSessionPerPrincipalAndOneClientCanServeSequentialConsumers) {
    start(true, false, false, ipc::ResourceProfile::low_memory_256_mib);
    auto first = reader(); ASSERT_TRUE(first->capture(Clock::now() + 500ms).catalog);
    const auto before = handler->calls.load(); auto duplicate = reader();
    EXPECT_FALSE(duplicate->capture(Clock::now() + 500ms).catalog); EXPECT_EQ(handler->calls.load(), before);
    EXPECT_TRUE(first->capture(Clock::now() + 500ms).catalog); EXPECT_GT(handler->calls.load(), before);
}
TEST_F(ManagerCatalogReader, RequiredArchiveKeepsEqualSampleWindowWithoutPartialOrRenewal) {
    const auto sample = archive_sample(); handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(sample)); auto client = reader(true);
    const auto first = client->capture(Clock::now() + 2s); ASSERT_TRUE(first.catalog); ASSERT_TRUE(first.catalog->archive);
    EXPECT_EQ(*first.catalog->archive, sample); EXPECT_LE(first.catalog->valid_until_ns, sample.valid_until_ns);
    const auto again = client->capture(Clock::now() + 2s); ASSERT_TRUE(again.catalog); ASSERT_TRUE(again.catalog->archive);
    EXPECT_EQ(*again.catalog->archive, sample); EXPECT_LE(again.catalog->valid_until_ns, first.catalog->valid_until_ns);
}
TEST_F(ManagerCatalogReader, MissingOrLegacyArchiveCannotReturnConfigOnlySuccess) {
    auto client = reader(true); EXPECT_FALSE(client->capture(Clock::now() + 2s).catalog);
    auto legacy = archive_sample(); legacy.lineage.reset(); handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(legacy));
    const auto result = client->capture(Clock::now() + 2s); EXPECT_FALSE(result.catalog); EXPECT_EQ(result.failure, CatalogReadFailure::unverified);
    auto wrong = archive_sample(); wrong.hardware = {99}; handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(wrong));
    EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::invalid);
}
TEST_F(ManagerCatalogReader, RequiredArchiveFeatureCannotDowngradeToOldServer) {
    start(); auto client = reader(true); EXPECT_FALSE(client->capture(Clock::now() + 2s).catalog); EXPECT_EQ(handler->calls.load(), 0U);
}
TEST_F(ManagerCatalogReader, ArchiveSequenceCannotChangeWindowWithoutFreshProgress) {
    auto sample = archive_sample(); handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(sample)); auto client = reader(true);
    ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog); ++sample.valid_until_ns; handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(sample));
    EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::progress);
    sample = archive_sample(2); handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(sample)); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog);
}
TEST_F(ManagerCatalogReader, ThirdArchiveReadUsesSameOriginalDeadline) {
    handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(archive_sample()));
    handler->delay_ms[0].store(100); handler->delay_ms[1].store(100); handler->archive_delay_ms.store(350); auto client = reader(true);
    const auto begin = Clock::now(); const auto result = client->capture(begin + 5s);
    EXPECT_FALSE(result.catalog); EXPECT_EQ(result.failure, CatalogReadFailure::expired); EXPECT_LT(Clock::now() - begin, 900ms);
}
TEST_F(ManagerCatalogReader, SequenceReplayCannotAcquireFreshnessFromNewHeader) {
    auto client = reader(); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog); handler->frozen.store(true);
    const auto replay = client->capture(Clock::now() + 2s); EXPECT_FALSE(replay.catalog); EXPECT_EQ(replay.failure, CatalogReadFailure::progress);
    handler->frozen.store(false); EXPECT_TRUE(client->capture(Clock::now() + 2s).catalog);
}
TEST_F(ManagerCatalogReader, NewProducerMayRestartItsSequenceWithPersistentVersion) {
    auto client = reader(); const auto first = client->capture(Clock::now() + 2s); ASSERT_TRUE(first.catalog);
    handler->producer.store(20); for (auto& sequence : handler->sequences) { sequence.store(0); }
    const auto next = client->capture(Clock::now() + 2s); ASSERT_TRUE(next.catalog);
    for (std::size_t i = 0; i < 2; ++i) { EXPECT_NE(first.catalog->owners[i].producer, next.catalog->owners[i].producer); EXPECT_EQ(first.catalog->owners[i].current, next.catalog->owners[i].current); }
}
TEST_F(ManagerCatalogReader, MissingSecondOwnerNeverReturnsPriorOrPartialCatalog) {
    auto client = reader(); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog); handler->partial.store(true);
    const auto partial = client->capture(Clock::now() + 2s); EXPECT_FALSE(partial.catalog); EXPECT_NE(partial.failure, CatalogReadFailure::none);
    handler->partial.store(false); EXPECT_TRUE(client->capture(Clock::now() + 2s).catalog);
}
TEST_F(ManagerCatalogReader, ManagerRestartBetweenTwoReadsCannotProduceMixedServerCatalog) {
    auto client = reader(); bool swapped{};
    clock->owner_sample_hook = [&] {
        // The owner samples its clock after the first reply, before polling.
        // Restart the actual socket server at that point, preserving its key.
        if (!swapped && handler->calls.load() == 1) {
            swapped = true; server->stop(); server.reset(); start();
        }
    };
    const auto result = client->capture(Clock::now() + 2s);
    clock->owner_sample_hook = {};
    EXPECT_TRUE(swapped); EXPECT_FALSE(clock->hook_failed.load());
    EXPECT_FALSE(result.catalog); EXPECT_NE(result.failure, CatalogReadFailure::none);
}
TEST_F(ManagerCatalogReader, ExpectedHardwareAndFeatureAreRequired) {
    auto client = reader(); handler->wrong_hardware.store(true);
    const auto wrong = client->capture(Clock::now() + 2s); EXPECT_FALSE(wrong.catalog); EXPECT_EQ(wrong.failure, CatalogReadFailure::invalid);
}
TEST_F(ManagerCatalogReader, DisabledFeatureCannotCreateCatalog) {
    start(false); auto client = reader(); EXPECT_FALSE(client->capture(Clock::now() + 2s).catalog); EXPECT_EQ(handler->calls.load(), 0U);
}
TEST_F(ManagerCatalogReader, TwoReadsShareOneDeadlineInsteadOfRenewingForSecondOwner) {
    auto client = reader(); handler->delay_ms[0].store(250); handler->delay_ms[1].store(350);
    const auto begin = Clock::now(); const auto result = client->capture(begin + 5s);
    EXPECT_FALSE(result.catalog); EXPECT_EQ(result.failure, CatalogReadFailure::expired); EXPECT_LT(Clock::now() - begin, 900ms);
}
TEST_F(ManagerCatalogReader, CancelledExpiredAndStoppedCallsDoNotReturnCachedSuccess) {
    auto client = reader(); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog); const auto calls = handler->calls.load();
    std::stop_source source; source.request_stop();
    EXPECT_EQ(client->capture(Clock::now() + 2s, source.get_token()).failure, CatalogReadFailure::cancelled);
    EXPECT_EQ(client->capture(Clock::now() - 1ms).failure, CatalogReadFailure::expired);
    client->stop(); EXPECT_FALSE(client->capture(Clock::now() + 2s).catalog); EXPECT_EQ(handler->calls.load(), calls);
}
TEST_F(ManagerCatalogReader, ClockNamespaceChangeLatchesAcrossNewRequests) {
    auto client = reader(); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog); clock->namespace_delta.store(1);
    EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::clock);
    clock->namespace_delta.store(0); EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::clock);
}
TEST_F(ManagerCatalogReader, SuspendOffsetChangeCannotReusePreviousBootClockAdmission) {
    auto client = reader(); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog); clock->suspend_ns.store(10'000'000);
    EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::clock);
    clock->suspend_ns.store(0); EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::clock);
}
TEST_F(ManagerCatalogReader, RequiredTimePolicyIsSeparateFromLegacyOwnersAndKeepsSourceProgress) {
    auto client = reader(false, true); const auto begin = Clock::now();
    const auto first = client->capture(begin + 500ms); ASSERT_TRUE(first.catalog); ASSERT_TRUE(first.catalog->time_policy);
    EXPECT_EQ(first.catalog->owners[0].owner, mc::CatalogOwner::primary); EXPECT_EQ(first.catalog->owners[1].owner, mc::CatalogOwner::polling);
    EXPECT_EQ(first.catalog->time_policy->current.binding, "time-policy-v1");
    EXPECT_LE(first.catalog->valid_until_ns, first.catalog->time_policy->sampled_ns + 500'000'000);
    EXPECT_LE(first.catalog->valid_until_ns, std::chrono::duration_cast<std::chrono::nanoseconds>((begin + 500ms).time_since_epoch()).count());
    const auto again = client->capture(Clock::now() + 2s); ASSERT_TRUE(again.catalog); ASSERT_TRUE(again.catalog->time_policy);
    EXPECT_GT(again.catalog->time_policy->sequence, first.catalog->time_policy->sequence);
    EXPECT_EQ(again.catalog->time_policy->producer, first.catalog->time_policy->producer);
}
TEST_F(ManagerCatalogReader, RequiredTimeFeatureCannotDowngradeToConfigOnlyServer) {
    start(); auto client = reader(false, true);
    EXPECT_FALSE(client->capture(Clock::now() + 2s).catalog); EXPECT_EQ(handler->calls.load(), 0U);
}
TEST_F(ManagerCatalogReader, MissingTimePolicyNeverReturnsPriorOrPartialSuccess) {
    auto client = reader(false, true); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog);
    handler->time_partial.store(true); EXPECT_FALSE(client->capture(Clock::now() + 2s).catalog);
    handler->time_partial.store(false); handler->time_wrong_hardware.store(true);
    EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::invalid);
    handler->time_wrong_hardware.store(false); EXPECT_TRUE(client->capture(Clock::now() + 2s).catalog);
}
TEST_F(ManagerCatalogReader, TimeSequenceReplayAndBackwardSampleCannotBorrowNewHeaderFreshness) {
    auto client = reader(false, true); ASSERT_TRUE(client->capture(Clock::now() + 2s).catalog);
    handler->time_frozen.store(true); EXPECT_EQ(client->capture(Clock::now() + 2s).failure, CatalogReadFailure::progress);
    handler->time_frozen.store(false); EXPECT_TRUE(client->capture(Clock::now() + 2s).catalog);
    handler->time_offset_ns.store(-100'000'000);
    // Older than this request is already rejected by wire reply correlation,
    // before the typed reader sees a payload. That transport fault resets its
    // session; an immediate recovery call must not assume there is no backoff.
    const auto backward = client->capture(Clock::now() + 2s);
    EXPECT_FALSE(backward.catalog); EXPECT_EQ(backward.failure, CatalogReadFailure::unavailable);
}
TEST_F(ManagerCatalogReader, ManagerRestartBeforeTimeReadCannotMixThreeOwners) {
    auto client = reader(false, true); bool swapped{};
    clock->owner_sample_hook = [&] {
        if (!swapped && handler->calls.load() == 2) {
            swapped = true; server->stop(); server.reset(); start(true, false, true);
        }
    };
    const auto result = client->capture(Clock::now() + 2s); clock->owner_sample_hook = {};
    EXPECT_TRUE(swapped); EXPECT_FALSE(clock->hook_failed.load()); EXPECT_FALSE(result.catalog);
}
TEST_F(ManagerCatalogReader, AllFourRequiredSourcesShareOriginalDeadline) {
    handler->archive.store(std::make_shared<const mc::ArchiveCatalogData>(archive_sample()));
    auto client = reader(true, true); const auto ready = client->capture(Clock::now() + 2s);
    ASSERT_TRUE(ready.catalog); EXPECT_TRUE(ready.catalog->time_policy); EXPECT_TRUE(ready.catalog->archive);
    handler->delay_ms[0].store(80); handler->delay_ms[1].store(80); handler->delay_ms[2].store(120); handler->archive_delay_ms.store(300);
    const auto begin = Clock::now();
    const auto result = client->capture(begin + 5s); EXPECT_FALSE(result.catalog);
    EXPECT_EQ(result.failure, CatalogReadFailure::expired); EXPECT_LT(Clock::now() - begin, 900ms);
}
TEST_F(ManagerCatalogReader, OptionalLegacyReadDoesNotFetchTimePolicyFromEnabledServer) {
    start(true, false, true); auto client = reader(); const auto result = client->capture(Clock::now() + 2s);
    ASSERT_TRUE(result.catalog); EXPECT_FALSE(result.catalog->time_policy); EXPECT_EQ(handler->sequences[2].load(), 0U);
}
}
