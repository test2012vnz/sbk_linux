#include <sbk_edge/manager/time_owner.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <array>
#include <barrier>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace manager;
using namespace manager::development;
using namespace storage;
using namespace file_test;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr std::string_view binding_file = "bindings/time-policy-v1.json";
std::string policy(int stable = 500, bool fixture = true) {
    return Json{{"schema_version", 1}, {"backend", fixture ? "fixture" : "linux"}, {"policy", {{"stable_ms", stable}}}}.dump();
}
ChangeContext change() { return {identifier(10), ChangeSource::local_cli, identifier(11)}; }
TimePolicyEnrollment enrollment() {
    auto context = change(); context.source = ChangeSource::provisioner;
    return {identifier(1), identifier(2), identifier(3), context};
}
std::shared_ptr<const domain::HardwareProfile> hardware(bool production = false, unsigned revision = 1) {
    auto value = Json::parse(get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-2rs485-2eth.hardware.json"));
    value["profile_revision"] = revision;
    if (production) { value["environment"] = "production"; value["rs485_ports"] = Json::array(); value["ethernet_ports"] = Json::array(); }
    const auto loaded = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_text(value.dump());
    if (!loaded.valid()) { throw std::runtime_error("time owner hardware fixture"); }
    return loaded.profile;
}
template<class Predicate> bool wait_for(Predicate&& predicate) {
    const auto deadline = Clock::now() + 5s;
    while (!predicate()) { if (Clock::now() >= deadline) { return false; } std::this_thread::sleep_for(2ms); }
    return true;
}
struct Lease final : AdmissionLease {
    std::atomic_bool alive{true};
    bool valid() const noexcept override { return alive.load(); }
};
// Deterministic worker/I/O fault; test teardown always releases before join.
class Gate {
public:
    void hold() { std::lock_guard lock(mutex_); held_ = true; entered_ = false; }
    void arrive() {
        std::unique_lock lock(mutex_); entered_ = true; wake_.notify_all();
        wake_.wait(lock, [&] { return !held_; });
    }
    bool entered() { std::unique_lock lock(mutex_); return wake_.wait_for(lock, 5s, [&] { return entered_; }); }
    void release() { std::lock_guard lock(mutex_); held_ = false; wake_.notify_all(); }
private:
    std::mutex mutex_;
    std::condition_variable wake_;
    bool held_{}, entered_{};
};
time::Observation observation() {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    const auto utc = 1788393600000LL + now;
    return {now, now, utc, true, true, false, {}, time::Tracking{utc - 100, 2, 1.0, 0.1, true, true}};
}
class TimeWorker : public testing::Test {
protected:
    TempRoot root;
    std::shared_ptr<const domain::HardwareProfile> hw = hardware();
    std::shared_ptr<Lease> lease = std::make_shared<Lease>();
    std::shared_ptr<Gate> samples = std::make_shared<Gate>(), writes = std::make_shared<Gate>();
    std::shared_ptr<FaultControl> faults = std::make_shared<FaultControl>();
    std::unique_ptr<TimeOwner> owner;
    std::atomic_bool fail_sample{}, block_writes{};
    void TearDown() override { samples->release(); writes->release(); owner.reset(); }
    ManagedTimeOptions options(bool bootstrap = true) {
        ManagedTimeOptions value;
        value.hardware = hw; value.expected_store_id = enrollment().store_id; value.expected_config_epoch = enrollment().config_epoch;
        value.repository = std::make_unique<TimePolicyStore>(std::make_unique<FaultFiles>(files(root.path), faults), hw);
        value.startup_admission = lease;
        if (bootstrap) { value.bootstrap = TimePolicyBootstrap{policy(), enrollment()}; }
        value.observation_factory = [this](const auto&) { return [this] {
            samples->arrive(); if (fail_sample.load()) { throw std::runtime_error("source failed"); } return observation();
        }; };
        return value;
    }
    void start(ManagedTimeOptions value) {
        owner = std::make_unique<TimeOwner>(std::move(value)); owner->start();
        if (!wait_for([&] { return owner->policy_status()->phase != TimePolicyPhase::starting; })) { throw std::runtime_error("time bootstrap wait"); }
    }
    void ready() {
        start(options());
        if (owner->policy_status()->phase != TimePolicyPhase::ready || !wait_for([&] { return bool(owner->view()); })) { throw std::runtime_error("time ready wait"); }
    }
    TimeRequestContext request(std::chrono::milliseconds duration = 3s, std::stop_token stop = {}) { return {Clock::now() + duration, stop, lease}; }
    TimePolicyReply result(TimeSubmission submission) {
        EXPECT_EQ(submission.outcome, TimePolicyOutcome::accepted);
        if (!submission.completion.valid() || submission.completion.wait_for(7s) != std::future_status::ready) { throw std::runtime_error("time request wait"); }
        return submission.completion.get();
    }
    ConfigVersion current() { return *owner->policy_status()->persisted_version; }
    void block_source() { samples->hold(); ASSERT_TRUE(samples->entered()); }
};
TEST_F(TimeWorker, RawFixtureRemainsUsableButNeverClaimsManagedStorage) {
    const auto path = root.path / "time.json"; put(path, policy(100));
    owner = std::make_unique<TimeOwner>(path, *hw);
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::raw); EXPECT_FALSE(owner->policy_status()->managed);
    EXPECT_EQ(owner->inspect_storage(request()).outcome, TimePolicyOutcome::unsupported);
    owner->start(); ASSERT_TRUE(wait_for([&] { return bool(owner->view()); }));
    EXPECT_TRUE(owner->fixture_command("invalid")); EXPECT_FALSE(owner->fixture_command("unknown"));
    ASSERT_TRUE(wait_for([&] { return owner->view() && owner->view()->state == time::State::unavailable; }));
    EXPECT_TRUE(owner->fixture_command("sync")); owner->stop(); EXPECT_FALSE(owner->view());
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::stopped); EXPECT_FALSE(owner->fixture_command("sync"));
    EXPECT_THROW(owner->start(), std::logic_error);
}
TEST_F(TimeWorker, RawDuplicatePolicyStillRejectsSynchronouslyBeforeStart) {
    const auto path = root.path / "time.json";
    put(path, R"({"schema_version":1,"backend":"linux","backend":"fixture","policy":{}})");
    EXPECT_THROW(TimeOwner(path, *hw), std::invalid_argument);
}
TEST_F(TimeWorker, EmptyStoreNeedsExplicitEnrollmentAndNeverFallsBackToSeed) {
    start(options(false)); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::unavailable);
    EXPECT_FALSE(owner->view()); EXPECT_FALSE(std::filesystem::exists(root.path / "store.json"));
    EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::unavailable);
    EXPECT_EQ(faults->mutations, 0U);
}
TEST_F(TimeWorker, ExplicitEnrollmentBindsAppliedHashVersionAndProducer) {
    ready(); const auto status = owner->policy_status();
    ASSERT_TRUE(status->persisted_version); EXPECT_EQ(status->applied_version, status->persisted_version);
    EXPECT_EQ(status->persisted_version->revision, 1U); EXPECT_FALSE(status->applied_sha256.empty());
    const auto first = result(owner->inspect_storage(request())); ASSERT_TRUE(first.catalog);
    EXPECT_EQ(first.catalog->instance, status->instance); EXPECT_EQ(first.catalog->sequence, 1U);
    EXPECT_EQ(first.catalog->metadata.version, status->applied_version);
    EXPECT_EQ(first.catalog->metadata.hardware_profile_digest, hw->sha256());
    const auto stored = config::parse_time_policy(get(root.path / "generations" / status->applied_version->generation_id / "time.json"), domain::Environment::lab);
    ASSERT_TRUE(stored.valid()); EXPECT_EQ(stored.document->sha256(), status->applied_sha256);
    const auto second = result(owner->inspect_storage(request())); ASSERT_TRUE(second.catalog);
    EXPECT_EQ(second.catalog->sequence, 2U); EXPECT_GE(second.catalog->sampled_at, first.catalog->sampled_at);
    EXPECT_FALSE(owner->fixture_command("sync"));  // Custom source is not controllable by fixture commands.
}
TEST_F(TimeWorker, ActualInventoryReadsPolicyDiskAndDoesNotRenewPersistedConfiguration) {
    ready(); const auto before = current(); const auto mutations = faults->mutations;
    auto captured = result(owner->inspect_storage(request(), before, true)); ASSERT_TRUE(captured.catalog); ASSERT_TRUE(captured.catalog->inventory);
    EXPECT_EQ(captured.catalog->inventory->generation_count, 1U); EXPECT_EQ(current(), before); EXPECT_EQ(faults->mutations, mutations);
    put(root.path / "generations" / before.generation_id / "time.json", "{}\n");
    captured = result(owner->inspect_storage(request(), before, true)); EXPECT_FALSE(captured.catalog);
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::unavailable);
}
TEST_F(TimeWorker, LoadedStoreIgnoresInvalidEnrollmentSeedAndChangesProducer) {
    ready(); const auto before = owner->policy_status(); owner.reset();
    auto next = options(); next.bootstrap->bytes = "not JSON"; start(std::move(next));
    const auto after = owner->policy_status(); EXPECT_EQ(after->phase, TimePolicyPhase::ready);
    EXPECT_EQ(after->applied_version, before->applied_version); EXPECT_EQ(after->applied_sha256, before->applied_sha256);
    EXPECT_NE(after->instance, before->instance);
}
TEST_F(TimeWorker, DeferredSeedIsReadOnlyForAnExplicitlyEnrolledEmptyStore) {
    TempRoot seeds; const auto path = seeds.path / "seed.json"; put(path, policy());
    auto next = options(); next.bootstrap->bytes.clear(); next.bootstrap->seed_file = path; start(std::move(next));
    ASSERT_EQ(owner->policy_status()->phase, TimePolicyPhase::ready); const auto before = owner->policy_status();
    owner.reset(); std::filesystem::remove(path);
    next = options(); next.bootstrap->bytes.clear(); next.bootstrap->seed_file = path; start(std::move(next));
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::ready); EXPECT_EQ(owner->policy_status()->applied_version, before->applied_version);
}
TEST_F(TimeWorker, BadDeferredSeedCannotEnrollAndDoesNotFallBackToBytes) {
    TempRoot seeds; const auto path = seeds.path / "seed.json"; put(path, std::string(8193, 'x'));
    auto next = options(); next.bootstrap->seed_file = path;
    EXPECT_THROW(TimeOwner(std::move(next)), std::invalid_argument);
    next = options(); next.bootstrap->bytes.clear(); next.bootstrap->seed_file = path; start(std::move(next));
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::unavailable); EXPECT_FALSE(owner->view()); EXPECT_EQ(faults->mutations, 0U);
    EXPECT_FALSE(std::filesystem::exists(root.path / "store.json")); owner.reset();
    put(path, policy()); next = options(); next.bootstrap->bytes.clear(); next.bootstrap->seed_file = path; start(std::move(next));
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::ready);
}
TEST_F(TimeWorker, WrongStoreOrHardwareOptionsNeverBecomeApplied) {
    ready(); owner.reset();
    auto next = options(false); next.expected_store_id = identifier(99); start(std::move(next));
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::unavailable); EXPECT_FALSE(owner->policy_status()->applied_version); EXPECT_FALSE(owner->view());
    owner.reset(); next = options(false); next.hardware = hardware(false, 2); start(std::move(next));
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::unavailable); EXPECT_FALSE(owner->view());
}
TEST_F(TimeWorker, ProductionRejectsObservationFactoryAndMismatchedBootstrapIds) {
    auto next = options(); next.hardware = hardware(true); EXPECT_THROW(TimeOwner(std::move(next)), std::invalid_argument);
    next = options(); next.bootstrap->enrollment.config_epoch = identifier(99); EXPECT_THROW(TimeOwner(std::move(next)), std::invalid_argument);
}
TEST_F(TimeWorker, RevokedStartupLeaseAfterFactoryCannotPublishAppliedOrUtc) {
    auto next = options(); next.observation_factory = [this](const auto&) { lease->alive.store(false); return observation; };
    start(std::move(next)); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::unavailable);
    EXPECT_FALSE(owner->policy_status()->applied_version); EXPECT_FALSE(owner->view());
    lease->alive.store(true); EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::unavailable);
}
TEST_F(TimeWorker, SaveIsPendingRestartAndReconcileDoesNotPretendToApply) {
    ready(); const auto before = owner->policy_status(); const auto applied = *before->applied_version;
    auto saved = result(owner->save(policy(600), applied, identifier(4), change(), request())); EXPECT_EQ(saved.outcome, TimePolicyOutcome::saved);
    const auto pending = owner->policy_status(); EXPECT_EQ(pending->phase, TimePolicyPhase::pending_restart);
    EXPECT_EQ(pending->applied_version, applied); EXPECT_EQ(pending->applied_sha256, before->applied_sha256);
    ASSERT_TRUE(pending->persisted_version); EXPECT_EQ(pending->persisted_version->revision, 2U);
    EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::unavailable);
    EXPECT_EQ(result(owner->reconcile(request())).outcome, TimePolicyOutcome::loaded);
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::pending_restart);
    owner.reset(); start(options(false)); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::ready);
    EXPECT_EQ(owner->policy_status()->applied_version, pending->persisted_version); EXPECT_NE(owner->policy_status()->applied_sha256, before->applied_sha256);
}
TEST_F(TimeWorker, CollectionKeepsTheAppliedGenerationUntilRestart) {
    ready();
    const auto applied = current();
    const auto original = root.path / "generations" / applied.generation_id / "time.json";
    const auto bytes = get(original);
    for (unsigned i = 0; i < 6; ++i) {
        const auto saved = result(owner->save(policy(600 + static_cast<int>(i)), current(), identifier(4 + i), change(), request()));
        ASSERT_EQ(saved.outcome, TimePolicyOutcome::saved);
        EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::pending_restart);
        EXPECT_EQ(owner->policy_status()->applied_version, applied);
        EXPECT_EQ(get(original), bytes);
    }
    const auto persisted = current();
    owner.reset(); start(options(false));
    EXPECT_EQ(owner->policy_status()->applied_version, persisted);
    for (unsigned i = 0; i < 4; ++i) {
        ASSERT_EQ(result(owner->save(policy(700 + static_cast<int>(i)), current(), identifier(20 + i), change(), request())).outcome,
            TimePolicyOutcome::saved);
    }
    EXPECT_FALSE(std::filesystem::exists(original));
    EXPECT_EQ(owner->policy_status()->applied_version, persisted);
}
TEST_F(TimeWorker, OrdinarySaveCannotChangeBackendExecutablePortOrFixtureEpoch) {
    ready(); const auto version = current();
    for (int field = 0; field < 4; ++field) {
        auto bytes = Json::parse(policy());
        if (field == 0) { bytes["backend"] = "linux"; }
        if (field == 1) { bytes["chronyc"] = "/other/chronyc"; }
        if (field == 2) { bytes["monitor_port"] = 123; }
        if (field == 3) { bytes["fixture_utc_ms"] = 1788393600001LL; }
        EXPECT_EQ(result(owner->save(bytes.dump(), version, identifier(4), change(), request())).outcome, TimePolicyOutcome::unsupported);
    }
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::ready); EXPECT_EQ(current(), version);
}
TEST_F(TimeWorker, NoChangeAndCasFailureKeepReadyAndDoNotWrite) {
    ready(); const auto version = current();
    // Serialize the mutation counter observation with the same worker.
    const auto mutations = faults->mutations;
    EXPECT_EQ(result(owner->save(policy(), version, identifier(4), change(), request())).outcome, TimePolicyOutcome::no_change);
    auto stale = version; ++stale.revision;
    EXPECT_EQ(result(owner->save(policy(600), stale, identifier(5), change(), request())).outcome, TimePolicyOutcome::conflict);
    EXPECT_EQ(faults->mutations, mutations); EXPECT_EQ(current(), version); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::ready);
}
TEST_F(TimeWorker, InvalidPayloadVersionAndAdmissionHaveNoFutureOrEffect) {
    ready(); const auto version = current();
    auto invalid = version; invalid.binding_id.assign(100000, 'x');
    auto rejected = owner->save(policy(), invalid, identifier(4), change(), request());
    EXPECT_EQ(rejected.outcome, TimePolicyOutcome::invalid); EXPECT_FALSE(rejected.completion.valid());
    EXPECT_EQ(owner->save(std::string(8193, 'x'), version, identifier(4), change(), request()).outcome, TimePolicyOutcome::invalid);
    EXPECT_EQ(result(owner->save("not JSON", version, identifier(4), change(), request())).outcome, TimePolicyOutcome::invalid);
    auto newer = Json::parse(policy()); newer["schema_version"] = 2;
    EXPECT_EQ(result(owner->save(newer.dump(), version, identifier(4), change(), request())).outcome, TimePolicyOutcome::unsupported);
    auto missing = request(); missing.admission.reset(); EXPECT_EQ(owner->inspect_storage(missing).outcome, TimePolicyOutcome::denied);
    std::stop_source stop; stop.request_stop(); EXPECT_EQ(owner->inspect_storage(request(1s, stop.get_token())).outcome, TimePolicyOutcome::cancelled);
    EXPECT_EQ(owner->inspect_storage(request(0ms)).outcome, TimePolicyOutcome::expired); EXPECT_EQ(current(), version);
}
TEST_F(TimeWorker, CatalogPoolHasEightSharedCreditsAndSamplesOutliveOwner) {
    ready(); std::vector<std::shared_ptr<const ConfigCatalogSample>> retained;
    for (int i = 0; i < 8; ++i) { auto captured = result(owner->inspect_storage(request())); ASSERT_TRUE(captured.catalog); retained.push_back(std::move(captured.catalog)); }
    EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::busy);
    const auto producer = retained.front()->instance; retained.pop_back();
    auto last = result(owner->inspect_storage(request())); EXPECT_EQ(last.outcome, TimePolicyOutcome::loaded);
    owner.reset(); EXPECT_EQ(retained.front()->instance, producer); EXPECT_EQ(retained.front()->metadata.version.revision, 1U);
    // Samples retain credit only, not repository lock. New producer has a new pool.
    start(options(false)); EXPECT_NE(owner->policy_status()->instance, producer);
    EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::loaded);
}
TEST_F(TimeWorker, CaptureCasRejectsWrongVersionWithoutInventingSequenceProgress) {
    ready(); auto wrong = current(); ++wrong.revision;
    EXPECT_EQ(result(owner->inspect_storage(request(), wrong)).outcome, TimePolicyOutcome::conflict);
    auto right = result(owner->inspect_storage(request(), current())); ASSERT_TRUE(right.catalog); EXPECT_EQ(right.catalog->sequence, 1U);
}
TEST_F(TimeWorker, CaptureAndStatusReadsDoNotReopenOrSyncPersistentStore) {
    std::atomic_uint calls{};
    faults->observe = [&](auto, auto, bool) { ++calls; };
    ready(); const auto before = calls.load();
    for (int i = 0; i < 32; ++i) {
        EXPECT_TRUE(owner->policy_status()->applied_version);
        EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::loaded);
    }
    EXPECT_EQ(calls.load(), before);
    // Stop joins before the local counter captured by the callback is destroyed.
    owner.reset();
}
TEST_F(TimeWorker, ConcurrentCasWritersShareQueueAndCommitAtMostOneGeneration) {
    ready(); const auto version = current();
    std::array<TimePolicyOutcome, 8> outcomes{};
    std::barrier start_line(8); std::vector<std::thread> callers;
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        callers.emplace_back([&, i] {
            start_line.arrive_and_wait();
            auto submission = owner->save(policy(600 + static_cast<int>(i)), version, identifier(20 + static_cast<unsigned>(i)), change(), request());
            outcomes[i] = submission.outcome == TimePolicyOutcome::accepted ? submission.completion.get().outcome : submission.outcome;
        });
    }
    for (auto& caller : callers) { caller.join(); }
    unsigned committed{};
    for (const auto outcome : outcomes) {
        EXPECT_TRUE(outcome == TimePolicyOutcome::saved || outcome == TimePolicyOutcome::conflict || outcome == TimePolicyOutcome::busy);
        if (outcome == TimePolicyOutcome::saved) { ++committed; }
    }
    EXPECT_EQ(committed, 1U); EXPECT_EQ(current().revision, 2U); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::pending_restart);
}
TEST_F(TimeWorker, StalledTimeWorkerCannotReturnCachedStorageProgressAndQueueIsBounded) {
    ready(); auto previous = result(owner->inspect_storage(request())); ASSERT_TRUE(previous.catalog);
    block_source();
    std::vector<TimeSubmission> pending;
    for (int i = 0; i < 4; ++i) { pending.push_back(owner->inspect_storage(request())); EXPECT_EQ(pending.back().outcome, TimePolicyOutcome::accepted); }
    auto rejected = owner->inspect_storage(request()); EXPECT_EQ(rejected.outcome, TimePolicyOutcome::busy); EXPECT_FALSE(rejected.completion.valid());
    EXPECT_EQ(pending.front().completion.wait_for(550ms), std::future_status::timeout);
    samples->release();
    for (auto& job : pending) { const auto value = result(std::move(job)); EXPECT_EQ(value.outcome, TimePolicyOutcome::expired); EXPECT_FALSE(value.catalog); }
    auto resumed = result(owner->inspect_storage(request())); ASSERT_TRUE(resumed.catalog);
    EXPECT_EQ(resumed.catalog->sequence, 2U); EXPECT_GT(resumed.catalog->sampled_at, previous.catalog->sampled_at);
}
TEST_F(TimeWorker, QueueLimitIncludesInFlightFileOperation) {
    faults->observe = [this](auto method, auto path, bool after) {
        if (after && method == "replace" && path == binding_file && block_writes.load()) { writes->arrive(); }
    };
    ready(); writes->hold(); block_writes.store(true);
    auto saving = owner->save(policy(600), current(), identifier(4), change(), request()); ASSERT_TRUE(writes->entered());
    std::vector<TimeSubmission> pending;
    for (int i = 0; i < 3; ++i) { pending.push_back(owner->reconcile(request())); EXPECT_EQ(pending.back().outcome, TimePolicyOutcome::accepted); }
    EXPECT_EQ(owner->reconcile(request()).outcome, TimePolicyOutcome::busy);
    writes->release(); EXPECT_EQ(result(std::move(saving)).outcome, TimePolicyOutcome::saved);
    for (auto& job : pending) { EXPECT_EQ(result(std::move(job)).outcome, TimePolicyOutcome::loaded); }
}
TEST_F(TimeWorker, QueuedRequestsOwnAdmissionAndHonorRevocationCancellationAndExpiry) {
    ready(); block_source();
    auto short_lease = std::make_shared<Lease>(); std::weak_ptr<const AdmissionLease> retained = short_lease;
    auto context = request(); context.admission = short_lease;
    auto owned = owner->inspect_storage(std::move(context)); short_lease.reset(); EXPECT_FALSE(retained.expired());
    std::stop_source cancelled; auto cancel_job = owner->inspect_storage(request(3s, cancelled.get_token())); cancelled.request_stop();
    auto revoked = std::make_shared<Lease>(); auto revocation = request(); revocation.admission = revoked;
    auto denied_job = owner->inspect_storage(revocation); revoked->alive.store(false);
    samples->release(); EXPECT_EQ(result(std::move(owned)).outcome, TimePolicyOutcome::loaded);
    EXPECT_EQ(result(std::move(cancel_job)).outcome, TimePolicyOutcome::cancelled);
    EXPECT_EQ(result(std::move(denied_job)).outcome, TimePolicyOutcome::denied);
    EXPECT_TRUE(wait_for([&] { return retained.expired(); }));
}
TEST_F(TimeWorker, StopCompletesQueuedRequestsBeforeJoinAndCannotReviveAfterSourceThrows) {
    ready(); block_source(); auto job = owner->inspect_storage(request());
    auto stopping = std::async(std::launch::async, [&] { owner->stop(); });
    EXPECT_EQ(job.completion.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result(std::move(job)).outcome, TimePolicyOutcome::cancelled);
    EXPECT_EQ(stopping.wait_for(0ms), std::future_status::timeout);
    EXPECT_FALSE(owner->view()); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::stopped);
    EXPECT_EQ(owner->inspect_storage(request()).outcome, TimePolicyOutcome::stopped);
    fail_sample.store(true); samples->release(); ASSERT_EQ(stopping.wait_for(5s), std::future_status::ready); stopping.get();
    EXPECT_FALSE(owner->view()); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::stopped);
}
TEST_F(TimeWorker, SourceFailureClosesPendingRequestsAndPreservesFailureOnStop) {
    ready(); block_source(); auto job = owner->inspect_storage(request()); fail_sample.store(true); samples->release();
    EXPECT_EQ(result(std::move(job)).outcome, TimePolicyOutcome::failed);
    ASSERT_TRUE(wait_for([&] { return owner->policy_status()->phase == TimePolicyPhase::failed; }));
    EXPECT_FALSE(owner->view()); owner->stop(); EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::failed);
}
TEST_F(TimeWorker, StopBeforeStartIsTerminalAndStartCannotBeRepeated) {
    owner = std::make_unique<TimeOwner>(options()); owner->stop(); EXPECT_THROW(owner->start(), std::logic_error);
    owner.reset(); ready(); EXPECT_THROW(owner->start(), std::logic_error); owner->stop(); owner->stop();
}
TEST_F(TimeWorker, LateAdmissionLossAfterCommitRequiresReconcileAndNeverAppliesNewPolicy) {
    faults->observe = [this](auto method, auto path, bool after) {
        if (after && method == "replace" && path == binding_file && block_writes.load()) { lease->alive.store(false); }
    };
    ready(); const auto before = owner->policy_status(); block_writes.store(true);
    auto saved = result(owner->save(policy(600), current(), identifier(4), change(), request()));
    EXPECT_EQ(saved.outcome, TimePolicyOutcome::indeterminate); EXPECT_FALSE(saved.catalog);
    lease->alive.store(true); EXPECT_EQ(result(owner->inspect_storage(request())).outcome, TimePolicyOutcome::unavailable);
    EXPECT_EQ(result(owner->reconcile(request())).outcome, TimePolicyOutcome::loaded);
    EXPECT_EQ(owner->policy_status()->phase, TimePolicyPhase::pending_restart); EXPECT_EQ(owner->policy_status()->applied_version, before->applied_version);
    EXPECT_EQ(owner->policy_status()->persisted_version->revision, 2U);
}
}  // namespace
