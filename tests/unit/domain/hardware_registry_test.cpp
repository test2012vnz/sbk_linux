#include "../registry_fixture.hpp"

#include <gtest/gtest.h>

namespace {
using namespace sbk::edge::test;

class RegistryProfileTest : public testing::TestWithParam<const char*> {};
TEST_P(RegistryProfileTest, ImmutableInventoryAndStableIDLookup) {
    RegistryFixture fixture(GetParam());
    const auto registry = fixture.registry();
    EXPECT_EQ(registry->entries().size(), fixture.report.entries.size());
    EXPECT_EQ(registry->profile().sha256(), fixture.profile->sha256());
    const auto* serial = registry->find_port("rs485_1");
    ASSERT_NE(serial, nullptr);
    const auto original = serial->binding->physical_id;
    std::reverse(fixture.report.entries.begin(), fixture.report.entries.end());
    auto rebuilt = fixture.registry();
    EXPECT_EQ(rebuilt->find_port("rs485_1")->binding->physical_id, original);
    report_entry(fixture.report, ResourceKind::rs485, "rs485_1").binding->physical_id.value = "mutated";
    fixture.report.entries.clear();
    fixture.profile.reset();
    EXPECT_EQ(registry->find_port("rs485_1")->binding->physical_id, original);
    EXPECT_EQ(registry->find_port("does_not_exist"), nullptr);
}
INSTANTIATE_TEST_SUITE_P(PortMatrix, RegistryProfileTest, testing::Values(
    "lab-1rs485-1eth.hardware.json", "lab-2rs485-2eth.hardware.json", "lab-3rs485-4eth.hardware.json"));

class TamperedReportTest : public testing::TestWithParam<unsigned> {};
TEST_P(TamperedReportTest, InvalidReportCannotBuildCandidate) {
    RegistryFixture fixture;
    auto& serial = report_entry(fixture.report, ResourceKind::rs485, "rs485_1");
    switch (GetParam()) {
        case 0: fixture.report.entries.pop_back(); break;
        case 1: fixture.report.entries.push_back(serial); break;
        case 2: serial.required = false; break;
        case 3: serial.adapter = "linux_termios"; break;
        case 4: serial.selector->value = "/dev/another"; break;
        case 5: serial.binding->key.id = "eth_1"; break;
        case 6: serial.binding->physical_id.value = "mock:rs485:wrong"; break;
        case 7: serial.binding->backend_context_id = 0; break;
        case 8: serial.binding->backend_context_id += 1; break;
        case 9: serial.binding->provenance = SimulationProvenance::explicit_catalog; break;
        case 10: serial.config_path = "/rs485_ports/55"; break;
        case 11: serial.binding.reset(); break;
        case 12: serial.observed_physical_id.reset(); break;
        case 13: serial.outcome = ResolutionOutcome::not_declared; break;
        case 14: serial.reason = ResourceErrorCode::resource_operation_cancelled; break;
        case 15: serial.binding->simulated_link = LinkState::up; break;
        case 16: serial.binding->adapter = "another"; break;
        case 17: serial.binding->selector.value = "/dev/another"; break;
        case 18: serial.key.id.assign(65, 'a'); break;
        case 19: fixture.report.entries.back() = serial; break;
        case 20: serial.key.id = "unknown_logical"; break;
        default: FAIL() << "Unknown report scenario.";
    }
    EXPECT_FALSE(build_registry(fixture.profile, fixture.report, fixture.version).successful());
}
INSTANTIATE_TEST_SUITE_P(CompletenessIdentityAndBinding, TamperedReportTest, testing::Range(0U, 21U));

TEST(HardwareRegistry, RequiredMissingIsRejectedEvenWithoutDiagnostics) {
    RegistryFixture fixture;
    auto& serial = report_entry(fixture.report, ResourceKind::rs485, "rs485_1");
    serial.outcome = ResolutionOutcome::unresolved;
    serial.reason = ResourceErrorCode::resource_not_found;
    serial.binding.reset();
    serial.observed_physical_id.reset();
    fixture.report.diagnostics.clear();
    const auto result = build_registry(fixture.profile, fixture.report, fixture.version);
    EXPECT_EQ(result.error, RegistryError::required_resource_unavailable);
}

TEST(HardwareRegistry, KnownUnavailableIdentityStillParticipatesInConflictChecks) {
    RegistryFixture fixture("lab-2rs485-2eth.hardware.json");
    // Both declarations are required here: conflict must not be hidden by an
    // unavailable outcome or an empty diagnostic projection.
    auto& first = report_entry(fixture.report, ResourceKind::rs485, "rs485_1");
    auto& second = report_entry(fixture.report, ResourceKind::rs485, "rs485_2");
    second.outcome = ResolutionOutcome::unresolved;
    second.reason = ResourceErrorCode::resource_unavailable;
    second.observed_physical_id = first.observed_physical_id;
    second.binding.reset();
    fixture.report.diagnostics.clear();
    EXPECT_EQ(build_registry(fixture.profile, fixture.report, fixture.version).error, RegistryError::physical_resource_conflict);
}

TEST(HardwareRegistry, OptionalPeripheralReasonAndAbsentDeclarationArePreserved) {
    RegistryFixture fixture("lab-2rs485-2eth.hardware.json");
    const auto registry = fixture.registry();
    const auto* rtc = registry->find({ResourceKind::rtc, {}});
    ASSERT_NE(rtc, nullptr);
    EXPECT_FALSE(rtc->binding);
    EXPECT_EQ(rtc->reason, ResourceErrorCode::adapter_not_supported);
    RegistryFixture absent;
    EXPECT_EQ(absent.registry()->find({ResourceKind::rtc, {}})->outcome, ResolutionOutcome::not_declared);
}

TEST(HardwareRegistry, BatchErrorNullProfileAndInvalidVersionAreRejected) {
    RegistryFixture fixture;
    EXPECT_EQ(build_registry(nullptr, fixture.report, fixture.version).error, RegistryError::invalid_profile);
    auto version = fixture.version;
    version.epoch = {};
    EXPECT_EQ(build_registry(fixture.profile, fixture.report, version).error, RegistryError::registry_version_mismatch);
    version = fixture.version;
    version.generation = 2;
    EXPECT_FALSE(build_registry(fixture.profile, fixture.report, version).successful());
    fixture.report.batch_error = ResourceDiagnostic{};
    EXPECT_FALSE(build_registry(fixture.profile, fixture.report, fixture.version).successful());
}

TEST(ResourceStatus, InitialResolutionDoesNotImplyAvailabilityOrHealth) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    const auto update = initial_status(*registry, now);
    const auto built = build_status_snapshot(*registry, update, 1, now);
    ASSERT_TRUE(built.successful());
    const auto* serial = built.snapshot->find({ResourceKind::rs485, "rs485_1"});
    ASSERT_NE(serial, nullptr);
    EXPECT_EQ(serial->availability, Availability::unknown);
    EXPECT_EQ(serial->health, ResourceHealth::not_started);
    EXPECT_FALSE(serial->last_progress_at);
    EXPECT_FALSE(built.snapshot->resource_fresh(serial->key, now, 1s));
}

class InvalidStatusTest : public testing::TestWithParam<unsigned> {};
TEST_P(InvalidStatusTest, InvalidSnapshotIsRejected) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    auto update = progressed_status(*registry, now);
    auto& serial = update.resources.front();
    switch (GetParam()) {
        case 0: update.resources.pop_back(); break;
        case 1: update.resources.push_back(serial); break;
        case 2: serial.key.id = "unknown"; break;
        case 3: serial.last_progress_at = now + 1ns; break;
        case 4: serial.last_progress_at.reset(); break;
        case 5: serial.observed_at = now + 1ns; break;
        case 6: update.observed_at = now + 1ns; break;
        case 7: serial.availability = Availability::unavailable; break;
        case 8: serial.health = ResourceHealth::failed; break;
        case 9: serial.reason = ResourceErrorCode::resource_unavailable; break;
        case 10: serial.simulated_link = LinkState::up; break;
        case 11: serial.health = ResourceHealth::not_applicable; break;
        case 12: serial.health = static_cast<ResourceHealth>(100); break;
        case 13: update.lifecycle = static_cast<RuntimeLifecycle>(100); break;
        case 14: update.resources.back().health = ResourceHealth::healthy; break;
        case 15: update.resources.back() = serial; break;
        case 16: update.version.generation = 2; break;
        case 17: serial.observed_at = MonotonicTime{} - 1ns; break;
        case 18: serial.reason = static_cast<ResourceErrorCode>(100); break;
        case 19: break;  // Pass an invalid zero revision below.
        default: FAIL() << "Unknown status scenario.";
    }
    EXPECT_FALSE(build_status_snapshot(*registry, update, GetParam() == 19 ? 0 : 1, now).successful());
}
INSTANTIATE_TEST_SUITE_P(TimestampsHealthAndKeys, InvalidStatusTest, testing::Range(0U, 20U));

TEST(ResourceStatus, HealthyProgressAndSnapshotAgeAreCheckedSeparately) {
    RegistryFixture fixture;
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    auto update = progressed_status(*registry, now);
    const auto built = build_status_snapshot(*registry, update, 1, now);
    ASSERT_TRUE(built.successful());
    update.resources.clear();
    EXPECT_TRUE(built.snapshot->resource_fresh({ResourceKind::rs485, "rs485_1"}, now + 1s, 1s));
    EXPECT_FALSE(built.snapshot->resource_fresh({ResourceKind::rs485, "rs485_1"}, now + 2s, 1s));
    EXPECT_FALSE(built.snapshot->fresh(now - 1ns, 1s));
    EXPECT_FALSE(built.snapshot->fresh(now, 0s));
    auto old_progress = progressed_status(*registry, now);
    old_progress.resources.front().last_progress_at = now - 5s;
    const auto stale = build_status_snapshot(*registry, old_progress, 2, now);
    ASSERT_TRUE(stale.successful());
    EXPECT_TRUE(stale.snapshot->fresh(now, 1s));
    EXPECT_FALSE(stale.snapshot->resource_fresh({ResourceKind::rs485, "rs485_1"}, now, 1s));
}

TEST(ResourceStatus, OptionalUnavailableRequiresDegradedAndRetainsReason) {
    RegistryFixture fixture("lab-2rs485-2eth.hardware.json");
    const auto registry = fixture.registry();
    const auto now = MonotonicTime{} + 10s;
    auto update = progressed_status(*registry, now);
    EXPECT_EQ(update.lifecycle, RuntimeLifecycle::degraded);
    EXPECT_TRUE(build_status_snapshot(*registry, update, 1, now).successful());
    update.lifecycle = RuntimeLifecycle::running;
    EXPECT_FALSE(build_status_snapshot(*registry, update, 1, now).successful());
}
}  // namespace
