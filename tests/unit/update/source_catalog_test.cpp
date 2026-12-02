#include <sbk_edge/update/development/source_catalog.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <string>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
namespace mc = ipc::manager_config;
template<class Bytes> Bytes repeated(unsigned char byte) { Bytes out{}; out.fill(byte); return out; }
Json supervisor_snapshot() {
    Json polling{{"config_epoch", std::string(32, '1')}, {"config_generation", std::string(32, '2')}, {"revision", 1}};
    Json manager = polling, runtime = polling;
    manager.update(Json{{"site_epoch", std::string(32, '3')}, {"site_generation", std::string(32, '4')}, {"site_revision", 1},
        {"hardware_sha256", std::string(64, '5')}, {"time_epoch", std::string(32, '6')}, {"time_generation", 1},
        {"time_policy_store", std::string(32, 'a')}, {"time_policy_epoch", std::string(32, 'b')}, {"time_policy_generation", std::string(32, 'c')}, {"time_policy_revision", 1}});
    runtime.update(Json{{"hardware_sha256", std::string(64, '5')}, {"runtime_epoch", std::string(32, '7')}});
    Json connector{{"runtime_epoch", std::string(32, '7')}, {"revision", 1}, {"time_epoch", std::string(32, '6')}, {"time_generation", 1},
        {"archive_schema", 1}, {"archive_identity", std::string(32, '8')}, {"archive_address", 4660}, {"archive_profile", "evn.2026-v1"}};
    const std::array<Json, 3> scopes{manager, runtime, connector};
    const std::array<Json, 3> checks{Json{{"owner_available", true}, {"polling_available", true}, {"reset_idle", true}, {"time_valid", true}, {"time_policy_applied", true}},
        Json{{"manager_connected", true}, {"config_current", true}, {"polling_running", true}, {"telemetry_fresh", true}, {"telemetry_good", true}},
        Json{{"runtime_connected", true}, {"telemetry_fresh", true}, {"telemetry_good", true}, {"archive_ready", true}, {"time_ready", true}}};
    const std::array<std::string, 3> names{"manager", "runtime", "connector"}; Json services = Json::object();
    for (std::size_t i = 0; i < names.size(); ++i) {
        services[names[i]] = {{"pid", 100 + i}, {"ready", true}, {"paused", false},
            {"startup", {{"schema_id", "sbk." + names[i] + ".run-config"}, {"schema_version", i == 0 ? 2 : 1}, {"sha256", std::string(64, '1')}}},
            {"health", {{"component", names[i]}, {"sequence", 1}, {"sampled_ms", 1000}, {"scope", scopes[i]}, {"checks", checks[i]}, {"state", "healthy"}}}};
    }
    return {{"schema_version", 1}, {"supervisor_instance", std::string(32, '9')}, {"sampled_ms", 1000}, {"maintenance", nullptr}, {"services", services}};
}
class StorageSources : public ::testing::Test {
protected:
    void SetUp() override {
        raw = supervisor_snapshot(); const auto parsed = parse_startup_inventory(raw.dump()); ASSERT_TRUE(parsed); startup = *parsed;
        remote.manager = {1}; remote.host_boot = {2}; remote.captured_ns = 1'000'000'000; remote.valid_until_ns = 1'500'000'000;
        const auto hardware = repeated<ipc::ProfileHash>(0x55);
        remote.owners[0] = {mc::CatalogOwner::primary, {3}, 1, remote.captured_ns,
            {{4}, "site", repeated<ipc::Uuid>(0x33), 1, repeated<ipc::Uuid>(0x44)}, hardware, {5}, 2, 3,
            {{"site.json", "sbk.config.site", "1"}, {"network.json", "sbk.config.network", "1"}}};
        remote.owners[1] = {mc::CatalogOwner::polling, {6}, 1, remote.captured_ns,
            {{7}, "polling", repeated<ipc::Uuid>(0x11), 1, repeated<ipc::Uuid>(0x22)}, hardware, {8}, 2, 3,
            {{"devices.json", "sbk.polling", "1"}}};
        remote.time_policy = mc::ConfigCatalog{mc::CatalogOwner::time_policy, {9}, 1, remote.captured_ns,
            {repeated<ipc::Uuid>(0xaa), "time-policy-v1", repeated<ipc::Uuid>(0xbb), 1, repeated<ipc::Uuid>(0xcc)}, hardware, {10}, 2, 3,
            {{"time.json", "sbk.config.time", "1"}}};
        remote.archive = mc::ArchiveCatalogData{{11}, 1, remote.captured_ns, remote.valid_until_ns, hardware,
            repeated<ipc::Uuid>(0x88), 4660, 1, mc::ArchiveLineageMetadata{1, {12}, mc::ArchiveOrigin::created, {}}};
        journal = {1, {13}, std::make_shared<const TrialJournalSnapshot>(), {1000, 1100}, 1500};
        backend = {1, 1, {14}, {15}, BackendPhase::trial, {1000, 1100}, 1500};
    }
    std::optional<StorageSourceFacts> project() { return project_storage_sources(remote, journal, backend, startup); }
    Json raw;
    StartupInventory startup;
    ManagerConfigCatalog remote;
    TrialJournalObservation journal;
    FileBackendStorageObservation backend;
};
TEST_F(StorageSources, ParsesAppliedStartupReceiptsWithSupervisorAndDistinctCurrentPids) {
    EXPECT_EQ(startup.supervisor, repeated<Identity>(0x99)); EXPECT_EQ(startup.sampled_ms, 1000);
    EXPECT_EQ(startup.services[0].component, "manager"); EXPECT_EQ(startup.services[0].metadata.schema_version, 2U);
    EXPECT_EQ(startup.services[2].pid, 102U); EXPECT_EQ(startup.archive_profile, "evn.2026-v1");
}
TEST_F(StorageSources, RegistryPublicationTimeDoesNotRetimestampOriginalWorkerHealth) {
    auto value = raw; value["sampled_ms"] = 1100; value["services"]["manager"]["health"]["sampled_ms"] = 100;
    const auto parsed = parse_startup_inventory(value.dump()); ASSERT_TRUE(parsed); EXPECT_EQ(parsed->sampled_ms, 1100);
    EXPECT_EQ(value["services"]["manager"]["health"]["sampled_ms"], 100);
    value.erase("sampled_ms"); EXPECT_FALSE(parse_startup_inventory(value.dump()));
    value["sampled_ms"] = 1100.0; EXPECT_FALSE(parse_startup_inventory(value.dump()));
}
TEST_F(StorageSources, LegacyMissingReceiptAndWrongVersionTypeCannotBecomeStartupProof) {
    auto value = raw; value["services"]["runtime"].erase("startup"); EXPECT_FALSE(parse_startup_inventory(value.dump()));
    for (const auto& version : {Json(true), Json(1.0), Json("1"), Json(0), Json(3)}) {
        value = raw; value["services"]["manager"]["startup"]["schema_version"] = version; EXPECT_FALSE(parse_startup_inventory(value.dump()));
    }
    value = raw; value["services"]["runtime"]["startup"]["schema_id"] = "sbk.manager.run-config"; EXPECT_FALSE(parse_startup_inventory(value.dump()));
    value = raw; value["services"]["runtime"]["startup"]["sha256"] = std::string(64, '0'); EXPECT_FALSE(parse_startup_inventory(value.dump()));
}
TEST_F(StorageSources, DuplicatePidsPausedUnhealthyAndAmbiguousJsonAreRejected) {
    auto value = raw; value["services"]["connector"]["pid"] = 100; EXPECT_FALSE(parse_startup_inventory(value.dump()));
    value = raw; value["services"]["runtime"]["paused"] = true; EXPECT_FALSE(parse_startup_inventory(value.dump()));
    value = raw; value["services"]["manager"]["health"]["state"] = "unavailable"; EXPECT_FALSE(parse_startup_inventory(value.dump()));
    EXPECT_FALSE(parse_startup_inventory("{\"schema_version\":1,\"schema_version\":1}"));
    EXPECT_FALSE(parse_startup_inventory(std::string(16385, ' ')));
}
TEST_F(StorageSources, FiveSourcesProjectExactKnownFormatsWithoutInventingControlOrRetentionFacts) {
    const auto facts = project(); ASSERT_TRUE(facts); EXPECT_EQ(facts->owners.size(), 5U); EXPECT_EQ(facts->startup.size(), 3U);
    EXPECT_EQ(facts->owners[0].formats.size(), 4U); EXPECT_EQ(facts->owners[4].formats.size(), 3U);
    EXPECT_EQ(facts->owners[0].formats[2].id, "sbk.config.site");
    EXPECT_TRUE(std::none_of(facts->owners[0].formats.begin(), facts->owners[0].formats.end(), [](const auto& f) { return f.id == "sbk.config.operations"; }));
}
TEST_F(StorageSources, ActualInventoryRangesAndKnownAbsenceArePreservedAndNotGuessed) {
    auto attach = [](mc::ConfigCatalog& source) {
        source.inventory = mc::ConfigStorageInventory{{55}, 1, 2, source.sampled_ns, source.sampled_ns + 400'000'000,
            {{"sbk.config.binding", mc::ConfigStorageRange{1, 1}}, {"sbk.config.generation", mc::ConfigStorageRange{1, 2}},
             {"sbk.config.operations", mc::ConfigStorageRange{1, 1}}, {"sbk.config.reset", mc::ConfigStorageRange{1, 1}},
             {"sbk.config.reset-protocol", mc::ConfigStorageRange{1, 1}}, {"sbk.config.store", mc::ConfigStorageRange{3, 3}}}};
        for (const auto& document : source.documents) { source.inventory->formats.push_back({document.schema_id, mc::ConfigStorageRange{1, 1}}); }
        std::sort(source.inventory->formats.begin(), source.inventory->formats.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    };
    for (auto& owner : remote.owners) { attach(owner); } attach(*remote.time_policy);
    auto facts = project(); ASSERT_TRUE(facts); EXPECT_TRUE(facts->config_storage_inventory);
    const auto& formats = facts->owners[0].formats;
    const auto generation = std::find_if(formats.begin(), formats.end(), [](const auto& row) { return row.id == "sbk.config.generation"; });
    ASSERT_NE(generation, formats.end()); ASSERT_TRUE(generation->observed_range); EXPECT_EQ(generation->observed_range->minimum, 1U);
    remote.time_policy->store_metadata_format = 2;
    for (auto& format : remote.time_policy->inventory->formats) {
        if (format.id == "sbk.config.store") { format.observed = mc::ConfigStorageRange{2, 2}; }
        if (format.id == "sbk.config.reset" || format.id == "sbk.config.reset-protocol") { format.observed.reset(); }
    }
    facts = project(); ASSERT_TRUE(facts); EXPECT_TRUE(facts->config_storage_inventory);
    remote.owners[0].inventory->formats.erase(remote.owners[0].inventory->formats.begin()); EXPECT_FALSE(project());
}
TEST_F(StorageSources, MissingTimeArchiveAndInvalidLineageCannotBeOmittedFromTheProjection) {
    auto saved = remote.time_policy; remote.time_policy.reset(); EXPECT_FALSE(project()); remote.time_policy = saved;
    auto archive = remote.archive; remote.archive.reset(); EXPECT_FALSE(project()); remote.archive = archive;
    remote.archive->lineage.reset(); EXPECT_FALSE(project());
}
TEST_F(StorageSources, UnknownDocumentFamilyDuplicateOrFutureVersionIsNotFilteredOut) {
    auto saved = remote.owners[0].documents;
    remote.owners[0].documents[0].schema_id = "sbk.site"; EXPECT_FALSE(project()); remote.owners[0].documents = saved;
    remote.owners[0].documents[0].schema_version = "01"; EXPECT_FALSE(project()); remote.owners[0].documents = saved;
    remote.owners[0].documents[0].schema_version = "2"; EXPECT_FALSE(project()); remote.owners[0].documents = saved;
    remote.owners[0].documents.push_back(saved[0]); EXPECT_FALSE(project());
}
TEST_F(StorageSources, CatalogConfigAndArchiveMustMatchTheActualSupervisorBinding) {
    ++remote.owners[0].current.revision; EXPECT_FALSE(project()); --remote.owners[0].current.revision;
    ++remote.time_policy->current.generation[0]; EXPECT_FALSE(project()); --remote.time_policy->current.generation[0];
    ++remote.archive->station[0]; EXPECT_FALSE(project()); --remote.archive->station[0];
    ++remote.owners[1].hardware[0]; EXPECT_FALSE(project());
}
TEST_F(StorageSources, MissingRawHashesAndUnsupportedLocalStorageNeverBecomeKnownFacts) {
    journal.record_sha256 = {}; EXPECT_FALSE(project()); journal.record_sha256 = {13};
    backend.format_version = 2; EXPECT_FALSE(project()); backend.format_version = 1;
    backend.phase = BackendPhase::confirm_pending; EXPECT_FALSE(project()); backend.phase = BackendPhase::trial;
    backend.admission_sha256 = {}; EXPECT_FALSE(project());
}
TEST_F(StorageSources, PartialFactsRemainUnknownAgainstTheFullDeclaredStorageContract) {
    const auto facts = project(); ASSERT_TRUE(facts);
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/tests/fixtures/update/release-storage-v1.json"); ASSERT_TRUE(input);
    const std::string bytes{std::istreambuf_iterator<char>(input), {}}; const auto release = parse_release_manifest(bytes); ASSERT_TRUE(release.document);
    std::vector<std::string> required; for (const auto& owner : facts->owners) { required.push_back(owner.owner); }
    const auto result = assess_storage_readers(*release.document, *release.document, *release.document, required, facts->owners, facts->startup);
    EXPECT_EQ(result.decision, StorageReaderDecision::unknown); EXPECT_FALSE(result.issues.empty());
}
TEST(StorageCatalogSettingsTest, ClosedBoundedFileSettingsKeepTheRawStartupHash) {
    const Json value{{"schema_version", 1}, {"hardware", "/etc/sbk/hardware.json"}, {"endpoint", "/run/sbk/manager"}, {"keys", "/var/lib/sbk/catalog"}};
    const auto first = parse_storage_catalog_settings(value.dump()); ASSERT_TRUE(first);
    const auto spaced = parse_storage_catalog_settings(value.dump() + "\n"); ASSERT_TRUE(spaced); EXPECT_NE(first->metadata.sha256, spaced->metadata.sha256);
    auto wrong = value; wrong["schema_version"] = 1.0; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["keys"] = "relative"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["keys"] = "/var/../keys"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["extra"] = true; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    EXPECT_FALSE(parse_storage_catalog_settings(std::string(8193, ' ')));
}
TEST(StorageCatalogSettingsTest, VersionTwoRequiresAnExactProtectedStartupPathSet) {
    Json value{{"schema_version", 2}, {"hardware", "/etc/sbk/hardware.json"}, {"endpoint", "/run/sbk/manager"}, {"keys", "/var/lib/sbk/catalog"},
        {"startup", {{"root", "/etc/sbk/services"}, {"files", {{"manager", "manager.json"}, {"runtime", "runtime.json"}, {"connector", "connector.json"}}}}}};
    const auto parsed = parse_storage_catalog_settings(value.dump()); ASSERT_TRUE(parsed); ASSERT_TRUE(parsed->startup);
    EXPECT_EQ(parsed->metadata.schema_version, 2U); EXPECT_EQ(parsed->startup->files[1], "runtime.json");
    auto wrong = value; wrong.erase("startup"); EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["schema_version"] = 1; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["uid"] = 0; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["files"]["runtime"] = "manager.json"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["files"]["runtime"] = "../runtime.json"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["files"]["runtime"] = "/runtime.json"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["files"].erase("connector"); EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["root"] = "/etc/../services"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
}
TEST(StorageCatalogSettingsTest, VersionTwoFixtureMatchesSchemaAndRuntimeParser) {
    const auto load = [](const char* relative) {
        std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + '/' + relative);
        if (!input) { throw std::runtime_error("settings fixture"); }
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto raw = load("tests/fixtures/update/catalog-settings-v2.json"); const auto fixture = Json::parse(raw);
    nlohmann::json_schema::json_validator validator; validator.set_root_schema(Json::parse(load("schemas/update-catalog-settings.schema.json")));
    EXPECT_NO_THROW(validator.validate(fixture)); EXPECT_TRUE(parse_storage_catalog_settings(raw));
    auto invalid = fixture; invalid.erase("startup"); EXPECT_THROW(validator.validate(invalid), std::exception);
    invalid = fixture; invalid["startup"]["uid"] = 0; EXPECT_THROW(validator.validate(invalid), std::exception);
    invalid = fixture; invalid["schema_version"] = 1; EXPECT_THROW(validator.validate(invalid), std::exception);
}
TEST(StorageCatalogSettingsTest, VersionThreeRequiresASeparateProtectedPublicationPath) {
    Json value{{"schema_version", 3}, {"hardware", "/etc/sbk/hardware.json"}, {"endpoint", "/run/sbk/manager"}, {"keys", "/var/lib/sbk/catalog"},
        {"startup", {{"root", "/etc/sbk/services"}, {"files", {{"manager", "manager.json"}, {"runtime", "runtime.json"}, {"connector", "connector.json"}}}}}};
    value["startup"]["supervisor"] = {{"root", "/run/sbk"}, {"path", "services-status.json"}};
    const auto parsed = parse_storage_catalog_settings(value.dump()); ASSERT_TRUE(parsed); ASSERT_TRUE(parsed->startup);
    EXPECT_EQ(parsed->metadata.schema_version, 3U); ASSERT_TRUE(parsed->startup->supervisor); EXPECT_EQ(parsed->startup->supervisor->path, "services-status.json");
    auto wrong = value; wrong["startup"].erase("supervisor"); EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["schema_version"] = 2; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["supervisor"] = {{"root", "/etc/sbk/services"}, {"path", "manager.json"}}; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["supervisor"]["path"] = "../status.json"; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["startup"]["supervisor"]["uid"] = 0; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    wrong = value; wrong["schema_version"] = 3.0; EXPECT_FALSE(parse_storage_catalog_settings(wrong.dump()));
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/tests/fixtures/update/catalog-settings-v3.json"); ASSERT_TRUE(input);
    const std::string raw{std::istreambuf_iterator<char>(input), {}}; EXPECT_TRUE(parse_storage_catalog_settings(raw));
    std::ifstream schema_file(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/update-catalog-settings.schema.json"); ASSERT_TRUE(schema_file);
    const Json schema = Json::parse(schema_file); nlohmann::json_schema::json_validator validator; validator.set_root_schema(schema);
    EXPECT_NO_THROW(validator.validate(Json::parse(raw)));
    wrong = value; wrong["startup"]["supervisor"]["uid"] = 0; EXPECT_THROW(validator.validate(wrong), std::exception);
}
TEST(StorageCatalogWindowTest, ContainsUsesTheSamePolicyWithoutSamplingOrRenewingTheDeadline) {
    class Clock final : public UpdateClock { public: mutable unsigned calls{}; std::optional<ClockPair> now() const noexcept override { ++calls; return ClockPair{1001, 1101}; } } clock;
    UpdateWindow window{clock, {1000, 1100}, 1500, 5, {}};
    EXPECT_TRUE(window.contains({1001, 1101})); EXPECT_FALSE(window.contains({1500, 1600}));
    EXPECT_FALSE(window.contains({999, 1099})); EXPECT_FALSE(window.contains({1001, 1107})); EXPECT_EQ(clock.calls, 0U);
    EXPECT_TRUE(window.sample()); EXPECT_EQ(clock.calls, 1U);
}
}
}
