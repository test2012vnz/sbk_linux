#include <sbk_edge/iec104/evn_archive_worker.hpp>

#include <gtest/gtest.h>
#include <barrier>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <set>
#include <thread>

namespace {
using namespace sbk::edge::iec104;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr EvnArchiveStation station{{1, 2, 3}, 4660};
constexpr std::uint64_t utc = 1'788'393'600'000;
ArchiveLineageId id(std::uint8_t n) { ArchiveLineageId result{}; result.back() = n; return result; }
class Ids final : public ArchiveLineageSource {
    std::optional<ArchiveLineageId> create() override { return id(5); }
};
class Gate final {
public:
    std::optional<std::uint64_t> now() {
        std::unique_lock lock(mutex_);
        if (armed_) {
            entered_ = true; wake_.notify_all();
            wake_.wait(lock, [&] { return !armed_; });
            if (fail_) { throw std::runtime_error("injected worker callback failure"); }
        }
        return utc;
    }
    bool arm(bool fail = false) {
        std::unique_lock lock(mutex_); fail_ = fail; entered_ = false; armed_ = true;
        return wake_.wait_for(lock, 1s, [&] { return entered_; });
    }
    void release() { std::lock_guard lock(mutex_); armed_ = false; wake_.notify_all(); }
private:
    std::mutex mutex_;
    std::condition_variable wake_;
    bool armed_{}, entered_{}, fail_{};
};
// Declared after the worker, so assertion failure always releases its callback
// before worker destruction joins the serial owner.
struct Unblock { std::shared_ptr<Gate> gate; ~Unblock() { gate->release(); } };

class ArchiveCatalogTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto pattern = (std::filesystem::temp_directory_path() / "sbk-archive-catalog-XXXXXX").string();
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr); directory = pattern;
    }
    void TearDown() override {
        if (directory.empty()) { return; }
        std::error_code error; std::filesystem::remove_all(directory, error); EXPECT_FALSE(error);
    }
    EvnArchiveWorker::Config config(std::uint8_t producer = 1) {
        EvnArchiveWorker::Config result{directory / "archive.db", station, {32, 64}, [] { return std::optional{utc}; },
            864'000'000, 420};
        result.lineage_source = std::make_shared<Ids>(); result.catalog_producer = id(producer);
        result.capture_interval = 20ms; result.flush_interval = 20ms;
        return result;
    }
    ArchiveCatalogRequest request() { return {Clock::now() + 400ms, {}, {}}; }
    ArchiveCatalogResult get(EvnArchiveWorker& worker, ArchiveCatalogRequest req) {
        auto submitted = worker.inspect_catalog(req);
        if (submitted.error != ArchiveCatalogError::none) { return {submitted.error, {}}; }
        if (submitted.completion.wait_for(1s) != std::future_status::ready) { ADD_FAILURE() << "worker did not complete capture"; return {}; }
        return submitted.completion.get();
    }
    std::filesystem::path directory;
};

TEST_F(ArchiveCatalogTest, WorkerReadsRealMetadataWithOriginalTimestampAndIncreasingProgress) {
    EvnArchiveWorker worker(config()); const auto before = Clock::now(); const auto req = request();
    const auto first = get(worker, req); ASSERT_EQ(first.error, ArchiveCatalogError::none); ASSERT_TRUE(first.sample);
    EXPECT_EQ(first.sample->producer, id(1)); EXPECT_EQ(first.sample->sequence, 1U);
    EXPECT_EQ(first.sample->station, station); EXPECT_EQ(first.sample->data_schema, 1U);
    ASSERT_TRUE(first.sample->lineage); EXPECT_EQ(first.sample->lineage->branch, id(5));
    EXPECT_GE(first.sample->sampled_at, before); EXPECT_LT(first.sample->sampled_at, req.deadline);
    EXPECT_EQ(first.sample->valid_until, req.deadline);
    auto expected = request(); expected.expected_branch = id(5);
    const auto second = get(worker, expected); ASSERT_TRUE(second.sample);
    EXPECT_GT(second.sample->sequence, first.sample->sequence); EXPECT_GT(second.sample->sampled_at, first.sample->sampled_at);
    EXPECT_EQ(second.sample->lineage, first.sample->lineage);
    expected = request(); expected.expected_branch = id(99);
    const auto conflict = get(worker, expected); EXPECT_EQ(conflict.error, ArchiveCatalogError::conflict); EXPECT_FALSE(conflict.sample);
}
TEST_F(ArchiveCatalogTest, LegacyAbsenceStaysExplicitAndNeverAutoAdopts) {
    { EvnArchiveStore old; ASSERT_EQ(old.open(directory / "archive.db", station, {32, 64}), ArchiveError::none); }
    EvnArchiveWorker worker(config()); const auto value = get(worker, request());
    ASSERT_EQ(value.error, ArchiveCatalogError::none); ASSERT_TRUE(value.sample); EXPECT_FALSE(value.sample->lineage);
    auto req = request(); req.expected_branch = id(5);
    EXPECT_EQ(get(worker, req).error, ArchiveCatalogError::conflict); EXPECT_FALSE(worker.report().lineage);
}
TEST_F(ArchiveCatalogTest, RecordLimitRetainsPendingRowsAndContinuesVerifiedCatalog) {
    auto options = config();
    options.limits = {256, 128};
    options.flush_interval = 800ms;
    {
        EvnArchiveStore store;
        ASSERT_EQ(store.open(options.file, station, options.limits, *options.lineage_source), ArchiveError::none);
        std::array<EvnArchiveSample, EvnArchiveStore::max_batch> batch;
        for (std::uint32_t start = 0; start < 255U;) {
            const auto count = std::min(255U - start, static_cast<std::uint32_t>(batch.size()));
            for (std::uint32_t i = 0; i < count; ++i) {
                batch[i] = {station, 1, utc - 256U + start + i, 420, 1};
                batch[i].values.front() = static_cast<float>(start + i);
            }
            ASSERT_EQ(store.append(std::span(batch).first(count), 0), ArchiveError::none);
            start += count;
        }
    }

    {
        EvnArchiveWorker worker(options);
        for (int i = 0; i < 2; ++i) {
            const auto deadline = Clock::now() + 200ms;
            while (!worker.capture_due(Clock::now()) && Clock::now() < deadline) { std::this_thread::sleep_for(5ms); }
            ASSERT_TRUE(worker.capture_due(Clock::now()));
            worker.capture(sbk::edge::northbound::EvnProjection{}, Clock::now());
        }
        const auto deadline = Clock::now() + 2s;
        while (!worker.report().quota_observed && Clock::now() < deadline) { std::this_thread::sleep_for(5ms); }
        const auto report = worker.report();
        ASSERT_TRUE(report.quota_observed);
        EXPECT_TRUE(report.record_limit_reached);
        EXPECT_EQ(report.faults, 0U);
        EXPECT_EQ(report.state.records, 255U);
        EXPECT_EQ(report.state.cursor, 0U);
        EXPECT_EQ(report.state.expired, 0U);
        EXPECT_FALSE(worker.capture_due(Clock::now() + 1s));
        auto pinned = request(); pinned.expected_branch = id(5);
        const auto view = get(worker, pinned);
        ASSERT_EQ(view.error, ArchiveCatalogError::none);
        ASSERT_TRUE(view.sample && view.sample->lineage);
        EXPECT_EQ(view.sample->lineage->branch, id(5));
    }

    EvnArchiveStore reopened;
    ASSERT_EQ(reopened.open(options.file, station, options.limits), ArchiveError::none);
    for (std::uint32_t i = 0; i < 255U; ++i) {
        std::optional<EvnArchiveSample> sample;
        ASSERT_EQ(reopened.head(sample), ArchiveError::none);
        ASSERT_TRUE(sample);
        EXPECT_EQ(sample->sequence, i + 1U);
        EXPECT_EQ(sample->utc_milliseconds, utc - 256U + i);
        EXPECT_EQ(sample->valid_bitmap, 1U);
        EXPECT_EQ(sample->values.front(), static_cast<float>(i));
        ASSERT_EQ(reopened.transport_accepted(sample->sequence), ArchiveError::none);
    }
    std::optional<EvnArchiveSample> empty;
    EXPECT_EQ(reopened.head(empty), ArchiveError::none);
    EXPECT_FALSE(empty);
}

TEST_F(ArchiveCatalogTest, InvalidExpiredCancelledDisabledAndFailedOwnersRejectWithoutFuture) {
    EvnArchiveWorker worker(config()); auto req = request(); req.deadline = Clock::now() + 1s;
    auto bad = worker.inspect_catalog(req); EXPECT_EQ(bad.error, ArchiveCatalogError::invalid); EXPECT_FALSE(bad.completion.valid());
    req = request(); req.expected_branch = ArchiveLineageId{};
    bad = worker.inspect_catalog(req); EXPECT_EQ(bad.error, ArchiveCatalogError::invalid); EXPECT_FALSE(bad.completion.valid());
    req = request(); req.deadline = Clock::now() - 1ms;
    bad = worker.inspect_catalog(req); EXPECT_EQ(bad.error, ArchiveCatalogError::expired); EXPECT_FALSE(bad.completion.valid());
    std::stop_source cancel; cancel.request_stop(); req = request(); req.cancellation = cancel.get_token();
    bad = worker.inspect_catalog(req); EXPECT_EQ(bad.error, ArchiveCatalogError::expired); EXPECT_FALSE(bad.completion.valid());
    worker.stop(); EXPECT_EQ(worker.inspect_catalog(request()).error, ArchiveCatalogError::unavailable);
    auto disabled = config(); disabled.catalog_producer = {}; disabled.file = directory / "disabled.db";
    EvnArchiveWorker old(disabled); EXPECT_EQ(old.report().faults, 0U); ASSERT_TRUE(old.report().lineage);
    EXPECT_EQ(old.inspect_catalog(request()).error, ArchiveCatalogError::unavailable);
    old.stop();
    auto broken = config(); broken.utc_now = {};
    EvnArchiveWorker failed(broken); EXPECT_EQ(failed.inspect_catalog(request()).error, ArchiveCatalogError::unavailable);
    EXPECT_GT(failed.report().faults, 0U);
}
TEST_F(ArchiveCatalogTest, FourRetainedSamplesConsumeCreditsWithoutGrowingQueue) {
    EvnArchiveWorker worker(config()); std::array<std::shared_ptr<const ArchiveCatalogSample>, 4> held;
    for (auto& item : held) { auto result = get(worker, request()); ASSERT_EQ(result.error, ArchiveCatalogError::none); item = std::move(result.sample); }
    auto full = worker.inspect_catalog(request()); EXPECT_EQ(full.error, ArchiveCatalogError::busy); EXPECT_FALSE(full.completion.valid());
    const auto sequence = held.back()->sequence; held.front().reset();
    const auto next = get(worker, request()); ASSERT_TRUE(next.sample); EXPECT_GT(next.sample->sequence, sequence);
    worker.stop(); EXPECT_EQ(held.back()->lineage->branch, id(5));
}
TEST_F(ArchiveCatalogTest, StalledWorkerCannotCompleteFromDiagnosticCacheAndDeadlineDoesNotRenew) {
    auto gate = std::make_shared<Gate>(); auto options = config(); options.utc_now = [gate] { return gate->now(); };
    EvnArchiveWorker worker(options); Unblock unblock{gate}; ASSERT_TRUE(gate->arm());
    std::array<ArchiveCatalogSubmission, 4> pending;
    for (auto& item : pending) { auto req = request(); req.deadline = Clock::now() + 80ms; item = worker.inspect_catalog(req); ASSERT_EQ(item.error, ArchiveCatalogError::none); }
    EXPECT_TRUE(worker.report().lineage); EXPECT_EQ(worker.inspect_catalog(request()).error, ArchiveCatalogError::busy);
    EXPECT_EQ(pending.front().completion.wait_for(110ms), std::future_status::timeout);
    gate->release();
    for (auto& item : pending) { ASSERT_EQ(item.completion.wait_for(1s), std::future_status::ready); const auto value = item.completion.get(); EXPECT_EQ(value.error, ArchiveCatalogError::expired); EXPECT_FALSE(value.sample); }
    const auto recovered = get(worker, request()); ASSERT_TRUE(recovered.sample); EXPECT_EQ(recovered.sample->sequence, 1U);
}
TEST_F(ArchiveCatalogTest, CancelledAndAbandonedRequestsReleaseTheirCreditsWhenWorkerReturns) {
    auto gate = std::make_shared<Gate>(); auto options = config(); options.utc_now = [gate] { return gate->now(); };
    EvnArchiveWorker worker(options); Unblock unblock{gate}; ASSERT_TRUE(gate->arm());
    std::stop_source cancel; auto req = request(); req.cancellation = cancel.get_token();
    auto pending = worker.inspect_catalog(req); ASSERT_EQ(pending.error, ArchiveCatalogError::none);
    { auto abandoned = worker.inspect_catalog(request()); ASSERT_EQ(abandoned.error, ArchiveCatalogError::none); }
    cancel.request_stop(); gate->release();
    ASSERT_EQ(pending.completion.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(pending.completion.get().error, ArchiveCatalogError::expired);
    // A FIFO completion proves that the abandoned job has been retired; no
    // scheduler-dependent sleep is used to assume its credit was released.
    { const auto barrier = get(worker, request()); ASSERT_EQ(barrier.error, ArchiveCatalogError::none); }
    std::array<std::shared_ptr<const ArchiveCatalogSample>, 4> held;
    for (auto& value : held) { auto result = get(worker, request()); ASSERT_EQ(result.error, ArchiveCatalogError::none); value = std::move(result.sample); }
}
TEST_F(ArchiveCatalogTest, StopClosesPendingBeforeJoinAndRejectsFurtherCapture) {
    auto gate = std::make_shared<Gate>(); auto options = config(); options.utc_now = [gate] { return gate->now(); };
    EvnArchiveWorker worker(options); Unblock unblock{gate}; ASSERT_TRUE(gate->arm());
    auto pending = worker.inspect_catalog(request()); ASSERT_EQ(pending.error, ArchiveCatalogError::none);
    std::jthread stopping([&] { worker.stop(); });
    const auto ready = pending.completion.wait_for(200ms); gate->release(); stopping.join();
    ASSERT_EQ(ready, std::future_status::ready); const auto result = pending.completion.get();
    EXPECT_EQ(result.error, ArchiveCatalogError::unavailable); EXPECT_FALSE(result.sample);
    EXPECT_FALSE(worker.capture_due(Clock::now() + 1s)); EXPECT_EQ(worker.inspect_catalog(request()).error, ArchiveCatalogError::unavailable);
    worker.stop();
}
TEST_F(ArchiveCatalogTest, CallbackFailureClosesPendingAndWorkerDoesNotTerminateProcess) {
    auto gate = std::make_shared<Gate>(); auto options = config(); options.utc_now = [gate] { return gate->now(); };
    EvnArchiveWorker worker(options); Unblock unblock{gate}; ASSERT_TRUE(gate->arm(true));
    auto pending = worker.inspect_catalog(request()); ASSERT_EQ(pending.error, ArchiveCatalogError::none); gate->release();
    ASSERT_EQ(pending.completion.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(pending.completion.get().error, ArchiveCatalogError::unavailable);
    EXPECT_GT(worker.report().faults, 0U); EXPECT_FALSE(worker.capture_due(Clock::now() + 1s));
}
TEST_F(ArchiveCatalogTest, PendingCaptureBackpressuresProducerAndPreservesFirstSampleAcrossWorkerStall) {
    auto gate = std::make_shared<Gate>(); auto options = config();
    const auto producer_thread = std::this_thread::get_id();
    options.utc_now = [gate, producer_thread] {
        return std::this_thread::get_id() == producer_thread ? std::optional{utc} : gate->now();
    };
    {
        EvnArchiveWorker worker(options); Unblock unblock{gate}; ASSERT_TRUE(gate->arm());
        sbk::edge::northbound::EvnProjection first{};
        first.fields[0] = {sbk::edge::domain::PointQuality::good, 1.25F, {}, {}};
        const auto now = Clock::now(); worker.capture(first, now);
        const auto later = now + 1s;
        EXPECT_FALSE(worker.capture_due(later));
        if (worker.capture_due(later)) {
            auto next = first; next.fields[0].value = 2.5F; worker.capture(next, later);
        }
        gate->release();
        const auto deadline = Clock::now() + 1s;
        while (worker.report().state.records != 1 && Clock::now() < deadline) { std::this_thread::sleep_for(2ms); }
        ASSERT_EQ(worker.report().state.records, 1U);
        EXPECT_EQ(worker.report().faults, 0U);
        EXPECT_TRUE(worker.capture_due(later));
    }
    EvnArchiveStore reopened;
    ASSERT_EQ(reopened.open(options.file, station, options.limits), ArchiveError::none);
    std::optional<EvnArchiveSample> head;
    ASSERT_EQ(reopened.head(head), ArchiveError::none); ASSERT_TRUE(head);
    EXPECT_EQ(head->sequence, 1U); EXPECT_EQ(head->values[0], 1.25F);
}
TEST_F(ArchiveCatalogTest, RetainedSampleOutlivesWorkerAndRestartChangesOnlyProducer) {
    std::shared_ptr<const ArchiveCatalogSample> before;
    { EvnArchiveWorker worker(config()); auto result = get(worker, request()); ASSERT_TRUE(result.sample); before = std::move(result.sample); }
    EvnArchiveWorker restarted(config(2)); const auto after = get(restarted, request()); ASSERT_TRUE(after.sample);
    EXPECT_NE(after.sample->producer, before->producer); EXPECT_EQ(after.sample->sequence, 1U);
    EXPECT_EQ(after.sample->lineage, before->lineage); EXPECT_EQ(before->station, station);
}
TEST_F(ArchiveCatalogTest, ConcurrentCallersShareOneFourCreditBudget) {
    auto gate = std::make_shared<Gate>(); auto options = config(); options.utc_now = [gate] { return gate->now(); };
    EvnArchiveWorker worker(options); Unblock unblock{gate}; ASSERT_TRUE(gate->arm());
    std::array<ArchiveCatalogSubmission, 16> submitted;
    std::array<std::jthread, 16> callers;
    std::barrier ready(17);
    for (std::size_t i = 0; i < callers.size(); ++i) {
        callers[i] = std::jthread([&, i] { ready.arrive_and_wait(); submitted[i] = worker.inspect_catalog(request()); });
    }
    ready.arrive_and_wait();
    for (auto& caller : callers) { caller.join(); }
    std::size_t accepted{}, busy{};
    for (const auto& entry : submitted) {
        accepted += entry.error == ArchiveCatalogError::none ? 1U : 0U;
        busy += entry.error == ArchiveCatalogError::busy ? 1U : 0U;
    }
    EXPECT_EQ(accepted, 4U); EXPECT_EQ(busy, 12U); gate->release();
    std::array<std::shared_ptr<const ArchiveCatalogSample>, 4> held;
    std::set<std::uint64_t> sequences;
    std::size_t index{};
    for (auto& entry : submitted) {
        if (entry.error != ArchiveCatalogError::none) { EXPECT_FALSE(entry.completion.valid()); continue; }
        ASSERT_EQ(entry.completion.wait_for(1s), std::future_status::ready);
        auto value = entry.completion.get(); ASSERT_EQ(value.error, ArchiveCatalogError::none); ASSERT_TRUE(value.sample);
        sequences.insert(value.sample->sequence); ASSERT_LT(index, held.size()); held[index++] = std::move(value.sample);
    }
    EXPECT_EQ(sequences, (std::set<std::uint64_t>{1, 2, 3, 4}));
    EXPECT_EQ(worker.inspect_catalog(request()).error, ArchiveCatalogError::busy);
    for (auto& sample : held) { sample.reset(); }
    const auto next = get(worker, request()); ASSERT_TRUE(next.sample); EXPECT_EQ(next.sample->sequence, 5U);
}
}
