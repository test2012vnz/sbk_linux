#include <sbk_edge/update/storage_readers.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <gtest/gtest.h>
#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace {
using namespace sbk::edge::update;
using Json = nlohmann::json;
using Decision = StorageReaderDecision;
using Reason = StorageReaderReason;
using Side = StorageReaderSide;
std::string read(std::string_view relative) {
    std::ifstream file(std::string(SBK_EDGE_SOURCE_ROOT) + '/' + std::string(relative));
    if (!file) { throw std::runtime_error("storage_reader_fixture"); }
    return {std::istreambuf_iterator<char>(file), {}};
}
std::shared_ptr<const ReleaseDocument> document(const Json& value) {
    auto result = parse_release_manifest(value.dump());
    if (!result.document) { throw std::runtime_error("storage_reader_manifest"); }
    return result.document;
}
std::vector<StoredFormat> file_formats() {
    return {{"sbk.config.generation", 2}, {"sbk.config.store", 3}, {"sbk.config.binding", 1},
        {"sbk.config.operations", 2}, {"sbk.config.reset-protocol", 1}, {"sbk.config.reset", 1}};
}
class StorageReaders : public ::testing::Test {
protected:
    Json candidate, current, fallback;
    std::vector<std::string> required{"manager.site", "manager.polling", "connector.archive", "manager.time-policy", "update.state"};
    std::vector<OwnerStorageRequirement> observed;
    std::vector<StartupConfigRequirement> startup{{"manager", "sbk.manager.run-config", 2}, {"runtime", "sbk.runtime.run-config", 1},
        {"connector", "sbk.connector.run-config", 1}, {"update-agent", "sbk.update-platform", 1},
        {"update-agent", "sbk.update.catalog-config", 1}, {"update-agent", "sbk.edge.file-backend-admission", 1},
        {"update-agent", "sbk.edge.installed-trust", 1}};
    void SetUp() override {
        candidate = Json::parse(read("tests/fixtures/update/release-storage-v1.json")); current = candidate; fallback = candidate;
        current["release_id"] = "sbk-edge-linux.storage-current"; fallback["release_id"] = "sbk-edge-linux.storage-fallback";
        observed = {{"manager.site", "manager", "sbk.edge.site", 1, file_formats()},
            {"manager.polling", "manager", "sbk.edge.polling", 1, file_formats()},
            {"connector.archive", "connector", "sbk.edge.iec104-archive", 1, {{"sbk.edge.iec104-archive", 1}, {"sbk.edge.iec104-lineage", 1}}},
            {"manager.time-policy", "manager", "sbk.config.time", 1, file_formats()},
            {"update.state", "update-agent", "sbk.edge.update-state", 1,
                {{"sbk.edge.ota-trial", 1}, {"sbk.edge.file-backend", 1}, {"sbk.edge.file-backend-admission", 1}, {"sbk.edge.staged-artifact", 1}}}};
        observed[0].formats.push_back({"sbk.config.site", 1}); observed[0].formats.push_back({"sbk.config.network", 1});
        observed[1].formats.push_back({"sbk.polling", 1}); observed[3].formats.push_back({"sbk.config.time", 1});
    }
    StorageReaderReport assess() {
        return assess_storage_readers(*document(candidate), *document(current), *document(fallback), required, observed, startup);
    }
    static Json& format(Json& manifest, std::string_view owner, std::string_view id) {
        for (auto& o : manifest["storage_support"]["owners"]) {
            if (o["owner"] == owner) { for (auto& f : o["formats"]) { if (f["id"] == id) { return f; } } }
        }
        throw std::runtime_error("storage_reader_format");
    }
    void has(const StorageReaderReport& value, Reason reason, Side side) {
        EXPECT_TRUE(std::any_of(value.issues.begin(), value.issues.end(), [&](const auto& i) { return i.reason == reason && i.side == side; }));
    }
    void invalid(const std::function<void(Json&)>& mutate) {
        auto value = candidate; mutate(value); EXPECT_FALSE(parse_release_manifest(value.dump()).document);
    }
};
TEST_F(StorageReaders, MixedActualVersionsCannotBeReducedToTheLatestVersion) {
    for (auto* release : {&candidate, &current, &fallback}) {
        format(*release, "manager.site", "sbk.config.generation")["write"] = {{"min", 2}, {"max", 2}};
    }
    format(fallback, "manager.site", "sbk.config.generation")["read"] = {{"min", 2}, {"max", 2}};
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
    observed[0].formats[0] = {"sbk.config.generation", 0, SchemaRange{1, 2}, false};
    const auto report = assess(); EXPECT_EQ(report.decision, Decision::incompatible); has(report, Reason::stored_format, Side::fallback);
}
TEST_F(StorageReaders, KnownAbsenceStillRequiresWriterCompatibilityAndAReaderDeclaration) {
    observed[0].formats[3] = {"sbk.config.operations", 0, {}, true};
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
    format(candidate, "manager.site", "sbk.config.operations")["write"]["max"] = 3;
    format(candidate, "manager.site", "sbk.config.operations")["read"]["max"] = 3;
    EXPECT_EQ(assess().decision, Decision::incompatible);
}
TEST_F(StorageReaders, AmbiguousExactRangeOrAbsenceInputsRemainUnknown) {
    auto& value = observed[0].formats[0]; value.observed_range = SchemaRange{1, 2};
    EXPECT_EQ(assess().decision, Decision::unknown); value.version = 0; value.known_absent = true;
    EXPECT_EQ(assess().decision, Decision::unknown); value.known_absent = false; value.observed_range = SchemaRange{2, 1};
    EXPECT_EQ(assess().decision, Decision::unknown);
}
TEST_F(StorageReaders, VersionedGoldenMatchesSchemaAndCarriesNoVerifiedAuthority) {
    const auto raw = read("tests/fixtures/update/release-storage-v1.json"); const auto parsed = parse_release_manifest(raw); ASSERT_TRUE(parsed.document);
    ASSERT_TRUE(parsed.document->manifest().storage_support); EXPECT_EQ(parsed.document->manifest().storage_support->owners.size(), 5U);
    EXPECT_EQ(parsed.document->manifest().minimum_reader_minor, 1U);
    nlohmann::json_schema::json_validator schema; schema.set_root_schema(Json::parse(read("schemas/release-manifest-v1.schema.json")));
    EXPECT_NO_THROW(schema.validate(candidate)); auto bad = candidate; bad["version"]["minimum_reader_minor"] = 0;
    EXPECT_THROW(schema.validate(bad), std::exception); EXPECT_FALSE(parse_release_manifest(bad.dump()).document);
    EXPECT_NE(parse_release_manifest(raw + "\n").document->sha256(), parsed.document->sha256());
    invalid([](auto& x) { x["verified"] = true; });
}
TEST_F(StorageReaders, CompleteSharedRequirementsKeepThreeDistinctManifestDigests) {
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::shared_compatible); EXPECT_TRUE(value.issues.empty());
    EXPECT_EQ(value.manifests[0], document(candidate)->sha256()); EXPECT_EQ(value.manifests[1], document(current)->sha256());
    EXPECT_EQ(value.manifests[2], document(fallback)->sha256()); EXPECT_NE(value.manifests[0], value.manifests[1]);
}
TEST_F(StorageReaders, LegacyMissingDeclarationIsUnknownRatherThanAssumedReaderSupport) {
    fallback = Json::parse(read("tests/fixtures/update/release-v1.json"));
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::missing_declaration, Side::fallback);
}
TEST_F(StorageReaders, StoragePresenceRequiresVersionAndReaderOptIn) {
    invalid([](auto& x) { x["version"]["minor"] = 0; x["version"]["minimum_reader_minor"] = 0; });
    invalid([](auto& x) { x["version"]["minimum_reader_minor"] = 0; });
    for (const auto& value : {Json(0), Json(2), Json("1"), Json(true), Json(1.0)}) {
        invalid([&](auto& x) { x["storage_support"]["version"] = value; });
    }
}
TEST_F(StorageReaders, DuplicateNestedJsonKeysAreRejectedBeforeDomReplacement) {
    auto bytes = candidate.dump(); const std::string marker = "\"storage_support\":{";
    const auto at = bytes.find(marker); ASSERT_NE(at, std::string::npos);
    bytes.insert(at + marker.size(), "\"version\":1,"); EXPECT_FALSE(parse_release_manifest(bytes).document);
}
TEST_F(StorageReaders, ClosedFieldsAndCrossReferencesRejectAmbiguousDeclarations) {
    invalid([](auto& x) { x["storage_support"]["unknown"] = 1; });
    invalid([](auto& x) { x["storage_support"]["owners"][0]["formats"][0]["unknown"] = 1; });
    invalid([](auto& x) { x["storage_support"]["owners"][0]["component"] = "absent"; });
    invalid([](auto& x) { x["storage_support"]["owners"][0]["owner"] = "absent"; });
    invalid([](auto& x) { x["storage_support"]["owners"].erase(0); });
    invalid([](auto& x) { x["storage_support"]["startup"][0]["component"] = "absent"; });
    invalid([](auto& x) { x["storage_support"] = nullptr; });
}
TEST_F(StorageReaders, DuplicateIdsRemainInvalidWhenOtherFieldsDiffer) {
    invalid([](auto& x) { auto duplicate = x["storage_support"]["owners"][0]; duplicate["component"] = "runtime"; x["storage_support"]["owners"].push_back(duplicate); });
    invalid([](auto& x) { auto duplicate = x["storage_support"]["owners"][0]["formats"][0]; duplicate["write"] = {{"min", 1}, {"max", 1}}; x["storage_support"]["owners"][0]["formats"].push_back(duplicate); });
    invalid([](auto& x) { auto duplicate = x["storage_support"]["startup"][0]; duplicate["read"] = {{"min", 1}, {"max", 1}}; x["storage_support"]["startup"].push_back(duplicate); });
}
TEST_F(StorageReaders, RangesAndDeclaredWritesMustFitTheSameSoftwareReader) {
    invalid([](auto& x) { format(x, "manager.site", "sbk.config.store")["read"] = {{"min", 1}, {"max", 2}}; });
    invalid([](auto& x) { format(x, "manager.site", "sbk.config.store")["write"] = {{"min", 0}, {"max", 3}}; });
    invalid([](auto& x) { format(x, "manager.site", "sbk.config.store")["write"] = {{"min", 3}, {"max", 1}}; });
    invalid([](auto& x) { format(x, "manager.site", "sbk.config.store")["read"]["max"] = 65536; });
}
TEST_F(StorageReaders, FormatOwnerStartupAndIdBudgetsAreBounded) {
    invalid([](auto& x) { auto& fs = x["storage_support"]["owners"][0]["formats"]; while (fs.size() <= 8) { auto f = fs[0]; f["id"] = "extra." + std::to_string(fs.size()); fs.push_back(f); } });
    invalid([](auto& x) { auto& ss = x["storage_support"]["startup"]; while (ss.size() <= 32) { auto s = ss[0]; s["schema_id"] = "extra." + std::to_string(ss.size()); ss.push_back(s); } });
    invalid([](auto& x) { x["storage_support"]["owners"][0]["formats"][0]["id"] = std::string(65, 'a'); });
}
TEST_F(StorageReaders, MissingUpdaterFactsCannotBeFilteredFromTheRequiredSet) {
    observed.pop_back(); EXPECT_EQ(assess().decision, Decision::unknown);
    required.pop_back(); const auto filtered = assess(); EXPECT_EQ(filtered.decision, Decision::unknown); has(filtered, Reason::missing_owner, Side::candidate);
}
TEST_F(StorageReaders, InvalidDuplicateExtraOrUnboundedObservedFactsNeverAcquireCompatibility) {
    const auto original = observed;
    observed[0].formats[0].version = 0; EXPECT_EQ(assess().decision, Decision::unknown);
    observed = original; observed[0].formats[0].version = 65536; EXPECT_EQ(assess().decision, Decision::unknown);
    observed = original; observed[1] = observed[0]; EXPECT_EQ(assess().decision, Decision::unknown);
    observed = original; observed[0].formats.push_back(observed[0].formats[0]); EXPECT_EQ(assess().decision, Decision::unknown);
    observed = original; observed[0].owner = "extra"; EXPECT_EQ(assess().decision, Decision::unknown);
    observed = original; required.push_back(required[0]); EXPECT_EQ(assess().decision, Decision::unknown);
}
TEST_F(StorageReaders, ObservedFormatThreeCannotBeReadByAnExplicitVersionTwoReader) {
    auto& f = format(fallback, "manager.time-policy", "sbk.config.store"); f["read"] = f["write"] = {{"min", 1}, {"max", 2}};
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::stored_format, Side::fallback);
}
TEST_F(StorageReaders, CandidateWriterUpgradeIsBlockedBeforeItHasChangedStoredBytes) {
    observed[3].formats[1].version = 2;
    for (auto* m : {&current, &fallback}) { auto& f = format(*m, "manager.time-policy", "sbk.config.store"); f["read"] = f["write"] = {{"min", 1}, {"max", 2}}; }
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::writer_floor, Side::fallback);
}
TEST_F(StorageReaders, OlderWriterAlsoMustFitTheCandidateReader) {
    auto& f = format(candidate, "manager.time-policy", "sbk.config.generation"); f["read"] = f["write"] = {{"min", 2}, {"max", 2}};
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::writer_floor, Side::candidate);
}
TEST_F(StorageReaders, DeclaredNewFormatCannotHideOutsideTheObservedInventory) {
    // Polling has room under the eight-format cap; site already declares eight.
    for (auto* m : {&candidate, &current, &fallback}) { auto extra = m->at("storage_support")["owners"][1]["formats"][0]; extra["id"] = "sbk.hidden"; (*m)["storage_support"]["owners"][1]["formats"].push_back(extra); }
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::missing_format, Side::candidate);
}
TEST_F(StorageReaders, MissingFormatDeclarationDoesNotMeanVersionOneSupport) {
    candidate["storage_support"]["owners"][0]["formats"].erase(0);
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::missing_format, Side::candidate);
}
TEST_F(StorageReaders, ActualResetMetadataRequiresItsOwnFallbackReader) {
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
    auto& reset = format(fallback, "manager.site", "sbk.config.reset");
    reset["read"] = reset["write"] = {{"min", 2}, {"max", 2}};
    const auto report = assess(); EXPECT_EQ(report.decision, Decision::incompatible); has(report, Reason::stored_format, Side::fallback);
}
TEST_F(StorageReaders, InstalledArchiveIndexCannotBeOmittedOrUpgradedPastFallbackReader) {
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
    auto& declaration = format(fallback, "update.state", "sbk.edge.staged-artifact");
    declaration["read"] = declaration["write"] = {{"min", 2}, {"max", 2}};
    const auto report = assess(); EXPECT_EQ(report.decision, Decision::incompatible); has(report, Reason::stored_format, Side::fallback);
}
TEST_F(StorageReaders, InstalledTrustNeedsAnExplicitStartupReader) {
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
    auto& readers = fallback["storage_support"]["startup"];
    readers.erase(std::remove_if(readers.begin(), readers.end(), [](const auto& reader) { return reader["schema_id"] == "sbk.edge.installed-trust"; }), readers.end());
    const auto report = assess(); EXPECT_NE(report.decision, Decision::shared_compatible);
}
TEST_F(StorageReaders, OwnerComponentAndSchemaFamilyRemainBoundToActualFacts) {
    candidate["storage_support"]["owners"][0]["component"] = "runtime";
    auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::owner_component, Side::candidate);
    candidate["storage_support"]["owners"][0]["component"] = "manager"; candidate["data_owners"][0]["schema_id"] = "other.family";
    value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::owner_schema, Side::candidate);
}
TEST_F(StorageReaders, StartupVersionTwoCannotFallBackToVersionOneConfigurationReader) {
    fallback["storage_support"]["startup"][0]["read"] = {{"min", 1}, {"max", 1}};
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::startup_format, Side::fallback);
}
TEST_F(StorageReaders, CatalogSettingsVersionTwoRequiresAnExplicitReaderTwo) {
    startup[4].version = 2; EXPECT_EQ(assess().decision, Decision::shared_compatible);
    for (auto& support : fallback["storage_support"]["startup"]) {
        if (support["schema_id"] == "sbk.update.catalog-config") { support["read"]["max"] = 1; }
    }
    const auto report = assess(); EXPECT_EQ(report.decision, Decision::incompatible); has(report, Reason::startup_format, Side::fallback);
}
TEST_F(StorageReaders, CatalogSettingsVersionThreeCannotUseAFallbackReaderTwo) {
    startup[4].version = 3; EXPECT_EQ(assess().decision, Decision::shared_compatible);
    for (auto& support : fallback["storage_support"]["startup"]) {
        if (support["schema_id"] == "sbk.update.catalog-config") { support["read"]["max"] = 2; }
    }
    const auto report = assess(); EXPECT_EQ(report.decision, Decision::incompatible); has(report, Reason::startup_format, Side::fallback);
}
TEST_F(StorageReaders, LogicalSchemaReadersAndWritersAreCheckedOnAllThreeSides) {
    fallback["data_owners"][3]["read"] = {{"min", 2}, {"max", 2}}; fallback["data_owners"][3]["write_schema"] = 2;
    auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::stored_format, Side::fallback);
    fallback["data_owners"][3] = candidate["data_owners"][3];
    candidate["data_owners"][3]["read"] = {{"min", 1}, {"max", 2}}; candidate["data_owners"][3]["write_schema"] = 2;
    value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); has(value, Reason::writer_floor, Side::fallback);
}
TEST_F(StorageReaders, MissingDuplicateAndEmptyStartupFactsAreNotImplicitlySupported) {
    fallback["storage_support"]["startup"].erase(0);
    auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::missing_declaration, Side::fallback);
    startup.push_back(startup[0]); EXPECT_EQ(assess().decision, Decision::unknown);
    startup.clear(); EXPECT_EQ(assess().decision, Decision::unknown);
}
TEST_F(StorageReaders, FutureReaderAndRequiredExtensionGatesApplyToInstalledSidesToo) {
    current["version"] = {{"major", 1}, {"minor", 2}, {"minimum_reader_minor", 2}};
    auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::reader_version, Side::current);
    current["version"] = candidate["version"]; fallback["extensions"]["required"].push_back("future.storage");
    value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::unsupported_extension, Side::fallback);
}
TEST_F(StorageReaders, FutureMinorWithKnownSyntaxAndSupportedMinimumReaderKeepsCompatibility) {
    candidate["version"]["minor"] = 5;
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
}
TEST_F(StorageReaders, ExtraDeclaredOwnerNeedsActualObservationInsteadOfBeingIgnored) {
    auto owner = candidate["data_owners"].back(); owner["id"] = "mqtt.outbox"; candidate["data_owners"].push_back(owner);
    auto support = candidate["storage_support"]["owners"].back(); support["owner"] = "mqtt.outbox"; candidate["storage_support"]["owners"].push_back(support);
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::missing_owner, Side::candidate);
}
TEST_F(StorageReaders, CopyOnWriteNeedsBranchAndPrepareProofRatherThanSharedCompatibility) {
    candidate["data_owners"][0]["rollback_mode"] = "copy_on_write";
    candidate["data_owners"][0]["migration"] = {{"id", "bridge.v1"}, {"from_schemas", {1}}};
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::branch_proof_required, Side::candidate);
}
TEST_F(StorageReaders, CopyOnWriteFutureFormatsAreUnknownUntilBranchProofNotSharedIncompatibility) {
    candidate["data_owners"][3]["rollback_mode"] = "copy_on_write";
    candidate["data_owners"][3]["migration"] = {{"id", "bridge.v1"}, {"from_schemas", {1}}};
    candidate["data_owners"][3]["read"] = {{"min", 2}, {"max", 2}}; candidate["data_owners"][3]["write_schema"] = 2;
    auto& f = format(candidate, "manager.time-policy", "sbk.config.generation"); f["read"] = f["write"] = {{"min", 3}, {"max", 3}};
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::branch_proof_required, Side::candidate);
}
TEST_F(StorageReaders, LogicalSchemaAndRequiredOwnerBudgetsRejectInvalidFacts) {
    observed[0].schema = 0; EXPECT_EQ(assess().decision, Decision::unknown); observed[0].schema = 1;
    for (unsigned n = 0; n < 12; ++n) {
        required.push_back("extra." + std::to_string(n)); observed.push_back({required.back(), "manager", "sbk.extra", 1, {{"sbk.extra", 1}}});
    }
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::unknown); has(value, Reason::invalid_requirements, Side::candidate);
}
TEST_F(StorageReaders, HardMismatchStillWinsAfterUnknownDiagnosticsFillTheirBudget) {
    for (auto* m : {&candidate, &current, &fallback}) {
        for (auto& owner : (*m)["storage_support"]["owners"]) { if (owner["component"] == "manager") { auto first = owner["formats"][0]; owner["formats"] = Json::array({first}); } }
    }
    observed.back().formats[0].version = 2;
    const auto value = assess(); EXPECT_EQ(value.decision, Decision::incompatible); EXPECT_EQ(value.issues.size(), 16U);
}
TEST_F(StorageReaders, DeclarationAndObservedOrderingCannotChangeTheAssessment) {
    std::reverse(required.begin(), required.end()); std::reverse(observed.begin(), observed.end());
    for (auto& fact : observed) { std::reverse(fact.formats.begin(), fact.formats.end()); }
    for (auto* m : {&candidate, &current, &fallback}) { std::reverse((*m)["storage_support"]["owners"].begin(), (*m)["storage_support"]["owners"].end()); }
    EXPECT_EQ(assess().decision, Decision::shared_compatible);
}
}
