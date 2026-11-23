#include <sbk_edge/runtime/runtime_core.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <semaphore>
#include <stdexcept>

namespace {
using namespace sbk::edge;
using namespace domain;
using namespace platform;
using namespace runtime;
using namespace std::chrono_literals;

struct Counters {
    std::atomic_size_t owners{0};
    std::atomic_size_t preparations{0};
};
class TestOwner final : public ResourceOwner {
public:
    TestOwner(ResourceBinding binding, std::shared_ptr<Counters> counters)
        : binding_(std::move(binding)), counters_(std::move(counters)) { ++counters_->owners; }
    ~TestOwner() override { release(); }
    const ResourceBinding& binding() const noexcept override { return binding_; }
    bool active() const noexcept override { return active_; }
    void release() noexcept override {
        if (active_) { active_ = false; --counters_->owners; }
    }
private:
    const ResourceBinding binding_;
    const std::shared_ptr<Counters> counters_;
    bool active_{true};
};
class TestFactory final : public ResourceFactory {
public:
    explicit TestFactory(std::shared_ptr<Counters> counters) : counters_(std::move(counters)) {}
    ResourceOwnerResult create(const ResourceBinding& binding, const ResourceOperation&) const override {
        return {std::make_unique<TestOwner>(binding, counters_), {}};
    }
private:
    const std::shared_ptr<Counters> counters_;
};
class TestProbe final : public ResourceProbe {
public:
    ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override {
        if (const auto error = operation.interruption()) { return {Availability::unknown, error, {}}; }
        return {Availability::available, {}, owner.binding().simulated_link};
    }
};
class TestEpochs final : public RuntimeEpochProvider {
public:
    EpochResult create(const ResourceOperation&) const override {
        RuntimeEpoch epoch;
        epoch.bytes[0] = 1;
        return {epoch, {}};
    }
};

enum class PreparationFault { none, missing_factory, missing_probe, rejection, exception, incomplete_report };
class TestBackend final : public RuntimeBackend {
public:
    explicit TestBackend(std::shared_ptr<Counters> counters, PreparationFault fault = PreparationFault::none)
        : counters_(std::move(counters)), fault_(fault) {}
    RuntimePreparation prepare(const HardwareProfile& profile, const ResourceOperation&) const override {
        ++counters_->preparations;
        if (fault_ == PreparationFault::exception) { throw std::runtime_error("Private backend detail"); }
        if (fault_ == PreparationFault::rejection) {
            return {{}, {}, {}, RuntimeFailure{RuntimeError::lab_required, {}, {}}};
        }
        RuntimePreparation result;
        result.resources = std::make_shared<TestFactory>(counters_);
        result.probe = std::make_shared<TestProbe>();
        const auto& inventory = profile.inventory();
        // The fixture is the existing 1-RS485/1-Ethernet lab profile. These are
        // test doubles implementing only the public contracts; no mock library.
        const auto& serial = inventory.rs485_ports.at(0);
        const auto& ethernet = inventory.ethernet_ports.at(0);
        const ResourceBinding serial_binding{{ResourceKind::rs485, serial.id},
            {ResourceSelectorKind::device_path, serial.device}, serial.adapter,
            {"mock:rs485:core-test"}, 1, SimulationProvenance::explicit_catalog, {}};
        const ResourceBinding ethernet_binding{{ResourceKind::ethernet, ethernet.id},
            {ResourceSelectorKind::interface_name, ethernet.selector}, "mock_ethernet",
            {"mock:ethernet:core-test"}, 1, SimulationProvenance::explicit_catalog, LinkState::up};
        result.report.entries.push_back({serial_binding.key, serial.required, serial_binding.adapter,
            serial_binding.selector, ResolutionOutcome::resolved, serial_binding.physical_id,
            serial_binding, {}, "/rs485_ports/0"});
        result.report.entries.push_back({ethernet_binding.key, ethernet.required, ethernet_binding.adapter,
            ethernet_binding.selector, ResolutionOutcome::resolved, ethernet_binding.physical_id,
            ethernet_binding, {}, "/ethernet_ports/0"});
        for (const auto& peripheral : inventory.peripherals) {
            const auto kind = peripheral.kind == "wifi" ? ResourceKind::wifi :
                peripheral.kind == "bluetooth" ? ResourceKind::bluetooth :
                peripheral.kind == "cellular" ? ResourceKind::cellular :
                peripheral.kind == "rtc" ? ResourceKind::rtc : ResourceKind::watchdog;
            result.report.entries.push_back({{kind, {}}, false, {}, {}, ResolutionOutcome::not_declared,
                {}, {}, {}, "/" + peripheral.kind});
        }
        if (fault_ == PreparationFault::missing_factory) { result.resources.reset(); }
        if (fault_ == PreparationFault::missing_probe) { result.probe.reset(); }
        if (fault_ == PreparationFault::incomplete_report) { result.report.entries.pop_back(); }
        return result;
    }
private:
    const std::shared_ptr<Counters> counters_;
    const PreparationFault fault_;
};
std::shared_ptr<const HardwareProfile> profile() {
    auto result = config::HardwareConfigLoader{}.load_profile_file(
        std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-1rs485-1eth.hardware.json");
    if (!result.valid()) { throw std::runtime_error("Cannot load core test profile."); }
    return result.profile;
}
RuntimeCoreDependencies dependencies(const std::shared_ptr<Counters>& counters,
                                     PreparationFault fault = PreparationFault::none) {
    return {std::make_shared<TestBackend>(counters, fault), {}, std::make_shared<TestEpochs>()};
}

TEST(RuntimeCore, InjectedBackendRunsWorkersAndPreservesImmutableView) {
    const auto counters = std::make_shared<Counters>();
    RuntimeCore engine({}, dependencies(counters));
    ASSERT_TRUE(engine.start_profile(profile()).successful());
    const auto old = engine.view();
    ASSERT_NE(old, nullptr);
    EXPECT_EQ(counters->preparations, 1);
    EXPECT_EQ(counters->owners, 2);
    EXPECT_EQ(old->status().lifecycle(), RuntimeLifecycle::running);
    EXPECT_EQ(engine.diagnostics().workers.size(), 2);
    EXPECT_TRUE(engine.diagnostics().simulated);
    EXPECT_FALSE(engine.diagnostics().resources_verified);
    EXPECT_FALSE(engine.diagnostics().ready_for_control);
    EXPECT_EQ(engine.request_probe({ResourceKind::rs485, "rs485_1"}, std::chrono::steady_clock::now() + 1s),
        ProbeEnqueueResult::accepted);
    ASSERT_TRUE(engine.stop());
    EXPECT_EQ(counters->owners, 0);
    EXPECT_EQ(engine.view(old->registry().version())->status().lifecycle(), RuntimeLifecycle::stopped);
    EXPECT_EQ(old->status().lifecycle(), RuntimeLifecycle::running);
    EXPECT_EQ(engine.start_profile(profile()).failure->code, RuntimeError::invalid_state);
}

TEST(RuntimeCore, OwnsDependenciesAndCleansWorkersBeforeDestruction) {
    const auto counters = std::make_shared<Counters>();
    std::shared_ptr<const HardwareViewEnvelope> old;
    {
        auto injected = dependencies(counters);
        const std::weak_ptr<const RuntimeBackend> backend = injected.backend;
        RuntimeCore engine({}, std::move(injected));
        EXPECT_FALSE(backend.expired());
        ASSERT_TRUE(engine.start_profile(profile()).successful());
        old = engine.view();
    }
    EXPECT_EQ(counters->owners, 0);
    ASSERT_NE(old, nullptr);
    EXPECT_EQ(old->status().lifecycle(), RuntimeLifecycle::running);
}

class MissingCoreDependency : public testing::TestWithParam<unsigned> {};
TEST_P(MissingCoreDependency, FailsWithoutFallbackOrPartialPublication) {
    const auto counters = std::make_shared<Counters>();
    auto injected = dependencies(counters, GetParam() == 2 ? PreparationFault::missing_factory :
        GetParam() == 3 ? PreparationFault::missing_probe : PreparationFault::none);
    if (GetParam() == 0) { injected.backend.reset(); }
    if (GetParam() == 1) { injected.epochs.reset(); }
    RuntimeCore engine({}, std::move(injected));
    const auto result = engine.start_profile(profile());
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::invalid_dependencies);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(counters->preparations, GetParam() < 2 ? 0 : 1);
    EXPECT_EQ(counters->owners, 0);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
}
INSTANTIATE_TEST_SUITE_P(RequiredDependencies, MissingCoreDependency, testing::Range(0U, 4U));

class CorePreparationFailure : public testing::TestWithParam<bool> {};
TEST_P(CorePreparationFailure, RejectsOrContainsBackendFailureBeforeOwnership) {
    const auto counters = std::make_shared<Counters>();
    RuntimeCore engine({}, dependencies(counters, GetParam() ? PreparationFault::exception : PreparationFault::rejection));
    const auto result = engine.start_profile(profile());
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, GetParam() ? RuntimeError::internal_error : RuntimeError::lab_required);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(counters->owners, 0);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
}
INSTANTIATE_TEST_SUITE_P(BackendFailures, CorePreparationFailure, testing::Bool());

TEST(RuntimeCore, RegistryStillValidatesPreparedReportBeforeOwnership) {
    const auto counters = std::make_shared<Counters>();
    RuntimeCore engine({}, dependencies(counters, PreparationFault::incomplete_report));
    const auto result = engine.start_profile(profile());
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::registry_failed);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(counters->owners, 0);
}

TEST(RuntimeCore, PreCancelledStartupDoesNotPrepareBackend) {
    const auto counters = std::make_shared<Counters>();
    RuntimeCore engine({}, dependencies(counters));
    std::stop_source cancellation;
    cancellation.request_stop();
    const auto result = engine.start_profile(profile(), cancellation.get_token());
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::cancelled);
    EXPECT_EQ(counters->preparations, 0);
    EXPECT_EQ(counters->owners, 0);
    EXPECT_EQ(engine.diagnostics().lifecycle, RuntimeLifecycle::stopped);
}

class CancellingWorker final : public ResourceWorker {
public:
    CancellingWorker(std::unique_ptr<ResourceOwner> owner, std::stop_source cancellation)
        : owner_(std::move(owner)), cancellation_(std::move(cancellation)) {}
    bool start() override { return true; }
    ProbeEnqueueResult enqueue_probe(MonotonicTime) override { return ProbeEnqueueResult::stopped; }
    WorkerObservation observation() const override {
        // Deterministically cancel after the coordinator's stop check, before
        // it consumes a worker's cancellation result at the first-progress gate.
        cancellation_.request_stop();
        WorkerObservation observed;
        observed.status.key = owner_->binding().key;
        observed.status.observed_at = std::chrono::steady_clock::now();
        observed.status.health = ResourceHealth::failed;
        observed.status.reason = ResourceErrorCode::resource_operation_cancelled;
        observed.started = true;
        observed.finished = true;
        return observed;
    }
    void request_stop() noexcept override { owner_->release(); }
    bool wait_stopped(MonotonicTime) override { return true; }
    void join() override { owner_->release(); }
private:
    const std::unique_ptr<ResourceOwner> owner_;
    const std::stop_source cancellation_;
};
class CancellingWorkers final : public ResourceWorkerFactory {
public:
    explicit CancellingWorkers(std::stop_source cancellation) : cancellation_(std::move(cancellation)) {}
    std::unique_ptr<ResourceWorker> create(std::unique_ptr<ResourceOwner> owner,
        std::shared_ptr<const ResourceProbe>, WorkerPolicy, std::stop_token) const override {
        return std::make_unique<CancellingWorker>(std::move(owner), cancellation_);
    }
private:
    const std::stop_source cancellation_;
};
TEST(RuntimeCore, CancellationDuringFirstObservationIsNotAnInitializationFailure) {
    const auto counters = std::make_shared<Counters>();
    std::stop_source cancellation;
    auto injected = dependencies(counters);
    injected.workers = std::make_shared<CancellingWorkers>(cancellation);
    RuntimeCore engine({}, std::move(injected));
    const auto result = engine.start_profile(profile(), cancellation.get_token());
    ASSERT_TRUE(result.failure);
    EXPECT_EQ(result.failure->code, RuntimeError::cancelled);
    EXPECT_EQ(engine.view(), nullptr);
    EXPECT_EQ(engine.diagnostics().lifecycle, RuntimeLifecycle::stopped);
    EXPECT_TRUE(engine.diagnostics().cleanup_complete);
    EXPECT_EQ(counters->owners, 0);
}

struct ShutdownObservationControl {
    std::stop_source cancellation;
    std::atomic_bool armed{false};
    std::atomic_bool observed_once{false};
    std::binary_semaphore observed{0};
    bool genuine_fault{false};
};
class ShutdownObservationWorker final : public ResourceWorker {
public:
    ShutdownObservationWorker(std::unique_ptr<ResourceOwner> owner,
        std::shared_ptr<ShutdownObservationControl> control, std::stop_token parent)
        : owner_(std::move(owner)), control_(std::move(control)), parent_(parent) {}
    bool start() override { return true; }
    ProbeEnqueueResult enqueue_probe(MonotonicTime) override { return ProbeEnqueueResult::accepted; }
    WorkerObservation observation() const override {
        WorkerObservation result;
        result.status.key = owner_->binding().key;
        result.status.observed_at = std::chrono::steady_clock::now();
        result.status.last_progress_at = result.status.observed_at;
        result.status.availability = Availability::available;
        result.status.health = ResourceHealth::healthy;
        result.status.simulated_link = owner_->binding().simulated_link;
        result.started = true;
        result.completed = 1;
        if (control_->armed.load() && result.status.key.kind == ResourceKind::rs485) {
            // The coordinator already passed its loop stop check. Force the
            // interleaving before returning either clean-stop or real-fault data.
            control_->cancellation.request_stop();
            if (!control_->observed_once.exchange(true)) { control_->observed.release(); }
            if (control_->genuine_fault) {
                result.status.reason = ResourceErrorCode::resource_unavailable;
                result.status.availability = Availability::unavailable;
            }
        }
        if (parent_.stop_requested()) {
            result.status.health = result.status.reason ? ResourceHealth::failed : ResourceHealth::stopped;
            result.finished = true;
        }
        return result;
    }
    void request_stop() noexcept override { owner_->release(); }
    bool wait_stopped(MonotonicTime) override { return true; }
    void join() override { owner_->release(); }
private:
    const std::unique_ptr<ResourceOwner> owner_;
    const std::shared_ptr<ShutdownObservationControl> control_;
    const std::stop_token parent_;
};
class ShutdownObservationWorkers final : public ResourceWorkerFactory {
public:
    explicit ShutdownObservationWorkers(std::shared_ptr<ShutdownObservationControl> control) : control_(std::move(control)) {}
    std::unique_ptr<ResourceWorker> create(std::unique_ptr<ResourceOwner> owner,
        std::shared_ptr<const ResourceProbe>, WorkerPolicy, std::stop_token parent) const override {
        return std::make_unique<ShutdownObservationWorker>(std::move(owner), control_, parent);
    }
private:
    const std::shared_ptr<ShutdownObservationControl> control_;
};
class ShutdownObservation : public testing::TestWithParam<bool> {};
TEST_P(ShutdownObservation, DistinguishesCleanStopFromRealFaultAfterLoopStopCheck) {
    const auto counters = std::make_shared<Counters>();
    const auto control = std::make_shared<ShutdownObservationControl>();
    control->genuine_fault = GetParam();
    auto injected = dependencies(counters);
    injected.workers = std::make_shared<ShutdownObservationWorkers>(control);
    RuntimeCore engine({}, std::move(injected));
    ASSERT_TRUE(engine.start_profile(profile(), control->cancellation.get_token()).successful());
    control->armed.store(true);
    ASSERT_TRUE(control->observed.try_acquire_for(2s));
    ASSERT_TRUE(engine.stop());
    const auto diagnostics = engine.diagnostics();
    EXPECT_TRUE(diagnostics.cleanup_complete);
    EXPECT_EQ(counters->owners, 0);
    if (GetParam()) {
        ASSERT_TRUE(diagnostics.failure);
        EXPECT_EQ(diagnostics.failure->code, RuntimeError::worker_failed);
        EXPECT_EQ(diagnostics.failure->detail, ResourceErrorCode::resource_unavailable);
        EXPECT_EQ(diagnostics.lifecycle, RuntimeLifecycle::failed);
    } else {
        EXPECT_FALSE(diagnostics.failure);
        EXPECT_EQ(diagnostics.lifecycle, RuntimeLifecycle::stopped);
    }
}
INSTANTIATE_TEST_SUITE_P(ShutdownBoundary, ShutdownObservation, testing::Bool());
}  // namespace
