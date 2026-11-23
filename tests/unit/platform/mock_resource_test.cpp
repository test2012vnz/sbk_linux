#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/platform/mock/mock_resource_backend.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace domain;
using namespace platform;
using namespace platform::mock;
using namespace std::chrono_literals;

class ManualClock final : public MonotonicClock {
public:
    TimePoint value{};
    TimePoint now() const noexcept override { return value; }
};

// Advances time or requests cancellation at a specific operation checkpoint,
// exercising acquisition rollback without wall-clock sleeps or scheduling races.
class CheckpointClock final : public MonotonicClock {
public:
    explicit CheckpointClock(unsigned trigger, std::stop_source* cancellation = nullptr)
        : trigger_(trigger), cancellation_(cancellation) {}
    TimePoint now() const noexcept override {
        const auto call = calls_.fetch_add(1) + 1;
        if (call >= trigger_) {
            if (cancellation_) { cancellation_->request_stop(); }
            else { return TimePoint{} + 2s; }
        }
        return TimePoint{};
    }
private:
    unsigned trigger_;
    std::stop_source* cancellation_;
    mutable std::atomic<unsigned> calls_{0};
};

HardwareInventory inventory(const char* fixture = "lab-1rs485-1eth.hardware.json") {
    config::HardwareConfigLoader loader;
    const auto result = loader.load_file(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab" / fixture);
    if (!result.valid()) { throw std::runtime_error("Lab fixture failed validation."); }
    return *result.inventory;
}

std::shared_ptr<const MockResourceCatalog> model(const HardwareInventory& value) {
    auto result = MockResourceCatalog::from_inventory(value);
    if (!result.valid()) { throw std::runtime_error("Lab model construction failed."); }
    return std::move(result.catalog);
}

std::vector<MockResourceDefinition> definitions(const HardwareInventory& value) {
    const auto catalog = model(value);
    const auto resources = catalog->resources();
    return {resources.begin(), resources.end()};
}

std::shared_ptr<const MockResourceCatalog> explicit_catalog(const std::vector<MockResourceDefinition>& values) {
    auto result = MockResourceCatalog::build(values);
    if (!result.valid()) { throw std::runtime_error("Explicit catalog construction failed."); }
    return std::move(result.catalog);
}

ResolutionReport resolve(const HardwareInventory& value, std::shared_ptr<const MockResourceCatalog> catalog) {
    ManualClock clock;
    return MockResourceResolver(std::move(catalog)).resolve(value, {clock, clock.now() + 1s});
}

const ResourceResolution& entry(const ResolutionReport& report, ResourceKind kind, std::string_view id = {}) {
    const auto found = std::find_if(report.entries.begin(), report.entries.end(), [&](const auto& item) {
        return item.key.kind == kind && item.key.id == id;
    });
    if (found == report.entries.end()) { throw std::runtime_error("Resolution entry is missing."); }
    return *found;
}

ResourceBinding serial_binding(const HardwareInventory& value, const std::shared_ptr<const MockResourceCatalog>& catalog) {
    const auto report = resolve(value, catalog);
    const auto& item = entry(report, ResourceKind::rs485, value.rs485_ports.front().id);
    if (!item.binding) { throw std::runtime_error("Serial resource did not resolve."); }
    return *item.binding;
}

struct ProfileCase { const char* file; std::size_t serial; std::size_t ethernet; std::size_t unsupported; };
class MockProfileTest : public testing::TestWithParam<ProfileCase> {};

TEST_P(MockProfileTest, ConfiguredPortsResolveAndHaveIndependentOwners) {
    const auto test = GetParam();
    const auto value = inventory(test.file);
    const auto catalog = model(value);
    const auto report = resolve(value, catalog);
    ASSERT_TRUE(report.resolution_allowed());
    EXPECT_EQ(report.entries.size(), test.serial + test.ethernet + 5);
    EXPECT_EQ(report.diagnostic_total(), test.unsupported);
    MockResourceFactory factory(catalog);
    ManualClock clock;
    std::vector<std::unique_ptr<ResourceOwner>> owners;
    for (const auto& item : report.entries) {
        if (item.outcome != ResolutionOutcome::resolved) { continue; }
        ASSERT_TRUE(item.binding);
        EXPECT_EQ(item.binding->provenance, SimulationProvenance::inventory_model);
        auto result = factory.create(*item.binding, {clock, clock.now() + 1s});
        ASSERT_TRUE(result.successful());
        EXPECT_TRUE(result.owner->active());
        EXPECT_EQ(result.owner->binding().key, item.key);
        owners.push_back(std::move(result.owner));
    }
    EXPECT_EQ(owners.size(), test.serial + test.ethernet);
    EXPECT_EQ(catalog->active_lease_count(), owners.size());
    owners.clear();
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

INSTANTIATE_TEST_SUITE_P(PortMatrix, MockProfileTest, testing::Values(
    ProfileCase{"lab-1rs485-1eth.hardware.json", 1, 1, 0},
    ProfileCase{"lab-2rs485-2eth.hardware.json", 2, 2, 5},
    ProfileCase{"lab-3rs485-4eth.hardware.json", 3, 4, 0}));

TEST(MockResolver, CollectionOrderAndLogicalRenamePreservePhysicalBinding) {
    auto value = inventory("lab-3rs485-4eth.hardware.json");
    const auto catalog = model(value);
    const auto original = resolve(value, catalog);
    std::reverse(value.rs485_ports.begin(), value.rs485_ports.end());
    std::reverse(value.ethernet_ports.begin(), value.ethernet_ports.end());
    const auto reordered = resolve(value, catalog);
    const auto rebuilt = resolve(value, model(value));
    for (const auto& item : original.entries) {
        if (!item.binding) { continue; }
        ASSERT_TRUE(entry(reordered, item.key.kind, item.key.id).binding);
        EXPECT_EQ(entry(reordered, item.key.kind, item.key.id).binding->physical_id, item.binding->physical_id);
        EXPECT_EQ(entry(rebuilt, item.key.kind, item.key.id).binding->physical_id, item.binding->physical_id);
    }
    const auto physical = entry(original, ResourceKind::rs485, "rs485_1").binding->physical_id;
    value.rs485_ports.back().id = "renamed_bus";
    EXPECT_EQ(entry(resolve(value, catalog), ResourceKind::rs485, "renamed_bus").binding->physical_id, physical);
}

TEST(MockResolver, RequiredMissingDoesNotCreateResourcesOrOwners) {
    const auto value = inventory();
    auto resources = definitions(value);
    std::erase_if(resources, [](const auto& item) { return item.kind == ResourceKind::rs485; });
    const auto catalog = explicit_catalog(resources);
    const auto report = resolve(value, catalog);
    EXPECT_FALSE(report.resolution_allowed());
    const auto& missing = entry(report, ResourceKind::rs485, "rs485_1");
    EXPECT_EQ(missing.reason, ResourceErrorCode::resource_not_found);
    EXPECT_FALSE(missing.binding);
    EXPECT_EQ(catalog->resources().size(), 1);
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

TEST(MockResolver, OptionalMissingRemainsInReportWithReason) {
    auto value = inventory();
    value.rs485_ports.front().required = false;
    auto resources = definitions(value);
    std::erase_if(resources, [](const auto& item) { return item.kind == ResourceKind::rs485; });
    const auto report = resolve(value, explicit_catalog(resources));
    EXPECT_TRUE(report.resolution_allowed());
    EXPECT_EQ(report.entries.size(), 7);
    EXPECT_EQ(entry(report, ResourceKind::rs485, "rs485_1").reason, ResourceErrorCode::resource_not_found);
}

TEST(MockResolver, PeripheralPresentAndAbsentAreNotReportedAsResolved) {
    auto value = inventory("lab-2rs485-2eth.hardware.json");
    const auto catalog = model(value);
    auto report = resolve(value, catalog);
    EXPECT_TRUE(report.resolution_allowed());
    for (const auto kind : {ResourceKind::wifi, ResourceKind::bluetooth, ResourceKind::cellular,
                            ResourceKind::rtc, ResourceKind::watchdog}) {
        EXPECT_EQ(entry(report, kind).reason, ResourceErrorCode::adapter_not_supported);
        EXPECT_FALSE(entry(report, kind).binding);
    }
    value.peripherals.front().required = true;
    EXPECT_FALSE(resolve(value, catalog).resolution_allowed());
    const auto absent = inventory();
    report = resolve(absent, model(absent));
    EXPECT_EQ(entry(report, ResourceKind::rtc).outcome, ResolutionOutcome::not_declared);
    EXPECT_FALSE(entry(report, ResourceKind::rtc).reason);
}

class SerialAliasTest : public testing::TestWithParam<bool> {};
TEST_P(SerialAliasTest, OptionalAliasesConflictEvenWhenResourceIsUnavailable) {
    auto value = inventory("lab-2rs485-2eth.hardware.json");
    for (auto& port : value.rs485_ports) { port.required = false; }
    auto resources = definitions(value);
    std::erase_if(resources, [](const auto& item) { return item.kind == ResourceKind::rs485; });
    MockResourceDefinition bus{ResourceKind::rs485, {"mock:rs485:shared"},
        {{ResourceSelectorKind::device_path, value.rs485_ports[0].device},
         {ResourceSelectorKind::device_path, value.rs485_ports[1].device}}};
    bus.available = GetParam();
    resources.push_back(std::move(bus));
    const auto report = resolve(value, explicit_catalog(resources));
    EXPECT_FALSE(report.resolution_allowed());
    for (const auto& port : value.rs485_ports) {
        const auto& item = entry(report, ResourceKind::rs485, port.id);
        EXPECT_EQ(item.reason, ResourceErrorCode::physical_resource_conflict);
        EXPECT_TRUE(item.observed_physical_id);
        EXPECT_FALSE(item.binding);
    }
}
INSTANTIATE_TEST_SUITE_P(Availability, SerialAliasTest, testing::Bool());

TEST(MockResolver, CrossSelectorEthernetAliasIsAConflict) {
    auto value = inventory();
    value.ethernet_ports.push_back({"eth_2", SelectorKind::mac_address, "AA:BB:CC:DD:EE:01", false});
    auto resources = definitions(inventory());
    for (auto& item : resources) {
        if (item.kind == ResourceKind::ethernet) {
            item.selectors.push_back({ResourceSelectorKind::mac_address, "aa:bb:cc:dd:ee:01"});
        }
    }
    const auto report = resolve(value, explicit_catalog(resources));
    EXPECT_FALSE(report.resolution_allowed());
    EXPECT_EQ(entry(report, ResourceKind::ethernet, "eth_1").reason, ResourceErrorCode::physical_resource_conflict);
    EXPECT_EQ(entry(report, ResourceKind::ethernet, "eth_2").reason, ResourceErrorCode::physical_resource_conflict);
}

TEST(MockResolver, SelectorMatchingDifferentResourcesIsAmbiguous) {
    const auto value = inventory();
    auto resources = definitions(value);
    resources.push_back({ResourceKind::ethernet, {"mock:ethernet:another"},
        {{ResourceSelectorKind::interface_name, "labeth0"}}});
    const auto report = resolve(value, explicit_catalog(resources));
    EXPECT_FALSE(report.resolution_allowed());
    EXPECT_EQ(entry(report, ResourceKind::ethernet, "eth_1").reason, ResourceErrorCode::resource_ambiguous);
    EXPECT_FALSE(entry(report, ResourceKind::ethernet, "eth_1").binding);
}

TEST(MockResolver, AllEthernetSelectorKindsResolveWithoutHostNICs) {
    auto value = inventory();
    auto resources = definitions(value);
    for (auto& item : resources) {
        if (item.kind == ResourceKind::ethernet) {
            item.selectors.push_back({ResourceSelectorKind::mac_address, "AA:BB:CC:DD:EE:01"});
            item.selectors.push_back({ResourceSelectorKind::device_tree_path, "/soc/ethernet@1000"});
        }
    }
    const auto catalog = explicit_catalog(resources);
    for (const auto& selector : std::vector<EthernetPort>{
             {"eth_1", SelectorKind::interface_name, "labeth0", true},
             {"eth_1", SelectorKind::mac_address, "aa:BB:cc:DD:ee:01", true},
             {"eth_1", SelectorKind::device_tree_path, "/soc/ethernet@1000", true}}) {
        value.ethernet_ports.front() = selector;
        const auto report = resolve(value, catalog);
        ASSERT_TRUE(report.resolution_allowed());
        EXPECT_EQ(entry(report, ResourceKind::ethernet, "eth_1").binding->physical_id.value,
                  "mock:ethernet:resource-1");
    }
}

TEST(MockResolver, EthernetLinkDownDoesNotMakeNICDisappear) {
    const auto value = inventory();
    auto resources = definitions(value);
    for (auto& item : resources) { if (item.kind == ResourceKind::ethernet) { item.link_state = LinkState::down; } }
    const auto catalog = explicit_catalog(resources);
    const auto report = resolve(value, catalog);
    EXPECT_TRUE(report.resolution_allowed());
    const auto& nic = entry(report, ResourceKind::ethernet, "eth_1");
    ASSERT_TRUE(nic.binding);
    EXPECT_EQ(nic.binding->simulated_link, LinkState::down);
    ManualClock clock;
    auto owner = MockResourceFactory(catalog).create(*nic.binding, {clock, clock.now() + 1s});
    ASSERT_TRUE(owner.successful());
    EXPECT_TRUE(owner.owner->active());
}

TEST(MockResolver, UnavailableResourcePreservesIdentityWithoutGrantingBinding) {
    const auto value = inventory();
    auto resources = definitions(value);
    for (auto& item : resources) { if (item.kind == ResourceKind::rs485) { item.available = false; } }
    const auto report = resolve(value, explicit_catalog(resources));
    EXPECT_FALSE(report.resolution_allowed());
    const auto& item = entry(report, ResourceKind::rs485, "rs485_1");
    EXPECT_EQ(item.reason, ResourceErrorCode::resource_unavailable);
    EXPECT_TRUE(item.observed_physical_id);
    EXPECT_FALSE(item.binding);
}

TEST(MockResolver, RealAdapterIsNotReplacedByMock) {
    auto value = inventory();
    const auto catalog = model(value);
    value.rs485_ports.front().adapter = "linux_termios";
    value.rs485_ports.front().direction_backend = "kernel_rs485";
    const auto report = resolve(value, catalog);
    EXPECT_FALSE(report.resolution_allowed());
    EXPECT_EQ(entry(report, ResourceKind::rs485, "rs485_1").reason, ResourceErrorCode::adapter_not_supported);
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

TEST(MockResolver, ProductionProfileIsRejectedEvenWithMockCatalog) {
    auto value = inventory();
    const auto catalog = model(value);
    value.environment = Environment::production;
    const auto report = resolve(value, catalog);
    ASSERT_TRUE(report.batch_error);
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::lab_environment_required);
    EXPECT_FALSE(report.resolution_allowed());
    EXPECT_TRUE(report.entries.empty());
    EXPECT_FALSE(MockResourceCatalog::from_inventory(value).valid());
}

TEST(MockResolver, EmptyTopologyAndAbsentSingletonsAreValid) {
    auto value = inventory();
    value.rs485_ports.clear();
    value.ethernet_ports.clear();
    const auto catalog = model(value);
    const auto report = resolve(value, catalog);
    EXPECT_TRUE(report.resolution_allowed());
    EXPECT_EQ(report.entries.size(), 5);
    EXPECT_TRUE(report.diagnostics.empty());
    EXPECT_TRUE(catalog->resources().empty());
}

TEST(MockResolver, DuplicateLogicalIDIsRejectedAtBoundary) {
    auto value = inventory();
    const auto catalog = model(value);
    value.ethernet_ports.front().id = value.rs485_ports.front().id;
    const auto report = resolve(value, catalog);
    ASSERT_TRUE(report.batch_error);
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::resolution_contract_violation);
    EXPECT_FALSE(report.resolution_allowed());
}

TEST(MockResolver, ResourceLimitIsCheckedBeforeReportAllocation) {
    auto value = inventory();
    const auto catalog = model(value);
    value.rs485_ports.resize(65, value.rs485_ports.front());
    const auto report = resolve(value, catalog);
    ASSERT_TRUE(report.batch_error);
    EXPECT_TRUE(report.entries.empty());
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::resolution_contract_violation);
}

TEST(MockResolver, DiagnosticTruncationCannotHideRequiredFailure) {
    auto value = inventory();
    const auto sample = value.rs485_ports.front();
    value.rs485_ports.clear();
    value.ethernet_ports.clear();
    for (unsigned i = 0; i < 64; ++i) {
        auto port = sample;
        port.id = "bus_" + std::to_string(i);
        port.device = "/dev/lab-" + std::to_string(i);
        port.required = false;
        value.rs485_ports.push_back(std::move(port));
    }
    value.rs485_ports.back().id = "zz_required";
    value.rs485_ports.back().required = true;
    const auto report = resolve(value, explicit_catalog({}));
    EXPECT_FALSE(report.resolution_allowed());
    EXPECT_EQ(report.entries.size(), 69);
    EXPECT_EQ(report.diagnostic_total(), 64);
    EXPECT_EQ(report.diagnostics.size(), max_resource_diagnostics);
    EXPECT_TRUE(report.diagnostics_truncated());
    for (const auto& item : report.diagnostics) {
        EXPECT_LE(item.message.size(), max_resource_message_bytes);
        EXPECT_EQ(item.message.find("/dev/lab-"), std::string::npos);
    }
}

TEST(MockResolver, PortAndSingletonNamesDoNotCollide) {
    auto value = inventory();
    value.rs485_ports.front().id = "rtc";
    const auto report = resolve(value, model(value));
    EXPECT_TRUE(report.resolution_allowed());
    EXPECT_EQ(entry(report, ResourceKind::rs485, "rtc").outcome, ResolutionOutcome::resolved);
    EXPECT_EQ(entry(report, ResourceKind::rtc).outcome, ResolutionOutcome::not_declared);
}

TEST(MockResolver, ExpiredOrCancelledOperationHasNoPartialResult) {
    const auto value = inventory();
    const auto catalog = model(value);
    ManualClock clock;
    MockResourceResolver resolver(catalog);
    auto report = resolver.resolve(value, {clock, clock.now()});
    ASSERT_TRUE(report.batch_error);
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::resource_deadline_exceeded);
    EXPECT_TRUE(report.entries.empty());
    std::stop_source cancellation;
    cancellation.request_stop();
    report = resolver.resolve(value, {clock, clock.now() + 1s, cancellation.get_token()});
    ASSERT_TRUE(report.batch_error);
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::resource_operation_cancelled);
    CheckpointClock advancing(3);
    report = resolver.resolve(value, {advancing, MonotonicClock::TimePoint{} + 1s});
    ASSERT_TRUE(report.batch_error);
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::resource_deadline_exceeded);
    EXPECT_TRUE(report.entries.empty());
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

TEST(MockResolver, UnboundedDeadlineAndNullCatalogAreRejected) {
    const auto value = inventory();
    ManualClock clock;
    auto report = MockResourceResolver(model(value)).resolve(value, {clock, MonotonicClock::TimePoint::max()});
    ASSERT_TRUE(report.batch_error);
    EXPECT_EQ(report.batch_error->code, ResourceErrorCode::resolution_contract_violation);
    report = MockResourceResolver(nullptr).resolve(value, {clock, clock.now() + 1s});
    EXPECT_FALSE(report.resolution_allowed());
}

TEST(MockCatalog, DefinitionsAreCopiedWithoutMutableCallerAliases) {
    const auto value = inventory();
    auto resources = definitions(value);
    const auto catalog = explicit_catalog(resources);
    for (auto& item : resources) {
        item.available = false;
        item.selectors.clear();
        item.initialization_fault = InitializationFault::after_acquire;
    }
    const auto report = resolve(value, catalog);
    ASSERT_TRUE(report.resolution_allowed());
    EXPECT_EQ(entry(report, ResourceKind::rs485, "rs485_1").binding->provenance, SimulationProvenance::explicit_catalog);
    ManualClock clock;
    EXPECT_TRUE(MockResourceFactory(catalog).create(serial_binding(value, catalog), {clock, clock.now() + 1s}).successful());
}

TEST(MockCatalog, CatalogAndSelectorLimitsAreEnforced) {
    const auto value = inventory();
    auto resources = definitions(value);
    resources.resize(max_mock_resources + 1, resources.front());
    EXPECT_FALSE(MockResourceCatalog::build(resources).valid());
    resources = definitions(value);
    resources.front().selectors.resize(max_mock_selectors + 1, resources.front().selectors.front());
    EXPECT_FALSE(MockResourceCatalog::build(resources).valid());
    resources = definitions(value);
    resources.front().selectors.front().value.assign(257, 'a');
    EXPECT_FALSE(MockResourceCatalog::build(resources).valid());
}

TEST(MockCatalog, DuplicateIdentityAndNoncanonicalSelectorsAreRejected) {
    const auto value = inventory();
    auto resources = definitions(value);
    resources.push_back(resources.front());
    EXPECT_FALSE(MockResourceCatalog::build(resources).valid());
    resources = definitions(value);
    for (auto& item : resources) {
        if (item.kind == ResourceKind::rs485) { item.selectors.front().value = "/dev/../tty0"; }
    }
    EXPECT_FALSE(MockResourceCatalog::build(resources).valid());
    resources = definitions(value);
    for (auto& item : resources) {
        if (item.kind == ResourceKind::ethernet) {
            item.selectors.push_back({ResourceSelectorKind::mac_address, "AA:BB:CC:DD:EE:01"});
            item.selectors.push_back({ResourceSelectorKind::mac_address, "aa:bb:cc:dd:ee:01"});
        }
    }
    EXPECT_FALSE(MockResourceCatalog::build(resources).valid());
}

TEST(MockFactory, ExclusiveLeaseIsSharedAcrossFactoriesAndReleaseIsIdempotent) {
    const auto value = inventory();
    const auto catalog = model(value);
    const auto binding = serial_binding(value, catalog);
    MockResourceFactory first(catalog), second(catalog);
    ManualClock clock;
    const ResourceOperation operation{clock, clock.now() + 1s};
    auto held = first.create(binding, operation);
    ASSERT_TRUE(held.successful());
    const auto refused = second.create(binding, operation);
    ASSERT_TRUE(refused.error);
    EXPECT_EQ(refused.error->code, ResourceErrorCode::resource_initialization_failed);
    EXPECT_EQ(catalog->active_lease_count(), 1);
    held.owner->release();
    held.owner->release();
    EXPECT_FALSE(held.owner->active());
    auto replacement = second.create(binding, operation);
    ASSERT_TRUE(replacement.successful());
    held.owner.reset();  // Destruction of an old released owner must not clear the new lease.
    EXPECT_EQ(catalog->active_lease_count(), 1);
    EXPECT_FALSE(first.create(binding, operation).successful());
    replacement.owner.reset();
    EXPECT_EQ(catalog->active_lease_count(), 0);
    EXPECT_TRUE(first.create(binding, operation).successful());
}

TEST(MockFactory, ConcurrentAcquisitionHasExactlyOneOwner) {
    const auto value = inventory();
    const auto catalog = model(value);
    const auto binding = serial_binding(value, catalog);
    constexpr std::size_t contenders = 8;
    std::barrier start(static_cast<std::ptrdiff_t>(contenders));
    std::vector<ResourceOwnerResult> results(contenders);
    std::vector<std::jthread> threads;
    ManualClock clock;
    const ResourceOperation operation{clock, clock.now() + 1s};
    for (std::size_t i = 0; i < contenders; ++i) {
        threads.emplace_back([&, i] {
            MockResourceFactory factory(catalog);
            start.arrive_and_wait();
            results[i] = factory.create(binding, operation);
        });
    }
    threads.clear();
    EXPECT_EQ(std::count_if(results.begin(), results.end(), [](const auto& item) { return item.successful(); }), 1);
    EXPECT_EQ(catalog->active_lease_count(), 1);
    results.clear();
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

TEST(MockFactory, OwnerKeepsItsMetadataAndLeaseStorageAlive) {
    ManualClock clock;
    std::unique_ptr<ResourceOwner> owner;
    ResourceBinding saved;
    {
        const auto value = inventory();
        const auto catalog = model(value);
        saved = serial_binding(value, catalog);
        auto result = MockResourceFactory(catalog).create(saved, {clock, clock.now() + 1s});
        ASSERT_TRUE(result.successful());
        owner = std::move(result.owner);
    }
    EXPECT_TRUE(owner->active());
    EXPECT_EQ(owner->binding().physical_id, saved.physical_id);
    owner->release();
    EXPECT_FALSE(owner->active());
    EXPECT_EQ(owner->binding().key, saved.key);
}

class InitializationFaultTest : public testing::TestWithParam<InitializationFault> {};
TEST_P(InitializationFaultTest, FailureDoesNotLeakAcquiredResource) {
    const auto value = inventory();
    auto resources = definitions(value);
    for (auto& item : resources) { if (item.kind == ResourceKind::rs485) { item.initialization_fault = GetParam(); } }
    const auto catalog = explicit_catalog(resources);
    const auto report = resolve(value, catalog);
    ASSERT_TRUE(report.resolution_allowed());  // Resolution cannot certify initialization.
    const auto binding = serial_binding(value, catalog);
    ManualClock clock;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        const auto result = MockResourceFactory(catalog).create(binding, {clock, clock.now() + 1s});
        ASSERT_TRUE(result.error);
        EXPECT_EQ(result.error->code, ResourceErrorCode::resource_initialization_failed);
        EXPECT_EQ(result.error->stage, ResourceStage::initialization);
        EXPECT_EQ(catalog->active_lease_count(), 0);
    }
}
INSTANTIATE_TEST_SUITE_P(BeforeAndAfterLease, InitializationFaultTest,
    testing::Values(InitializationFault::before_acquire, InitializationFault::after_acquire));

struct InterruptionCase { unsigned checkpoint; bool cancel; };
class FactoryInterruptionTest : public testing::TestWithParam<InterruptionCase> {};
TEST_P(FactoryInterruptionTest, InterruptionAfterAcquireReleasesLease) {
    const auto value = inventory();
    const auto catalog = model(value);
    const auto binding = serial_binding(value, catalog);
    const auto test = GetParam();
    std::stop_source cancellation;
    CheckpointClock clock(test.checkpoint, test.cancel ? &cancellation : nullptr);
    auto failed = MockResourceFactory(catalog).create(binding,
        {clock, MonotonicClock::TimePoint{} + 1s, cancellation.get_token()});
    ASSERT_TRUE(failed.error);
    EXPECT_EQ(failed.error->code, test.cancel ? ResourceErrorCode::resource_operation_cancelled
                                            : ResourceErrorCode::resource_deadline_exceeded);
    EXPECT_EQ(catalog->active_lease_count(), 0);
    ManualClock fresh;
    EXPECT_TRUE(MockResourceFactory(catalog).create(binding, {fresh, fresh.now() + 1s}).successful());
}
INSTANTIATE_TEST_SUITE_P(AcquiredAndConstructedOwner, FactoryInterruptionTest, testing::Values(
    InterruptionCase{3, false}, InterruptionCase{4, false}, InterruptionCase{3, true}, InterruptionCase{4, true}));

TEST(MockFactory, BindingFromDifferentCatalogInstanceIsRejected) {
    const auto value = inventory();
    const auto first = model(value);
    const auto second = model(value);
    ManualClock clock;
    const auto result = MockResourceFactory(second).create(serial_binding(value, first), {clock, clock.now() + 1s});
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->code, ResourceErrorCode::resolution_contract_violation);
    EXPECT_EQ(second->active_lease_count(), 0);
}

class InvalidBindingTest : public testing::TestWithParam<unsigned> {};
TEST_P(InvalidBindingTest, ForgedBindingCannotAcquireResource) {
    const auto value = inventory();
    const auto catalog = model(value);
    auto binding = serial_binding(value, catalog);
    switch (GetParam()) {
        case 0: binding.physical_id.value = "mock:rs485:unknown"; break;
        case 1: binding.selector.value = "/dev/not-in-catalog"; break;
        case 2: binding.adapter = "linux_termios"; break;
        case 3: binding.key.id.assign(65, 'a'); break;
        case 4: binding.provenance = SimulationProvenance::explicit_catalog; break;
        case 5: binding.simulated_link = LinkState::up; break;
        default: FAIL() << "Unexpected binding test case.";
    }
    ManualClock clock;
    const auto result = MockResourceFactory(catalog).create(binding, {clock, clock.now() + 1s});
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->code, ResourceErrorCode::resolution_contract_violation);
    EXPECT_EQ(catalog->active_lease_count(), 0);
}
INSTANTIATE_TEST_SUITE_P(BindingFields, InvalidBindingTest, testing::Range(0U, 6U));

TEST(MockFactory, ExpiredCancelledAndNullFactoryCannotAcquire) {
    const auto value = inventory();
    const auto catalog = model(value);
    const auto binding = serial_binding(value, catalog);
    ManualClock clock;
    auto result = MockResourceFactory(catalog).create(binding, {clock, clock.now()});
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->code, ResourceErrorCode::resource_deadline_exceeded);
    std::stop_source cancellation;
    cancellation.request_stop();
    result = MockResourceFactory(catalog).create(binding, {clock, clock.now() + 1s, cancellation.get_token()});
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->code, ResourceErrorCode::resource_operation_cancelled);
    result = MockResourceFactory(nullptr).create(binding, {clock, clock.now() + 1s});
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->code, ResourceErrorCode::resolution_contract_violation);
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

TEST(MockFactory, CallerCanUnwindPartialStartupWithoutLeakingEarlierOwners) {
    const auto value = inventory("lab-2rs485-2eth.hardware.json");
    auto resources = definitions(value);
    for (auto& item : resources) {
        if (item.kind == ResourceKind::rs485 && item.selectors.front().value == value.rs485_ports[1].device) {
            item.initialization_fault = InitializationFault::after_acquire;
        }
    }
    const auto catalog = explicit_catalog(resources);
    const auto report = resolve(value, catalog);
    ManualClock clock;
    MockResourceFactory factory(catalog);
    std::vector<std::unique_ptr<ResourceOwner>> prepared;
    auto first = factory.create(*entry(report, ResourceKind::rs485, "rs485_1").binding, {clock, clock.now() + 1s});
    ASSERT_TRUE(first.successful());
    prepared.push_back(std::move(first.owner));
    const auto second = factory.create(*entry(report, ResourceKind::rs485, "rs485_2").binding, {clock, clock.now() + 1s});
    EXPECT_FALSE(second.successful());
    EXPECT_EQ(catalog->active_lease_count(), 1);
    prepared.clear();
    EXPECT_EQ(catalog->active_lease_count(), 0);
}

struct EthernetSelectorCase { const char* name; bool valid; };
class EthernetSelectorNameTest : public testing::TestWithParam<EthernetSelectorCase> {};
TEST_P(EthernetSelectorNameTest, CatalogAndInventoryAgreeOnLinuxNames) {
    const auto scenario = GetParam();
    auto value = inventory();
    value.ethernet_ports.front().selector = scenario.name;
    EXPECT_EQ(MockResourceCatalog::from_inventory(value).valid(), scenario.valid);
    const MockResourceDefinition definition{ResourceKind::ethernet, {"mock:ethernet:name-test"},
        {{ResourceSelectorKind::interface_name, scenario.name}}};
    EXPECT_EQ(MockResourceCatalog::build(std::span(&definition, 1)).valid(), scenario.valid);
}
INSTANTIATE_TEST_SUITE_P(LinuxInterfaceNames, EthernetSelectorNameTest, testing::Values(
    EthernetSelectorCase{".", false}, EthernetSelectorCase{"..", false},
    EthernetSelectorCase{"eth.0", true}, EthernetSelectorCase{".eth", true}, EthernetSelectorCase{"..eth", true}));
}  // namespace
