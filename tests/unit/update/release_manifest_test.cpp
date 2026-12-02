#include <sbk_edge/update/release_manifest.hpp>
#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update {
namespace {
using Json = nlohmann::json;
using Decision = CompatibilityDecision;
using Reason = CompatibilityReason;
std::string read(std::string_view path) {
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + "/" + std::string(path), std::ios::binary);
    if (!input) { throw std::runtime_error("fixture"); } return {std::istreambuf_iterator<char>(input), {}};
}
class ReleaseTest : public ::testing::Test {
protected:
    Json x = Json::parse(read("tests/fixtures/update/release-v1.json"));
    std::shared_ptr<const ReleaseDocument> document() {
        const auto r = parse_release_manifest(x.dump()); if (!r.document) { throw std::runtime_error("fixture manifest rejected"); } return r.document;
    }
    ReleaseTarget target() {
        const auto model = document();
        const auto& m = model->manifest();
        ReleaseTarget t; t.platform = m.platform; t.current_release = t.fallback_release = "sbk-edge-linux.fixture-r1";
        t.minimum_version = {0, 1, 0}; t.current_security_version = t.fallback_security_version = t.security_floor = 1;
        t.hardware_schema = 1; t.hardware = {10}; t.config = {11}; t.data = {12}; t.hardware_capabilities = m.hardware_capabilities;
        t.required_components = t.required_services = t.available_health_services = {"manager", "runtime", "connector"};
        for (const auto& owner : m.owners) { t.owners.push_back({owner.id, owner.schema_id, 1, 1, {1, 1}, {13}}); }
        t.minimum_probation_ms = 5000; t.maximum_deadline_ms = 120000; t.maximum_health_age_ms = 2000; t.maximum_health_gap_ms = 1500; t.maximum_suspend_ms = 5;
        return t;
    }
    CompatibilityReport assess(const ReleaseTarget& t) { return assess_release(*document(), t); }
    void incompatible(const std::function<void(ReleaseTarget&)>& change, Reason reason) {
        auto t = target(); change(t); const auto r = assess(t); EXPECT_EQ(r.decision, Decision::incompatible);
        EXPECT_TRUE(std::any_of(r.issues.begin(), r.issues.end(), [&](const auto& issue) { return issue.reason == reason; }));
    }
};
TEST_F(ReleaseTest, FixtureMatchesSchemaAndRawDigestButDoesNotCarryVerifiedAuthority) {
    const auto bytes = read("tests/fixtures/update/release-v1.json"); const auto p = parse_release_manifest(bytes); ASSERT_TRUE(p.document);
    Digest expected{}; unsigned size{}; ASSERT_EQ(::EVP_Digest(bytes.data(), bytes.size(), expected.data(), &size, EVP_sha256(), nullptr), 1);
    EXPECT_EQ(p.document->sha256(), expected); EXPECT_NE(parse_release_manifest(bytes + "\n").document->sha256(), expected);
    nlohmann::json_schema::json_validator schema; schema.set_root_schema(Json::parse(read("schemas/release-manifest-v1.schema.json")));
    EXPECT_NO_THROW(schema.validate(x)); x["verified"] = true;
    EXPECT_THROW(schema.validate(x), std::exception); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, CompleteTargetCompatibleAndDefaultTargetUnknown) {
    EXPECT_EQ(assess(target()).decision, Decision::compatible);
    EXPECT_EQ(assess({}).decision, Decision::unknown);
}
TEST_F(ReleaseTest, SystemAbCannotDropSignatureInactiveSlotOrFallbackRequirements) {
    const auto original = x;
    x["mode"] = "app_only"; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    for (std::size_t i = 0; i < 3; ++i) {
        x = original; x["platform"]["update_capabilities"].erase(i); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    }
}
TEST_F(ReleaseTest, ParserRejectsDuplicateDepthSizeEventAndStringBounds) {
    EXPECT_EQ(parse_release_manifest(std::string(release_manifest_max_bytes + 1, ' ')).error, ReleaseParseError::size_limit);
    EXPECT_FALSE(parse_release_manifest("{\"format\":1,\"format\":2}").document);
    EXPECT_FALSE(parse_release_manifest(std::string(18, '[') + "0" + std::string(18, ']')).document);
    x["unknown"] = std::string(4097, 'a'); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x["unknown"] = Json::array(); for (int i = 0; i < 9000; ++i) { x["unknown"].push_back(0); }
    EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, ClosedTypesIdsHexAndIntegerWireDoNotCoerce) {
    const auto original = x;
    for (const auto& value : {Json(true), Json("2"), Json(-1), Json(UINT64_MAX), Json(2.0)}) {
        x = original; x["security_version"] = value; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    }
    for (const auto text : {"../root", "BadCase", "space key", ""}) { x = original; x["release_id"] = text; EXPECT_FALSE(parse_release_manifest(x.dump()).document); }
    x = original; x["sbom_sha256"] = std::string(64, '0'); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["sbom_sha256"] = std::string(64, 'A'); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, DuplicateComponentsContractsOwnersAndSourcesFailClosed) {
    const auto original = x;
    for (const auto field : {"components", "data_owners", "allowed_sources"}) { x = original; x[field].push_back(x[field][0]); EXPECT_FALSE(parse_release_manifest(x.dump()).document); }
    x = original; x["components"][0]["provides"].push_back(x["components"][0]["provides"][0]); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["components"][1]["requires"].push_back(x["components"][1]["requires"][0]); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, ProviderAndRequiredHealthReferencesMustExist) {
    const auto original = x;
    x["components"][1]["requires"][0]["provider"] = "missing"; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["trial"]["required_services"].push_back("missing"); EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, SemanticRangesAndTrialPolicyAreValidatedBeforeAssessment) {
    const auto original = x;
    x["hardware"]["profile_schema"]["min"] = 2; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["components"][1]["requires"][0]["min_minor"] = 2; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["data_owners"][0]["write_schema"] = 2; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["trial"]["policy"]["max_gap_ms"] = 2001; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["trial"]["policy"]["deadline_ms"] = 5000; EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, FutureMinorRequiresReaderOrExtensionSupportAndDiagnosticsAreBounded) {
    auto t = target(); x["version"]["minor"] = 1;
    EXPECT_EQ(assess(t).decision, Decision::compatible);
    x["version"]["minor"] = release_manifest_reader_minor + 1;
    x["version"]["minimum_reader_minor"] = release_manifest_reader_minor + 1; EXPECT_EQ(assess(t).decision, Decision::unknown);
    x["version"]["minimum_reader_minor"] = 0;
    for (int i = 0; i < 32; ++i) { x["extensions"]["required"].push_back("future." + std::to_string(i)); }
    const auto r = assess(t); EXPECT_EQ(r.decision, Decision::unknown); EXPECT_EQ(r.issues.size(), 16);
}
TEST_F(ReleaseTest, PlatformAbiLayoutCapabilityAndResourceMismatchAreIncompatible) {
    for (const auto field : {&PlatformRequirements::compatible, &PlatformRequirements::abi, &PlatformRequirements::libc, &PlatformRequirements::instruction,
            &PlatformRequirements::bootloader_profile, &PlatformRequirements::resource_profile}) {
        incompatible([&](auto& t) { t.platform.*field = "other"; }, Reason::platform);
    }
    incompatible([](auto& t) { ++t.platform.layout[0]; }, Reason::platform);
    incompatible([](auto& t) { t.platform.kernel_capabilities.clear(); }, Reason::platform);
    incompatible([](auto& t) { t.platform.update_capabilities.pop_back(); }, Reason::platform);
}
TEST_F(ReleaseTest, ActualHardwareCapabilitiesAndSchemaAreRequired) {
    incompatible([](auto& t) { t.hardware_capabilities.clear(); }, Reason::hardware);
    incompatible([](auto& t) { t.hardware_schema = 2; }, Reason::hardware);
}
TEST_F(ReleaseTest, SourceBridgeFallbackAndSecurityFloorDoNotUseSemverAlone) {
    incompatible([](auto& t) { t.current_release = "unknown.release"; }, Reason::source_release);
    incompatible([](auto& t) { t.fallback_release = "unknown.fallback"; }, Reason::fallback_release);
    incompatible([](auto& t) { t.current_security_version = 3; }, Reason::security_version);
    incompatible([](auto& t) { t.minimum_version = {1, 0, 0}; }, Reason::release_version);
    auto t = target(); t.security_floor = 2; EXPECT_EQ(assess(t).decision, Decision::unknown); // Invalid fallback catalog.
}
TEST_F(ReleaseTest, ContractMajorMinorAndFeatureRequirementsAreCheckedAcrossCandidateGraph) {
    auto t = target(); const auto original = x;
    x["components"][0]["provides"][0]["min_minor"] = 2; x["components"][0]["provides"][0]["max_minor"] = 2;
    EXPECT_EQ(assess(t).decision, Decision::incompatible);
    x = original; x["components"][0]["provides"][0]["major"] = 2; EXPECT_EQ(assess(t).decision, Decision::incompatible);
    x = original; x["components"][0]["provides"][0]["features"] = Json::array(); EXPECT_EQ(assess(t).decision, Decision::incompatible);
}
TEST_F(ReleaseTest, NewServerCanServeOldMinorButCannotGrantFeaturesFromANewerMinor) {
    auto t = target(); x["components"][0]["provides"][0]["max_minor"] = 2;
    EXPECT_EQ(assess(t).decision, Decision::compatible);
    auto& consumer = x["components"][2]["requires"][1]; consumer["min_minor"] = 0; consumer["max_minor"] = 0;
    EXPECT_EQ(assess(t).decision, Decision::incompatible); // time.read needs minor1.
    consumer["features"] = Json::array(); EXPECT_EQ(assess(t).decision, Decision::compatible);
}
TEST_F(ReleaseTest, ProvidedFeatureIdsAreUniqueAndCannotExceedContractMinorRange) {
    const auto original = x;
    auto& features = x["components"][0]["provides"][0]["features"];
    auto duplicate = features[0]; duplicate["min_minor"] = 1; features.push_back(duplicate);
    EXPECT_FALSE(parse_release_manifest(x.dump()).document);
    x = original; x["components"][0]["provides"][0]["features"][0]["min_minor"] = 2;
    EXPECT_FALSE(parse_release_manifest(x.dump()).document);
}
TEST_F(ReleaseTest, SharedDataRequiresExactFamilyWriteAndFallbackCompatibility) {
    incompatible([](auto& t) { t.owners[0].schema_id = "other.schema"; }, Reason::data_schema);
    incompatible([](auto& t) { t.owners[0].schema = 2; }, Reason::data_schema);
    incompatible([](auto& t) { t.owners[0].fallback_write_schema = 2; t.owners[0].fallback_read = {1, 2}; }, Reason::data_schema);
    auto t = target(); x["data_owners"].erase(0); EXPECT_EQ(assess(t).decision, Decision::incompatible);
    t = target(); t.owners.pop_back(); EXPECT_EQ(assess(t).decision, Decision::unknown);
}
TEST_F(ReleaseTest, CopyOnWriteNeedsMigrationEvenIfNewAppOnlyReadsTheTargetSchema) {
    auto t = target(); auto& owner = x["data_owners"][0];
    owner["read"] = {{"min", 2}, {"max", 2}}; owner["write_schema"] = 2; owner["rollback_mode"] = "copy_on_write";
    owner["migration"] = {{"id", "site-v1-to-v2"}, {"from_schemas", Json::array({1})}};
    EXPECT_EQ(assess(t).decision, Decision::needs_migration);
    owner["migration"]["from_schemas"] = Json::array({3}); EXPECT_EQ(assess(t).decision, Decision::incompatible);
}
TEST_F(ReleaseTest, ManifestCannotWeakenHealthPolicyOrRequireAnUnobservedService) {
    auto t = target(); const auto original = x;
    for (const auto& [field, value] : std::vector<std::pair<std::string, Json>>{{"probation_ms", 1000}, {"deadline_ms", 130000},
             {"max_age_ms", 3000}, {"max_gap_ms", 2000}, {"suspend_ms", 6}, {"require_time", false}}) {
        x = original; x["trial"]["policy"][field] = value; EXPECT_EQ(assess(t).decision, Decision::incompatible);
    }
    x = original; x["trial"]["required_services"].erase(0); EXPECT_EQ(assess(t).decision, Decision::incompatible);
    x = original; auto extra = x["components"][0]; extra["id"] = "future-agent"; x["components"].push_back(extra);
    x["trial"]["required_services"].push_back("future-agent"); EXPECT_EQ(assess(t).decision, Decision::unknown);
}
TEST_F(ReleaseTest, InvalidTargetCannotProduceGreenOrAnUnboundedAssessment) {
    auto t = target(); t.owners[0].generation = {}; EXPECT_EQ(assess(t).decision, Decision::unknown);
    t = target(); t.config = {}; EXPECT_EQ(assess(t).decision, Decision::unknown);
    t = target(); t.owners.push_back(t.owners[0]); EXPECT_EQ(assess(t).decision, Decision::unknown);
    t = target(); t.maximum_health_gap_ms = 3000; EXPECT_EQ(assess(t).decision, Decision::unknown);
    t = target(); t.required_components.resize(33, "bad"); EXPECT_EQ(assess(t).decision, Decision::unknown);
}
}
}
