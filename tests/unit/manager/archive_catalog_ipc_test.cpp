#include <sbk_edge/manager/archive_catalog_ipc.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <stdexcept>
#ifdef SBK_EDGE_TEST_IEC104_ARCHIVE
#include <sbk_edge/iec104/evn_archive_worker.hpp>
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace {
using namespace sbk::edge;
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;
ipc::Uuid bid(std::uint8_t n) { ipc::Uuid value{}; value.back() = n; return value; }
mc::ArchiveCatalogQuery pull(std::optional<ipc::Uuid> producer = {}, std::optional<ipc::Uuid> branch = {}) { return {mc::GetArchiveCatalog{producer, branch}}; }
bool bridge_error(const std::optional<mc::Payload>& value, ipc::ErrorCode expected) {
    const auto* error = value ? std::get_if<mc::Error>(&*value) : nullptr; return error && error->code == expected;
}
const mc::ArchiveCatalogData* bridge_data(const std::optional<mc::Payload>& value) {
    const auto* reply = value ? std::get_if<mc::ArchiveCatalogReply>(&*value) : nullptr;
    return reply ? std::get_if<mc::ArchiveCatalogData>(&reply->result) : nullptr;
}
bool bridge_ack(const std::optional<mc::Payload>& value) {
    const auto* reply = value ? std::get_if<mc::ArchiveCatalogReply>(&*value) : nullptr;
    return reply && std::holds_alternative<mc::ArchiveCatalogAck>(reply->result);
}
class ArchiveCatalogBridge : public ::testing::Test {
protected:
    std::int64_t now = 1'000'000'000;
    bool publisher_allowed{true}, reader_allowed{true}, throwing{};
    unsigned publisher_checks{}, reader_checks{};
    std::function<void()> publisher_hook, reader_hook;
    std::shared_ptr<mc::Handler> adapter;
    void SetUp() override {
        adapter = manager::make_archive_catalog_ipc_adapter({{9}, bid(2), 4660, "publisher",
            [this](std::string_view name) { ++publisher_checks; if (publisher_hook) { publisher_hook(); } if (throwing) { throw std::runtime_error("policy"); } return publisher_allowed && name == "publisher"; },
            [this](std::string_view name) { ++reader_checks; if (reader_hook) { reader_hook(); } return reader_allowed && name == "reader"; },
            [this] { return now; }, {}});
    }
    mc::RequestContext context(std::string_view name = "publisher", std::uint8_t session = 1, std::int64_t window = 100'000'000) const {
        return {name, bid(session), bid(99), now, now + window};
    }
    mc::ArchiveCatalogData data(std::uint64_t sequence = 1, std::uint8_t producer = 7) const {
        return {bid(producer), sequence, now - 1000, now + 400'000'000, {9}, bid(2), 4660, 1,
            mc::ArchiveLineageMetadata{1, bid(8), mc::ArchiveOrigin::created, {}}};
    }
    std::optional<mc::Payload> publish(const mc::ArchiveCatalogData& value, std::uint8_t session = 1) { return adapter->handle(context("publisher", session), mc::ArchiveCatalogQuery{value}); }
    std::optional<mc::Payload> read(mc::ArchiveCatalogQuery query = pull()) { return adapter->handle(context("reader", 2), query); }
};
TEST_F(ArchiveCatalogBridge, KeepsOriginalProgressAndNarrowsWindowToFirstPublishDeadline) {
    const auto source = data(); const auto deadline = context().deadline_ns;
    ASSERT_TRUE(bridge_ack(publish(source))); const auto first = read(); const auto* projected = bridge_data(first); ASSERT_TRUE(projected);
    EXPECT_EQ(projected->producer, source.producer); EXPECT_EQ(projected->sequence, source.sequence); EXPECT_EQ(projected->sampled_ns, source.sampled_ns);
    EXPECT_EQ(projected->valid_until_ns, deadline); EXPECT_EQ(projected->lineage, source.lineage);
    now += 50'000'000; ASSERT_TRUE(bridge_ack(publish(source))); const auto repeated = read(); ASSERT_TRUE(bridge_data(repeated));
    EXPECT_EQ(*bridge_data(repeated), *projected);
    now = deadline + 1; adapter->tick(now); EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
    ASSERT_TRUE(bridge_ack(publish(source))); EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable)); // duplicate cannot restore validity
    const auto fresh = data(2); ASSERT_TRUE(bridge_ack(publish(fresh))); const auto recovered = read(); ASSERT_TRUE(bridge_data(recovered));
    EXPECT_EQ(bridge_data(recovered)->sequence, 2U); EXPECT_GT(bridge_data(recovered)->sampled_ns, projected->sampled_ns);
}
TEST_F(ArchiveCatalogBridge, ExpiryDoesNotEraseHighWaterOrAllowCounterAndTimestampReplay) {
    const auto source = data(5); ASSERT_TRUE(bridge_ack(publish(source))); now += 100'000'001; adapter->tick(now);
    auto replay = data(4); EXPECT_TRUE(bridge_error(publish(replay), ipc::ErrorCode::view_changed));
    replay = source; replay.valid_until_ns += 1; EXPECT_TRUE(bridge_error(publish(replay), ipc::ErrorCode::view_changed));
    replay = source; replay.sequence = 6; EXPECT_TRUE(bridge_error(publish(replay), ipc::ErrorCode::view_changed));
    const auto fresh = data(6); ASSERT_TRUE(bridge_ack(publish(fresh))); ASSERT_TRUE(bridge_data(read()));
}
TEST_F(ArchiveCatalogBridge, LiveSessionAndProducerCannotBeTakenOverAndLateOldProducerCannotReturn) {
    const auto first = data(); ASSERT_TRUE(bridge_ack(publish(first))); now += 1000;
    EXPECT_TRUE(bridge_error(publish(data(2), 3), ipc::ErrorCode::busy));
    EXPECT_TRUE(bridge_error(publish(data(1, 9), 3), ipc::ErrorCode::busy));
    now += 100'000'000; const auto next = data(1, 9); ASSERT_TRUE(bridge_ack(publish(next, 3)));
    EXPECT_TRUE(bridge_error(read(pull(first.producer)), ipc::ErrorCode::view_changed));
    now += 100'000'001; EXPECT_TRUE(bridge_error(publish(first), ipc::ErrorCode::view_changed));
}
TEST_F(ArchiveCatalogBridge, BindingAndSameProducerLineageChangesCannotProduceSuccess) {
    const auto source = data(); ASSERT_TRUE(bridge_ack(publish(source)));
    auto changed = data(2); changed.hardware = {10}; EXPECT_TRUE(bridge_error(publish(changed), ipc::ErrorCode::view_changed));
    EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
    now += 1000; changed = data(2); ASSERT_TRUE(bridge_ack(publish(changed)));
    now += 1000; changed = data(3); changed.lineage->branch = bid(55);
    EXPECT_TRUE(bridge_error(publish(changed), ipc::ErrorCode::view_changed)); EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
}
TEST_F(ArchiveCatalogBridge, PolicyRevocationAndExceptionRequireFreshProgressBeforeVisibleAgain) {
    const auto source = data(); ASSERT_TRUE(bridge_ack(publish(source)));
    reader_allowed = false; EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::forbidden)); reader_allowed = true;
    publisher_allowed = false; EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
    publisher_allowed = true; ASSERT_TRUE(bridge_ack(publish(source))); EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
    now += 1000; ASSERT_TRUE(bridge_ack(publish(data(2)))); throwing = true; EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::internal));
    throwing = false; EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
    now += 1000; ASSERT_TRUE(bridge_ack(publish(data(3)))); ASSERT_TRUE(bridge_data(read()));
    EXPECT_TRUE(bridge_error(adapter->handle(context("intruder"), mc::ArchiveCatalogQuery{data(4)}), ipc::ErrorCode::forbidden));
    ASSERT_TRUE(bridge_data(read()));
}
TEST_F(ArchiveCatalogBridge, FinalPolicyAndOwnerExpiryAreRecheckedBeforeCommitOrRead) {
    publisher_hook = [this] { if (publisher_checks == 2) { now += 200'000'000; } };
    EXPECT_TRUE(bridge_error(publish(data()), ipc::ErrorCode::deadline_expired)); publisher_hook = {};
    EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable));
    ASSERT_TRUE(bridge_ack(publish(data()))); const auto expiry = context().deadline_ns;
    reader_checks = 0; reader_hook = [this, expiry] { if (reader_checks == 2) { now = expiry + 1; } };
    EXPECT_TRUE(bridge_error(adapter->handle(context("reader", 2, 500'000'000), pull()), ipc::ErrorCode::view_unavailable));
}
TEST_F(ArchiveCatalogBridge, ClockRegressionLatchesAndCloseDropsAllCachedMetadata) {
    ASSERT_TRUE(bridge_ack(publish(data()))); --now; EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::clock_domain_mismatch));
    now += 1000; EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::clock_domain_mismatch));
    adapter->closed(); EXPECT_TRUE(bridge_error(read(), ipc::ErrorCode::view_unavailable)); ASSERT_TRUE(bridge_ack(publish(data())));
}
TEST_F(ArchiveCatalogBridge, LegacyIsExplicitMetadataAndBranchCasDoesNotMatchIt) {
    auto legacy = data(); legacy.lineage.reset(); ASSERT_TRUE(bridge_ack(publish(legacy)));
    const auto result = read(); ASSERT_TRUE(bridge_data(result)); EXPECT_FALSE(bridge_data(result)->lineage);
    EXPECT_TRUE(bridge_error(read(pull({}, bid(8))), ipc::ErrorCode::view_changed));
}
TEST_F(ArchiveCatalogBridge, RejectsInvalidContextAndMetadataWithoutGrantingAuthority) {
    auto bad = context(); bad.transport_session = {}; EXPECT_TRUE(bridge_error(adapter->handle(bad, pull()), ipc::ErrorCode::bad_request));
    bad = context(); bad.deadline_ns = now; EXPECT_TRUE(bridge_error(adapter->handle(bad, pull()), ipc::ErrorCode::deadline_expired));
    bad = context(); bad.deadline_ns = now + ipc::limits::max_ttl_ns + 1; EXPECT_TRUE(bridge_error(adapter->handle(bad, pull()), ipc::ErrorCode::bad_request));
    auto invalid = data(); invalid.data_schema = 2; EXPECT_TRUE(bridge_error(publish(invalid), ipc::ErrorCode::bad_request));
    invalid = data(); invalid.valid_until_ns = now; EXPECT_TRUE(bridge_error(publish(invalid), ipc::ErrorCode::deadline_expired));
}
class ArchiveFallback final : public mc::Handler {
public:
    unsigned calls{}, ticks{}, closes{};
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload&) override { ++calls; return mc::Error{ipc::ErrorCode::view_unavailable}; }
    void tick(std::int64_t) override { ++ticks; }
    void closed() noexcept override { ++closes; }
};
TEST(ArchiveCatalogAdapter, ForwardsOtherOperationsAndLifecycleWithoutArchiveAuthority) {
    auto fallback = std::make_shared<ArchiveFallback>();
    auto adapter = manager::make_archive_catalog_ipc_adapter({{9}, bid(2), 4660, "publisher",
        [](std::string_view) { return false; }, [](std::string_view) { return false; }, {}, fallback});
    const mc::RequestContext context{"observer", bid(1), bid(2), 1, 2};
    EXPECT_TRUE(bridge_error(adapter->handle(context, mc::GetOwnerStatus{}), ipc::ErrorCode::view_unavailable));
    adapter->tick(100); adapter->closed(); EXPECT_EQ(fallback->calls, 1U); EXPECT_EQ(fallback->ticks, 1U); EXPECT_EQ(fallback->closes, 1U);
}
TEST(ArchiveCatalogAdapter, MissingTrustedBindingAndPolicyCannotCreateAdapter) {
    EXPECT_THROW((void)manager::make_archive_catalog_ipc_adapter({}), std::invalid_argument);
    manager::ArchiveCatalogIpcOptions options{{9}, bid(2), 4660, "publisher", {}, [](std::string_view) { return true; }, {}, {}};
    EXPECT_THROW((void)manager::make_archive_catalog_ipc_adapter(options), std::invalid_argument);
}

#ifdef SBK_EDGE_TEST_IEC104_ARCHIVE
class WorkerIds final : public iec104::ArchiveLineageSource {
    std::optional<iec104::ArchiveLineageId> create() override { return bid(8); }
};
class WorkerGate final {
public:
    std::optional<std::uint64_t> now() {
        std::unique_lock lock(mutex); if (armed) { entered = true; wake.notify_all(); wake.wait(lock, [&] { return !armed; }); }
        return 1'788'393'600'000;
    }
    bool arm() { std::unique_lock lock(mutex); armed = true; return wake.wait_for(lock, 1s, [&] { return entered; }); }
    void release() { std::lock_guard lock(mutex); armed = false; wake.notify_all(); }
private:
    std::mutex mutex; std::condition_variable wake; bool armed{}, entered{};
};
struct ReleaseWorker { std::shared_ptr<WorkerGate> gate; ~ReleaseWorker() { gate->release(); } };
struct RealBridge {
    file_test::TempRoot endpoint, keys, database;
    struct Mask { mode_t old{::umask(0177)}; ~Mask() { ::umask(old); } } mask;
    std::shared_ptr<mc::Handler> adapter = manager::make_archive_catalog_ipc_adapter({{9}, bid(2), 4660, "publisher",
        [](std::string_view p) { return p == "publisher"; }, [](std::string_view p) { return p == "reader"; }, {}, {}});
    RealBridge() { for (const auto* name : {"server", "publisher", "reader"}) { ipc::create_lab_keypair(keys.path, name); } }
    mc::ServerOptions server() const {
        mc::ServerOptions options{endpoint.path, keys.path / "server.secret",
            {{keys.path / "publisher.public", "publisher", static_cast<unsigned>(mc::Role::archive_publisher)},
             {keys.path / "reader.public", "reader", static_cast<unsigned>(mc::Role::catalog_reader)}}, adapter, {}, "test"};
        options.enable_archive_catalog = true; options.resource_profile = ipc::ResourceProfile::low_memory_256_mib; return options;
    }
    mc::ClientOptions client(std::string_view name) const {
        mc::ClientOptions options{endpoint.path, keys.path / (std::string(name) + ".secret"), keys.path / (std::string(name) + ".public"), keys.path / "server.public", {}, {std::string(mc::archive_catalog_v1)}};
        options.offer_archive_catalog = true; return options;
    }
    iec104::EvnArchiveWorker::Config worker(const std::shared_ptr<WorkerGate>& gate) const {
        iec104::EvnArchiveWorker::Config options{database.path / "archive.db", {bid(2), 4660}, {32, 64}, [gate] { return gate->now(); }, 864'000'000, 420};
        options.lineage_source = std::make_shared<WorkerIds>(); options.catalog_producer = bid(7); return options;
    }
};
mc::ArchiveCatalogData from_worker(const iec104::ArchiveCatalogSample& sample) {
    mc::ArchiveCatalogData data{sample.producer, sample.sequence,
        std::chrono::duration_cast<std::chrono::nanoseconds>(sample.sampled_at.time_since_epoch()).count(),
        std::chrono::duration_cast<std::chrono::nanoseconds>(sample.valid_until.time_since_epoch()).count(), {9}, sample.station.identity, sample.station.common_address, sample.data_schema, {}};
    if (sample.lineage) {
        data.lineage = mc::ArchiveLineageMetadata{sample.lineage->format, sample.lineage->branch, static_cast<mc::ArchiveOrigin>(sample.lineage->origin), {}};
        if (sample.lineage->origin == iec104::ArchiveLineageOrigin::adopted) { data.lineage->operation = sample.lineage->operation; }
    }
    return data;
}
TEST(ArchiveCatalogWorkerIpc, ActualWorkerSocketAdapterAndReaderPreserveSampleAndExpireOnStall) {
    RealBridge t; auto gate = std::make_shared<WorkerGate>(); iec104::EvnArchiveWorker worker(t.worker(gate)); ReleaseWorker release{gate};
    mc::Server server(t.server()); server.start(); mc::Client publisher(t.client("publisher")), reader(t.client("reader"));
    const auto call = [](mc::Client& client, mc::Payload payload) { return client.call(std::move(payload), std::chrono::steady_clock::now() + 2s); };
    ASSERT_TRUE(call(publisher, mc::GetOwnerStatus{}).value); ASSERT_TRUE(call(reader, pull()).value); // warm authenticated sessions
    auto capture = worker.inspect_catalog({std::chrono::steady_clock::now() + 300ms, {}, {}}); ASSERT_EQ(capture.error, iec104::ArchiveCatalogError::none);
    ASSERT_EQ(capture.completion.wait_for(1s), std::future_status::ready); auto original = capture.completion.get(); ASSERT_TRUE(original.sample);
    const auto data = from_worker(*original.sample); auto sent = call(publisher, mc::ArchiveCatalogQuery{data}); ASSERT_TRUE(sent.value); ASSERT_TRUE(bridge_ack(sent.value->payload));
    auto received = call(reader, pull(data.producer, data.lineage->branch)); ASSERT_TRUE(received.value);
    const auto* reply = std::get_if<mc::ArchiveCatalogReply>(&received.value->payload); ASSERT_TRUE(reply);
    const auto* snapshot = std::get_if<mc::ArchiveCatalogData>(&reply->result); ASSERT_TRUE(snapshot);
    EXPECT_EQ(snapshot->sampled_ns, data.sampled_ns); EXPECT_LE(snapshot->valid_until_ns, data.valid_until_ns); EXPECT_EQ(snapshot->lineage, data.lineage);
    ASSERT_TRUE(gate->arm()); std::this_thread::sleep_until(original.sample->valid_until + 1ms);
    received = call(reader, pull()); ASSERT_TRUE(received.value); EXPECT_TRUE(bridge_error(received.value->payload, ipc::ErrorCode::view_unavailable));
    auto pending = worker.inspect_catalog({std::chrono::steady_clock::now() + 400ms, {}, {}}); ASSERT_EQ(pending.error, iec104::ArchiveCatalogError::none);
    EXPECT_EQ(pending.completion.wait_for(10ms), std::future_status::timeout); gate->release();
    ASSERT_EQ(pending.completion.wait_for(1s), std::future_status::ready); const auto fresh = pending.completion.get(); ASSERT_TRUE(fresh.sample);
    EXPECT_GT(fresh.sample->sequence, original.sample->sequence); sent = call(publisher, mc::ArchiveCatalogQuery{from_worker(*fresh.sample)});
    ASSERT_TRUE(sent.value); ASSERT_TRUE(bridge_ack(sent.value->payload)); received = call(reader, pull()); ASSERT_TRUE(received.value);
    reply = std::get_if<mc::ArchiveCatalogReply>(&received.value->payload); ASSERT_TRUE(reply); snapshot = std::get_if<mc::ArchiveCatalogData>(&reply->result); ASSERT_TRUE(snapshot);
    EXPECT_EQ(snapshot->sequence, fresh.sample->sequence); EXPECT_EQ(snapshot->lineage, data.lineage);
}
#endif
}
