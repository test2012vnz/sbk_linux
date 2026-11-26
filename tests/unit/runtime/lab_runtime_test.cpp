#include "../registry_fixture.hpp"
#include <sbk_edge/runtime/lab_runtime.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <fstream>
#include <limits>
#include <mutex>
#include <semaphore>
#include <thread>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::test;
using namespace runtime;

template<class Predicate> bool eventually(Predicate predicate, std::chrono::milliseconds timeout = 2500ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate()) { return true; }
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}
std::shared_ptr<const HardwareProfile> changed_profile(const std::function<void(nlohmann::json&)>& edit) {
    auto document = nlohmann::json::parse(fixture_bytes());
    edit(document);
    auto loaded = config::HardwareConfigLoader{}.load_profile_text(document.dump());
    if (!loaded.valid()) { throw std::runtime_error("Invalid scenario profile."); }
    return loaded.profile;
}
LabRuntimeDependencies dependencies(const std::shared_ptr<const mock::MockResourceCatalog>& catalog) {
    LabRuntimeDependencies result;
    result.catalog = catalog;
    return result;
}
std::shared_ptr<const mock::MockResourceCatalog> modeled(const HardwareProfile& profile) {
    auto result = mock::MockResourceCatalog::from_inventory(profile.inventory());
    if (!result.valid()) { throw std::runtime_error("Invalid scenario catalog."); }
    return result.catalog;
}
std::shared_ptr<const HardwareProfile> optional_serial() {
    return changed_profile([](auto& document) { document["rs485_ports"][0]["required"] = false; });
}
class ControlledProbe final : public ResourceProbe {
public:
    explicit ControlledProbe(std::shared_ptr<const mock::MockResourceCatalog> catalog)
        : delegate_(std::move(catalog)) {}
    void block(ResourceKey key, bool ignore_deadline = false) {
        std::lock_guard lock(mutex_);
        target_ = std::move(key); blocked_ = true; entered_ = false; ignore_deadline_ = ignore_deadline;
    }
    void release() { { std::lock_guard lock(mutex_); blocked_ = false; } wake_.notify_all(); }
    void fail(ResourceKey key, unsigned throwing = 0) {
        std::lock_guard lock(mutex_);
        failed_ = std::move(key); throwing_ = throwing;
    }
    bool wait_entered() const {
        std::unique_lock lock(mutex_);
        return wake_.wait_for(lock, 2s, [this] { return entered_; });
    }
    ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override {
        bool fail = false;
        unsigned throwing = 0;
        {
            std::unique_lock lock(mutex_);
            if (target_ && *target_ == owner.binding().key && blocked_) {
                entered_ = true;
                wake_.notify_all();
                // Explicit fault injection only: violate the probe deadline,
                // while still honoring stop so watchdog cleanup can be tested.
                const auto until = operation.deadline + (ignore_deadline_ ? 2s : 0s);
                wake_.wait_until(lock, operation.cancellation, until, [this] { return !blocked_; });
            }
            fail = failed_ && *failed_ == owner.binding().key;
            throwing = throwing_;
        }
        if (const auto interrupted = operation.interruption()) { return {Availability::unknown, interrupted, {}}; }
        if (fail) {
            if (throwing == 1) { throw std::runtime_error("Probe exception is not a user diagnostic."); }
            if (throwing == 2) { throw 7; }
            return {Availability::unavailable, ResourceErrorCode::resource_unavailable, {}};
        }
        return delegate_.probe(owner, operation);
    }
private:
    const mock::MockResourceProbe delegate_;
    mutable std::mutex mutex_;
    mutable std::condition_variable_any wake_;
    std::optional<ResourceKey> target_, failed_;
    bool blocked_{false};
    bool ignore_deadline_{false};
    mutable bool entered_{false};
    unsigned throwing_{};
};

struct RuntimeProfileCase { const char* name; std::size_t contexts; RuntimeLifecycle phase; };
class RuntimeProfileTest : public testing::TestWithParam<RuntimeProfileCase> {};
TEST_P(RuntimeProfileTest, FirstProgressGateAndTopologyMatchInventory) {
    const auto scenario = GetParam();
    RegistryFixture fixture(scenario.name);
    LabRuntime engine({}, dependencies(fixture.catalog));
    ASSERT_TRUE(engine.start(fixture_path(scenario.name)).successful());
    const auto view = engine.view();
    ASSERT_NE(view, nullptr);
    EXPECT_EQ(view->status().lifecycle(), scenario.phase);
    const auto diagnostics = engine.diagnostics();
    EXPECT_EQ(diagnostics.workers.size(), scenario.contexts);
    EXPECT_TRUE(diagnostics.simulated);
    EXPECT_FALSE(diagnostics.resources_verified);
    EXPECT_FALSE(diagnostics.ready_for_control);
    for (const auto& observed : diagnostics.workers) {
        EXPECT_GT(observed.completed, 0);
        EXPECT_TRUE(observed.status.last_progress_at);
        EXPECT_TRUE(view->status().resource_fresh(observed.status.key, std::chrono::steady_clock::now(), 1s));
    }
    ASSERT_TRUE(engine.stop());
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
    EXPECT_EQ(engine.view()->status().lifecycle(), RuntimeLifecycle::stopped);
    EXPECT_EQ(view->status().lifecycle(), scenario.phase);  // Old immutable view is unchanged.
}
INSTANTIATE_TEST_SUITE_P(PortMatrix, RuntimeProfileTest, testing::Values(
    RuntimeProfileCase{"lab-1rs485-1eth.hardware.json", 2, RuntimeLifecycle::running},
    RuntimeProfileCase{"lab-2rs485-2eth.hardware.json", 4, RuntimeLifecycle::degraded},
    RuntimeProfileCase{"lab-3rs485-4eth.hardware.json", 7, RuntimeLifecycle::running}));

class RuntimePolicyTest : public testing::TestWithParam<unsigned> {};
TEST_P(RuntimePolicyTest, InvalidPolicyFailsBeforeResourceOwnership) {
    RegistryFixture fixture;
    LabRuntimePolicy policy;
    switch (GetParam()) {
        case 0: policy.max_workers = 0; break;
        case 1: policy.worker.queue_capacity = 65; break;
        case 2: policy.startup_timeout = std::chrono::milliseconds::max(); break;
        case 3: policy.shutdown_timeout = std::chrono::milliseconds::max(); break;
        case 4: policy.heartbeat_timeout = policy.worker.interval; break;
        case 5: policy.monitor_interval = 0ms; break;
        case 6: policy.worker.probe_timeout = 3s; break;
        default: FAIL() << "Invalid policy scenario.";
    }
    LabRuntime engine(policy, dependencies(fixture.catalog));
    const auto result = engine.start_profile(fixture.profile);
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::invalid_policy);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}
INSTANTIATE_TEST_SUITE_P(PolicyBounds, RuntimePolicyTest, testing::Range(0U, 7U));

TEST(LabRuntime, MissingConfigAndProductionProfileAreRejected) {
    LabRuntime missing;
    EXPECT_FALSE(missing.start(fixture_path("no-such-profile.json")).successful());
    EXPECT_FALSE(missing.diagnostics().profile_errors.empty());
    EXPECT_EQ(missing.view(), nullptr);
    const auto production = changed_profile([](auto& document) {
        document["environment"] = "production";
        document["rs485_ports"][0]["adapter"] = "linux_termios";
        document["rs485_ports"][0]["direction"] = {{"backend", "kernel_rs485"}, {"rts_active_high", true}};
    });
    LabRuntime engine;
    const auto result = engine.start_profile(production);
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::lab_required);
    EXPECT_EQ(engine.view(), nullptr);
}

TEST(LabRuntime, EmptyInventoryHasNoWorkersAndNoControlReadiness) {
    auto profile = changed_profile([](auto& document) {
        document["rs485_ports"] = nlohmann::json::array();
        document["ethernet_ports"] = nlohmann::json::array();
    });
    LabRuntime engine;
    ASSERT_TRUE(engine.start_profile(profile).successful());
    EXPECT_TRUE(engine.diagnostics().workers.empty());
    EXPECT_FALSE(engine.diagnostics().ready_for_control);
    EXPECT_EQ(engine.view()->status().lifecycle(), RuntimeLifecycle::running);
    EXPECT_TRUE(engine.stop());
}

TEST(LabRuntime, RequiredMissingResourceFailsWithoutPartialPublication) {
    RegistryFixture fixture;
    const auto empty = mock::MockResourceCatalog::build({});
    ASSERT_TRUE(empty.valid());
    LabRuntime engine({}, dependencies(empty.catalog));
    const auto result = engine.start_profile(fixture.profile);
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::resolution_failed);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(engine.diagnostics().lifecycle, RuntimeLifecycle::failed);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
    EXPECT_EQ(empty.catalog->active_lease_count(), 0);
}

class RuntimeInitFaultTest : public testing::TestWithParam<mock::InitializationFault> {};
TEST_P(RuntimeInitFaultTest, LaterRequiredFailureUnwindsAlreadyStartedWorker) {
    RegistryFixture fixture("lab-3rs485-4eth.hardware.json");
    std::vector<mock::MockResourceDefinition> definitions(fixture.catalog->resources().begin(), fixture.catalog->resources().end());
    for (auto& definition : definitions) {
        if (definition.kind == ResourceKind::rs485 && definition.selectors.front().value == fixture.profile->inventory().rs485_ports[1].device) {
            definition.initialization_fault = GetParam();
        }
    }
    auto catalog = mock::MockResourceCatalog::build(definitions);
    ASSERT_TRUE(catalog.valid());
    LabRuntime engine({}, dependencies(catalog.catalog));
    EXPECT_FALSE(engine.start_profile(fixture.profile).successful());
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
    EXPECT_EQ(catalog.catalog->active_lease_count(), 0);
    for (const auto& observed : engine.diagnostics().workers) { EXPECT_TRUE(observed.finished); }
}
INSTANTIATE_TEST_SUITE_P(BeforeAndAfterAcquire, RuntimeInitFaultTest,
    testing::Values(mock::InitializationFault::before_acquire, mock::InitializationFault::after_acquire));

TEST(LabRuntime, OptionalInitializationFailurePreservesTopologyAndDisablesContext) {
    const auto profile = optional_serial();
    const auto original = modeled(*profile);
    std::vector<mock::MockResourceDefinition> definitions(original->resources().begin(), original->resources().end());
    for (auto& definition : definitions) {
        if (definition.kind == ResourceKind::rs485) { definition.initialization_fault = mock::InitializationFault::after_acquire; }
    }
    auto catalog = mock::MockResourceCatalog::build(definitions);
    ASSERT_TRUE(catalog.valid());
    LabRuntime engine({}, dependencies(catalog.catalog));
    ASSERT_TRUE(engine.start_profile(profile).successful());
    const auto view = engine.view();
    const ResourceKey key{ResourceKind::rs485, "rs485_1"};
    EXPECT_EQ(view->status().lifecycle(), RuntimeLifecycle::degraded);
    EXPECT_TRUE(view->registry().find(key)->binding);
    EXPECT_EQ(view->status().find(key)->reason, ResourceErrorCode::resource_initialization_failed);
    EXPECT_EQ(engine.diagnostics().workers.size(), 1);
    EXPECT_EQ(engine.request_probe(key, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::stopped);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(catalog.catalog->active_lease_count(), 0);
}

class FailingWorkerFactory final : public ResourceWorkerFactory {
public:
    std::unique_ptr<ResourceWorker> create(std::unique_ptr<ResourceOwner> owner,
        std::shared_ptr<const ResourceProbe> probe, WorkerPolicy policy, std::stop_token parent) const override {
        if (calls_.fetch_add(1) == 1) { throw std::runtime_error("Simulated worker allocation failure."); }
        return ThreadResourceWorkerFactory{}.create(std::move(owner), std::move(probe), policy, parent);
    }
private:
    mutable std::atomic<unsigned> calls_{0};
};
TEST(LabRuntime, WorkerFactoryExceptionDoesNotLeakOwnersOrPublishPartialStartup) {
    RegistryFixture fixture;
    auto injected = dependencies(fixture.catalog);
    injected.workers = std::make_shared<FailingWorkerFactory>();
    LabRuntime engine({}, injected);
    EXPECT_FALSE(engine.start_profile(fixture.profile).successful());
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
}

class RuntimeProbeExceptionTest : public testing::TestWithParam<unsigned> {};
TEST_P(RuntimeProbeExceptionTest, ProbeExceptionCannotEscapeWorkerThread) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    probe->fail({ResourceKind::rs485, "rs485_1"}, GetParam());
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntime engine({}, injected);
    EXPECT_FALSE(engine.start_profile(fixture.profile).successful());
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}
INSTANTIATE_TEST_SUITE_P(StandardAndOtherExceptions, RuntimeProbeExceptionTest, testing::Values(1U, 2U));

TEST(LabRuntime, DoesNotPublishBeforeEveryRequiredWorkerHasFirstProgress) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    probe->block({ResourceKind::rs485, "rs485_1"});
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy; policy.worker.probe_timeout = 1500ms; policy.heartbeat_timeout = 2s;
    LabRuntime engine(policy, injected);
    RuntimeStartResult result;
    std::jthread starting([&] { result = engine.start_profile(fixture.profile); });
    ASSERT_TRUE(probe->wait_entered());
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(engine.diagnostics().lifecycle, RuntimeLifecycle::starting);
    EXPECT_EQ(engine.lifecycle(), RuntimeLifecycle::starting);
    probe->release();
    starting.join();
    ASSERT_TRUE(result.successful());
    EXPECT_EQ(engine.lifecycle(), RuntimeLifecycle::running);
    EXPECT_NE(engine.view(), nullptr);
    EXPECT_TRUE(engine.stop());
}

TEST(LabRuntime, StartupCancellationReleasesAllOwnersWithoutPublishing) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    probe->block({ResourceKind::rs485, "rs485_1"});
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy; policy.worker.probe_timeout = 1500ms; policy.heartbeat_timeout = 2s;
    LabRuntime engine(policy, injected);
    std::stop_source cancellation;
    RuntimeStartResult result;
    std::jthread starting([&] { result = engine.start_profile(fixture.profile, cancellation.get_token()); });
    ASSERT_TRUE(probe->wait_entered());
    cancellation.request_stop();
    starting.join();
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::cancelled);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(engine.diagnostics().lifecycle, RuntimeLifecycle::stopped);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

TEST(LabRuntime, FirstProgressStartupDeadlineCancelsCooperativeProbe) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    probe->block({ResourceKind::rs485, "rs485_1"});
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy; policy.startup_timeout = 150ms; policy.worker.probe_timeout = 1s; policy.heartbeat_timeout = 1500ms;
    LabRuntime engine(policy, injected);
    const auto result = engine.start_profile(fixture.profile);
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::startup_timeout);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

TEST(LabRuntime, RequiredResourceFailureAfterCommitStopsRuntime) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntime engine({}, injected);
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    probe->fail({ResourceKind::rs485, "rs485_1"});
    EXPECT_EQ(engine.request_probe({ResourceKind::rs485, "rs485_1"}, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    RuntimeDiagnostics diagnostics;
    ASSERT_TRUE(eventually([&] {
        diagnostics = engine.diagnostics();
        return diagnostics.lifecycle == RuntimeLifecycle::failed;
    }));
    ASSERT_TRUE(diagnostics.failure);
    EXPECT_EQ(diagnostics.failure->code, RuntimeError::worker_failed);
    EXPECT_TRUE(diagnostics.cleanup_complete);
    EXPECT_FALSE(diagnostics.cleanup_failure);
    const auto view = engine.view();
    ASSERT_NE(view, nullptr);
    EXPECT_EQ(view->status().lifecycle(), RuntimeLifecycle::failed);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

class HeartbeatFaultTest : public testing::TestWithParam<bool> {};
TEST_P(HeartbeatFaultTest, StalledWorkerIsCancelledWithoutInventingHeartbeat) {
    const auto profile = GetParam() ? RegistryFixture{}.profile : optional_serial();
    const auto catalog = modeled(*profile);
    auto probe = std::make_shared<ControlledProbe>(catalog);
    auto injected = dependencies(catalog); injected.probe = probe;
    LabRuntimePolicy policy;
    policy.worker.interval = 10ms; policy.worker.probe_timeout = 60ms;
    policy.heartbeat_timeout = 160ms; policy.monitor_interval = 5ms;
    LabRuntime engine(policy, injected);
    ASSERT_TRUE(engine.start_profile(profile).successful());
    const ResourceKey serial{ResourceKind::rs485, "rs485_1"};
    probe->block(serial, true);
    ASSERT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now() + 2s), ProbeEnqueueResult::accepted);
    ASSERT_TRUE(probe->wait_entered());
    const auto before = engine.view();
    const auto progress = before->status().find(serial)->last_progress_at;
    const auto expected = GetParam() ? RuntimeLifecycle::failed : RuntimeLifecycle::degraded;
    RuntimeDiagnostics diagnostics;
    ASSERT_TRUE(eventually([&] {
        diagnostics = engine.diagnostics();
        return diagnostics.lifecycle == expected;
    }));
    const auto after = engine.view();
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->status().find(serial)->last_progress_at, progress);
    EXPECT_EQ(after->status().find(serial)->reason, ResourceErrorCode::resource_deadline_exceeded);
    EXPECT_FALSE(after->status().resource_fresh(serial, std::chrono::steady_clock::now(), 1s));
    EXPECT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::stopped);
    if (GetParam()) {
        ASSERT_TRUE(diagnostics.failure);
        EXPECT_EQ(diagnostics.failure->code, RuntimeError::heartbeat_expired);
    } else {
        EXPECT_FALSE(diagnostics.failure);
        EXPECT_TRUE(eventually([&] { return catalog->active_lease_count() == 1; }));
    }
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(catalog->active_lease_count(), 0);
}
INSTANTIATE_TEST_SUITE_P(OptionalAndRequired, HeartbeatFaultTest, testing::Bool());

TEST(LabRuntime, BoundedProbeQueueRejectsFullAndDropsExpiredJobs) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy; policy.worker.queue_capacity = 2;
    LabRuntime engine(policy, injected);
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    const ResourceKey serial{ResourceKind::rs485, "rs485_1"};
    probe->block(serial);
    ASSERT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    ASSERT_TRUE(probe->wait_entered());
    const auto expires = std::chrono::steady_clock::now() + 20ms;
    EXPECT_EQ(engine.request_probe(serial, expires), ProbeEnqueueResult::accepted);
    EXPECT_EQ(engine.request_probe(serial, expires + 1s), ProbeEnqueueResult::accepted);
    EXPECT_EQ(engine.request_probe(serial, expires + 1s), ProbeEnqueueResult::full);
    EXPECT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now()), ProbeEnqueueResult::expired);
    std::this_thread::sleep_until(expires + 1ms);
    probe->release();
    ASSERT_TRUE(eventually([&] {
        for (const auto& worker : engine.diagnostics().workers) {
            if (worker.status.key == serial) { return worker.discarded >= 1 && worker.queued == 0; }
        }
        return false;
    }));
    EXPECT_TRUE(engine.stop());
}

TEST(LabRuntime, StopCancelsBlockedProbeAndDiscardsQueuedWork) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy; policy.worker.probe_timeout = 1s; policy.heartbeat_timeout = 1500ms;
    LabRuntime engine(policy, injected);
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    const ResourceKey serial{ResourceKind::rs485, "rs485_1"};
    probe->block(serial);
    ASSERT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    ASSERT_TRUE(probe->wait_entered());
    ASSERT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    ASSERT_EQ(engine.request_probe(serial, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    const auto began = std::chrono::steady_clock::now();
    EXPECT_TRUE(engine.stop());
    EXPECT_LT(std::chrono::steady_clock::now() - began, 5s);
    for (const auto& observed : engine.diagnostics().workers) {
        EXPECT_TRUE(observed.finished);
        EXPECT_EQ(observed.queued, 0);
        if (observed.status.key == serial) { EXPECT_GE(observed.discarded, 2); }
    }
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

TEST(LabRuntime, StopIsIdempotentAndConcurrentAndStartIsOneShot) {
    RegistryFixture fixture;
    LabRuntime engine({}, dependencies(fixture.catalog));
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    EXPECT_EQ(engine.start_profile(fixture.profile).failure->code, RuntimeError::invalid_state);
    std::atomic_bool invalid_lifecycle{false};
    std::binary_semaphore reader_started{0};
    std::jthread reader([&](std::stop_token stop) {
        EXPECT_EQ(engine.lifecycle(), RuntimeLifecycle::running);
        reader_started.release();
        while (!stop.stop_requested()) {
            const auto phase = engine.lifecycle();
            if (phase != RuntimeLifecycle::running && phase != RuntimeLifecycle::stopping &&
                phase != RuntimeLifecycle::stopped) { invalid_lifecycle = true; }
            std::this_thread::yield();
        }
    });
    ASSERT_TRUE(reader_started.try_acquire_for(2s));
    std::atomic<unsigned> success{0};
    std::vector<std::jthread> stoppers;
    for (unsigned i = 0; i < 4; ++i) { stoppers.emplace_back([&] { if (engine.stop()) { ++success; } }); }
    stoppers.clear();
    reader.request_stop();
    reader.join();
    EXPECT_FALSE(invalid_lifecycle.load());
    EXPECT_EQ(success.load(), 4);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(engine.diagnostics().lifecycle, RuntimeLifecycle::stopped);
    EXPECT_EQ(engine.lifecycle(), RuntimeLifecycle::stopped);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

TEST(LabRuntime, StopBeforeStartAndPreCancelledStartDoNotOwnResources) {
    RegistryFixture fixture;
    LabRuntime unused;
    EXPECT_TRUE(unused.stop());
    EXPECT_EQ(unused.start_profile(fixture.profile).failure->code, RuntimeError::invalid_state);
    std::stop_source stop; stop.request_stop();
    LabRuntime cancelled({}, dependencies(fixture.catalog));
    EXPECT_EQ(cancelled.start_profile(fixture.profile, stop.get_token()).failure->code, RuntimeError::cancelled);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

TEST(LabRuntime, DestructorJoinsWorkersWhileOldViewsRemainSafe) {
    RegistryFixture fixture;
    std::shared_ptr<const HardwareViewEnvelope> pinned;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        LabRuntime engine({}, dependencies(fixture.catalog));
        ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
        if (pinned) { EXPECT_EQ(engine.view(pinned->registry().version()), nullptr); }
        pinned = engine.view();
    }
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
    ASSERT_NE(pinned, nullptr);
    EXPECT_EQ(pinned->registry().find_port("rs485_1")->key.id, "rs485_1");
}

class NoEpoch final : public RuntimeEpochProvider {
public:
    EpochResult create(const ResourceOperation&) const override { return {std::nullopt, EpochError::entropy_unavailable}; }
};
TEST(LabRuntime, EpochFailureAndWorkerBudgetFailBeforeOwnership) {
    RegistryFixture fixture;
    auto injected = dependencies(fixture.catalog); injected.epochs = std::make_shared<NoEpoch>();
    LabRuntime no_epoch({}, injected);
    EXPECT_EQ(no_epoch.start_profile(fixture.profile).failure->code, RuntimeError::epoch_failed);
    EXPECT_EQ(no_epoch.view(), nullptr);
    LabRuntimePolicy policy; policy.max_workers = 1;
    LabRuntime too_many(policy, dependencies(fixture.catalog));
    EXPECT_EQ(too_many.start_profile(fixture.profile).failure->code, RuntimeError::invalid_policy);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

TEST(LabRuntime, OptionalFirstProbeDoesNotBlockRequiredStartup) {
    const auto profile = optional_serial();
    const auto catalog = modeled(*profile);
    auto probe = std::make_shared<ControlledProbe>(catalog);
    const ResourceKey serial{ResourceKind::rs485, "rs485_1"};
    probe->block(serial);
    auto injected = dependencies(catalog); injected.probe = probe;
    LabRuntimePolicy policy;
    policy.worker.interval = 10ms; policy.worker.probe_timeout = 1s;
    policy.heartbeat_timeout = 1500ms; policy.monitor_interval = 5ms;
    LabRuntime engine(policy, injected);
    ASSERT_TRUE(engine.start_profile(profile).successful());
    EXPECT_EQ(engine.view()->status().lifecycle(), RuntimeLifecycle::degraded);
    EXPECT_FALSE(engine.view()->status().find(serial)->last_progress_at);
    probe->release();
    ASSERT_TRUE(eventually([&] { return engine.view()->status().find(serial)->health == ResourceHealth::healthy; }));
    EXPECT_FALSE(engine.diagnostics().failure);
    EXPECT_EQ(catalog->active_lease_count(), 2);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

TEST(LabRuntime, EthernetLinkDownDoesNotBecomeMissingInterface) {
    RegistryFixture fixture;
    std::vector<mock::MockResourceDefinition> definitions(fixture.catalog->resources().begin(), fixture.catalog->resources().end());
    for (auto& definition : definitions) {
        if (definition.kind == ResourceKind::ethernet) { definition.link_state = LinkState::down; }
    }
    const auto catalog = mock::MockResourceCatalog::build(definitions);
    ASSERT_TRUE(catalog.valid());
    LabRuntime engine({}, dependencies(catalog.catalog));
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    const auto view = engine.view();
    const auto* nic = view->status().find({ResourceKind::ethernet, "eth_1"});
    ASSERT_NE(nic, nullptr);
    EXPECT_EQ(nic->simulated_link, LinkState::down);
    EXPECT_EQ(nic->availability, Availability::available);
    EXPECT_EQ(nic->health, ResourceHealth::healthy);
    EXPECT_EQ(view->status().lifecycle(), RuntimeLifecycle::running);
    EXPECT_TRUE(engine.stop());
}

TEST(ResourceWorkerContract, InvalidConstructionReleasesLease) {
    RegistryFixture fixture;
    const auto& binding = *report_entry(fixture.report, ResourceKind::rs485, "rs485_1").binding;
    const auto probe = std::make_shared<mock::MockResourceProbe>(fixture.catalog);
    SteadyClock clock;
    for (unsigned scenario = 0; scenario < 2; ++scenario) {
        auto acquired = mock::MockResourceFactory(fixture.catalog).create(binding, {clock, clock.now() + 1s});
        ASSERT_TRUE(acquired.successful());
        WorkerPolicy policy;
        if (scenario == 0) { policy.queue_capacity = 0; }
        EXPECT_THROW((void)ThreadResourceWorkerFactory{}.create(std::move(acquired.owner),
            scenario == 0 ? probe : nullptr, policy, {}), std::invalid_argument);
        EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
    }
}

TEST(MockProbeContract, RejectsDifferentCatalogAndInactiveOwner) {
    RegistryFixture fixture;
    const auto& binding = *report_entry(fixture.report, ResourceKind::rs485, "rs485_1").binding;
    SteadyClock clock;
    const ResourceOperation operation{clock, clock.now() + 1s};
    auto acquired = mock::MockResourceFactory(fixture.catalog).create(binding, operation);
    ASSERT_TRUE(acquired.successful());
    EXPECT_EQ(mock::MockResourceProbe(modeled(*fixture.profile)).probe(*acquired.owner, operation).error,
        ResourceErrorCode::resolution_contract_violation);
    EXPECT_EQ(mock::MockResourceProbe(fixture.catalog).probe(*acquired.owner, operation).availability, Availability::available);
    acquired.owner->release();
    EXPECT_EQ(mock::MockResourceProbe(fixture.catalog).probe(*acquired.owner, operation).error,
        ResourceErrorCode::resource_unavailable);
}

TEST(LabRuntime, ProbeDeadlineIsNotReportedAsMissingWorkerHeartbeat) {
    RegistryFixture fixture;
    auto probe = std::make_shared<ControlledProbe>(fixture.catalog);
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy;
    policy.worker.interval = 10ms; policy.worker.probe_timeout = 60ms;
    policy.heartbeat_timeout = 600ms; policy.monitor_interval = 5ms;
    LabRuntime engine(policy, injected);
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    const ResourceKey key{ResourceKind::rs485, "rs485_1"};
    probe->block(key);
    ASSERT_EQ(engine.request_probe(key, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    ASSERT_TRUE(eventually([&] { return engine.diagnostics().lifecycle == RuntimeLifecycle::failed; }));
    ASSERT_TRUE(engine.diagnostics().failure);
    EXPECT_EQ(engine.diagnostics().failure->code, RuntimeError::worker_failed);
    EXPECT_EQ(engine.diagnostics().failure->detail, ResourceErrorCode::resource_deadline_exceeded);
    EXPECT_TRUE(engine.stop());
}

class InvalidatingProbe final : public ResourceProbe {
public:
    explicit InvalidatingProbe(std::shared_ptr<const mock::MockResourceCatalog> catalog) : delegate_(std::move(catalog)) {}
    ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override {
        auto result = delegate_.probe(owner, operation);
        if (invalid.load() && owner.binding().key.kind == ResourceKind::rs485) { result.simulated_link = LinkState::up; }
        return result;
    }
    std::atomic<bool> invalid{false};
private:
    mock::MockResourceProbe delegate_;
};
TEST(LabRuntime, InvalidStatusProducerCannotLeaveCurrentRunningViewAfterFailure) {
    RegistryFixture fixture;
    auto probe = std::make_shared<InvalidatingProbe>(fixture.catalog);
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntime engine({}, injected);
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    probe->invalid = true;
    EXPECT_EQ(engine.request_probe({ResourceKind::rs485, "rs485_1"}, std::chrono::steady_clock::now() + 1s), ProbeEnqueueResult::accepted);
    ASSERT_TRUE(eventually([&] { return engine.diagnostics().lifecycle == RuntimeLifecycle::failed; }));
    EXPECT_EQ(engine.diagnostics().failure->code, RuntimeError::publish_failed);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

class CountedOwner final : public ResourceOwner {
public:
    CountedOwner(std::unique_ptr<ResourceOwner> owner, std::shared_ptr<std::atomic_size_t> releases)
        : owner_(std::move(owner)), releases_(std::move(releases)) {}
    ~CountedOwner() override { release(); }
    const ResourceBinding& binding() const noexcept override { return owner_->binding(); }
    bool active() const noexcept override { return owner_->active(); }
    void release() noexcept override {
        if (!released_.exchange(true)) { owner_->release(); ++*releases_; }
    }
private:
    std::unique_ptr<ResourceOwner> owner_;
    std::shared_ptr<std::atomic_size_t> releases_;
    std::atomic_bool released_{false};
};
class CountedFactory final : public ResourceFactory {
public:
    CountedFactory(std::shared_ptr<const mock::MockResourceCatalog> catalog,
                   std::shared_ptr<std::atomic_size_t> releases)
        : delegate_(std::move(catalog)), releases_(std::move(releases)) {}
    ResourceOwnerResult create(const ResourceBinding& binding, const ResourceOperation& operation) const override {
        auto result = delegate_.create(binding, operation);
        if (result.successful()) { result.owner = std::make_unique<CountedOwner>(std::move(result.owner), releases_); }
        return result;
    }
private:
    mock::MockResourceFactory delegate_;
    std::shared_ptr<std::atomic_size_t> releases_;
};
enum class ProbeStopResult { fault, unavailable, cancelled, successful };
class StopOnProbeReturn final : public ResourceProbe {
public:
    StopOnProbeReturn(std::shared_ptr<const mock::MockResourceCatalog> catalog,
                     std::stop_source cancellation, ProbeStopResult result)
        : delegate_(std::move(catalog)), cancellation_(std::move(cancellation)), result_(result) {}
    ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override {
        auto result = delegate_.probe(owner, operation);
        if (owner.binding().key.kind != ResourceKind::rs485) { return result; }
        if (!armed.exchange(false)) {
            if (!result.error && result.availability == Availability::available) { ++normal_results_; }
            return result;
        }
        before_stop_ = normal_results_.load();
        if (result_ == ProbeStopResult::fault) {
            result = {Availability::unavailable, ResourceErrorCode::resource_unavailable, {}};
        } else if (result_ == ProbeStopResult::unavailable) {
            result = {Availability::unavailable, {}, {}};
        } else if (result_ == ProbeStopResult::cancelled) {
            result = {Availability::unknown, ResourceErrorCode::resource_operation_cancelled, {}};
        }
        // The genuine result is already known before cancellation. Force the
        // exact return boundary on the real ThreadResourceWorker, not a double.
        cancellation_.request_stop();
        returned_.release();
        return result;
    }
    bool wait_returned() const { return returned_.try_acquire_for(2s); }
    std::uint64_t completed_before_stop() const { return before_stop_.load(); }
    mutable std::atomic_bool armed{false};
private:
    mock::MockResourceProbe delegate_;
    std::stop_source cancellation_;
    ProbeStopResult result_;
    mutable std::atomic_uint64_t normal_results_{0}, before_stop_{0};
    mutable std::binary_semaphore returned_{0};
};
struct ProbeStopCase { bool required; ProbeStopResult result; };
class ProbeStopBoundary : public testing::TestWithParam<ProbeStopCase> {};
TEST_P(ProbeStopBoundary, RealWorkerPreservesFaultAndDoesNotInventCancelledProgress) {
    const auto scenario = GetParam();
    const auto profile = scenario.required ? RegistryFixture{}.profile : optional_serial();
    const auto catalog = modeled(*profile);
    std::stop_source cancellation;
    auto probe = std::make_shared<StopOnProbeReturn>(catalog, cancellation, scenario.result);
    auto releases = std::make_shared<std::atomic_size_t>(0);
    auto injected = dependencies(catalog);
    injected.probe = probe;
    injected.resources = std::make_shared<CountedFactory>(catalog, releases);
    LabRuntime engine({}, injected);
    ASSERT_TRUE(engine.start_profile(profile, cancellation.get_token()).successful());
    const ResourceKey key{ResourceKind::rs485, "rs485_1"};
    ASSERT_TRUE(eventually([&] { return engine.view()->status().find(key)->health == ResourceHealth::healthy; }));
    const auto old = engine.view();
    ASSERT_NE(old, nullptr);
    probe->armed = true;
    ASSERT_TRUE(probe->wait_returned());
    ASSERT_TRUE(engine.stop());
    const auto diagnostics = engine.diagnostics();
    const auto view = engine.view();
    ASSERT_NE(view, nullptr);
    const bool fault = scenario.result == ProbeStopResult::fault || scenario.result == ProbeStopResult::unavailable;
    const auto observed = std::find_if(diagnostics.workers.begin(), diagnostics.workers.end(),
        [&](const auto& worker) { return worker.status.key == key; });
    ASSERT_NE(observed, diagnostics.workers.end());
    EXPECT_EQ(observed->completed, probe->completed_before_stop() + (fault ? 1U : 0U));
    EXPECT_EQ(view->status().find(key)->reason,
        fault ? std::optional(ResourceErrorCode::resource_unavailable) : std::nullopt);
    EXPECT_EQ(diagnostics.lifecycle, scenario.required && fault ? RuntimeLifecycle::failed : RuntimeLifecycle::stopped);
    if (scenario.required && fault) {
        ASSERT_TRUE(diagnostics.failure);
        EXPECT_EQ(diagnostics.failure->code, RuntimeError::worker_failed);
        EXPECT_EQ(diagnostics.failure->detail, ResourceErrorCode::resource_unavailable);
    } else { EXPECT_FALSE(diagnostics.failure); }
    EXPECT_EQ(old->status().find(key)->health, ResourceHealth::healthy);
    EXPECT_FALSE(view->status().resource_fresh(key, std::chrono::steady_clock::now(), 1s));
    EXPECT_TRUE(diagnostics.cleanup_complete);
    EXPECT_EQ(catalog->active_lease_count(), 0);
    EXPECT_EQ(releases->load(), 2);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(releases->load(), 2);
}
INSTANTIATE_TEST_SUITE_P(ProbeReturnShutdown, ProbeStopBoundary, testing::Values(
    ProbeStopCase{true, ProbeStopResult::fault}, ProbeStopCase{false, ProbeStopResult::fault},
    ProbeStopCase{true, ProbeStopResult::unavailable}, ProbeStopCase{false, ProbeStopResult::unavailable},
    ProbeStopCase{true, ProbeStopResult::cancelled}, ProbeStopCase{true, ProbeStopResult::successful}));

TEST(LabRuntime, ReorderedOptionalBindingsKeepIdentityDuringCollection) {
    const auto profile = changed_profile([](auto& document) {
        // Expand using the existing larger fixture, then reorder both collections.
        std::ifstream input(fixture_path("lab-3rs485-4eth.hardware.json"), std::ios::binary);
        document = nlohmann::json::parse(input);
        document["rs485_ports"][0]["required"] = false;
        std::reverse(document["rs485_ports"].begin(), document["rs485_ports"].end());
        std::reverse(document["ethernet_ports"].begin(), document["ethernet_ports"].end());
    });
    const auto& serial = profile->inventory().rs485_ports;
    const auto optional = std::find_if(serial.begin(), serial.end(), [](const auto& port) { return !port.required; });
    ASSERT_NE(optional, serial.end());
    const ResourceKey missing{ResourceKind::rs485, optional->id};
    const auto original = modeled(*profile);
    std::vector<mock::MockResourceDefinition> definitions(original->resources().begin(), original->resources().end());
    std::erase_if(definitions, [&](const auto& definition) {
        return definition.kind == ResourceKind::rs485 && definition.selectors.front().value == optional->device;
    });
    auto built = mock::MockResourceCatalog::build(definitions);
    ASSERT_TRUE(built.valid());
    LabRuntime engine({}, dependencies(built.catalog));
    ASSERT_TRUE(engine.start_profile(profile).successful());
    const auto old = engine.view();
    ASSERT_NE(old, nullptr);
    const auto old_revision = old->status().revision();
    ASSERT_TRUE(eventually([&] { return engine.view()->status().revision() > old->status().revision(); }));
    const auto current = engine.view();
    for (const auto& entry : current->registry().entries()) {
        const auto* status = current->status().find(entry.key);
        ASSERT_NE(status, nullptr);
        if (entry.key == missing) {
            EXPECT_EQ(status->availability, Availability::unavailable);
            EXPECT_EQ(status->reason, ResourceErrorCode::resource_not_found);
        } else if (entry.outcome == ResolutionOutcome::resolved) {
            EXPECT_EQ(status->health, ResourceHealth::healthy);
        } else { EXPECT_EQ(status->health, ResourceHealth::not_applicable); }
    }
    EXPECT_EQ(current->status().lifecycle(), RuntimeLifecycle::degraded);
    EXPECT_GT(current->status().revision(), old_revision);
    EXPECT_EQ(old->status().revision(), old_revision);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(built.catalog->active_lease_count(), 0);
}

class SlowHealthyProbe final : public ResourceProbe {
public:
    explicit SlowHealthyProbe(std::shared_ptr<const mock::MockResourceCatalog> catalog)
        : delegate_(std::move(catalog)) {}
    ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override {
        if (owner.binding().key.kind == ResourceKind::rs485) {
            std::mutex mutex;
            std::condition_variable_any wake;
            std::unique_lock lock(mutex);
            wake.wait_until(lock, operation.cancellation, operation.clock.now() + 700ms, [] { return false; });
            auto result = delegate_.probe(owner, operation);
            if (!result.error) { completed.release(); }
            return result;
        }
        return delegate_.probe(owner, operation);
    }
    mutable std::counting_semaphore<16> completed{0};
private:
    mock::MockResourceProbe delegate_;
};

TEST(LabRuntime, SlowProbeWithinDeadlineRemainsHealthyAcrossFullProbeCycle) {
    RegistryFixture fixture;
    auto probe = std::make_shared<SlowHealthyProbe>(fixture.catalog);
    auto injected = dependencies(fixture.catalog); injected.probe = probe;
    LabRuntimePolicy policy;
    policy.worker.interval = 20ms; policy.worker.probe_timeout = 1000ms;
    policy.heartbeat_timeout = 1200ms; policy.startup_timeout = 2s;
    LabRuntime engine(policy, injected);
    ASSERT_TRUE(engine.start_profile(fixture.profile).successful());
    ASSERT_TRUE(probe->completed.try_acquire_for(2s));
    ASSERT_TRUE(probe->completed.try_acquire_for(2s));
    EXPECT_EQ(engine.lifecycle(), RuntimeLifecycle::running);
    EXPECT_FALSE(engine.diagnostics().failure);
    EXPECT_TRUE(engine.stop());
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}

class HeartbeatBudget : public testing::TestWithParam<int> {};
TEST_P(HeartbeatBudget, RejectsOverlappingProbeAndHeartbeatBudgetsBeforeOwnership) {
    RegistryFixture fixture;
    LabRuntimePolicy policy;
    policy.worker.interval = 100ms; policy.worker.probe_timeout = 2000ms;
    policy.heartbeat_timeout = std::chrono::milliseconds(GetParam());
    LabRuntime engine(policy, dependencies(fixture.catalog));
    const auto result = engine.start_profile(fixture.profile);
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::invalid_policy);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(fixture.catalog->active_lease_count(), 0);
}
INSTANTIATE_TEST_SUITE_P(ProbeCycle, HeartbeatBudget, testing::Values(600, 2000, 2099, 2100));

class ProbeStartBoundary : public testing::TestWithParam<ProbeStopCase> {};
TEST_P(ProbeStartBoundary, RealWorkerKeepsStartupFaultThroughCancellationAndCleanup) {
    const auto scenario = GetParam();
    const auto profile = scenario.required ? RegistryFixture{}.profile : optional_serial();
    const auto catalog = modeled(*profile);
    std::stop_source cancellation;
    auto probe = std::make_shared<StopOnProbeReturn>(catalog, cancellation, scenario.result);
    auto releases = std::make_shared<std::atomic_size_t>(0);
    auto injected = dependencies(catalog);
    injected.probe = probe;
    injected.resources = std::make_shared<CountedFactory>(catalog, releases);
    probe->armed = true;
    LabRuntime engine({}, injected);
    const auto result = engine.start_profile(profile, cancellation.get_token());
    ASSERT_TRUE(result.failure);
    const bool fault = scenario.result == ProbeStopResult::fault || scenario.result == ProbeStopResult::unavailable;
    EXPECT_EQ(result.failure->code, scenario.required && fault ? RuntimeError::initialization_failed : RuntimeError::cancelled);
    if (scenario.required && fault) { EXPECT_EQ(result.failure->detail, ResourceErrorCode::resource_unavailable); }
    const auto diagnostics = engine.diagnostics();
    EXPECT_TRUE(diagnostics.cleanup_complete);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(catalog->active_lease_count(), 0);
    EXPECT_EQ(releases->load(), diagnostics.workers.size());
    ASSERT_FALSE(diagnostics.workers.empty());
    EXPECT_EQ(diagnostics.workers.front().completed, fault ? 1U : 0U);
}
INSTANTIATE_TEST_SUITE_P(ProbeReturnStartup, ProbeStartBoundary, testing::Values(
    ProbeStopCase{true, ProbeStopResult::fault}, ProbeStopCase{false, ProbeStopResult::fault},
    ProbeStopCase{true, ProbeStopResult::unavailable}, ProbeStopCase{false, ProbeStopResult::unavailable},
    ProbeStopCase{true, ProbeStopResult::cancelled}, ProbeStopCase{true, ProbeStopResult::successful}));

}  // namespace
