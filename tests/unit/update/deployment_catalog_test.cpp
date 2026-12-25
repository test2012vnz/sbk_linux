#include <sbk_edge/update/deployment_catalog.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <gtest/gtest.h>
#include <fstream>
#include <iterator>
#include <utility>

namespace sbk::edge::update {
namespace {
using Json = nlohmann::json;
std::string read(std::string_view path) {
    std::ifstream file(std::string(SBK_EDGE_SOURCE_ROOT) + '/' + std::string(path));
    return {std::istreambuf_iterator<char>(file), {}};
}
class DeploymentCatalog : public ::testing::Test {
protected:
    Json platform = Json::parse(read("tests/fixtures/update/platform-deployment-v1.json"));
    Json installed = Json::parse(read("tests/fixtures/update/installed-reference-v1.json"));
    bool platform_valid() { return bool(parse_platform_deployment(platform.dump()).document); }
    bool installed_valid() { return bool(parse_installed_reference(installed.dump()).document); }
};
TEST_F(DeploymentCatalog, ModelDocumentsMatchTheirOwnSchemasWithoutProvingInstalledOrBootCapabilities) {
    for (const auto& [path, value] : {std::pair{"schemas/update-platform-v1.schema.json", platform}, std::pair{"schemas/installed-release-v1.schema.json", installed}}) {
        nlohmann::json_schema::json_validator validator(Json::parse(read(path))); EXPECT_NO_THROW(validator.validate(value));
    }
    const auto result = parse_platform_deployment(platform.dump()); ASSERT_TRUE(result.document);
    EXPECT_EQ(result.document->settings().requirements.compatible, "sbk.edge.qemu.ab-model");
    EXPECT_EQ(result.document->settings().minimum_memtotal_kib, 196608U);
    EXPECT_EQ(result.document->settings().data_owners.size(), 5U); EXPECT_TRUE(installed_valid());
}
TEST_F(DeploymentCatalog, RawWhitespaceChangesDigestAndParsedDocumentsOutliveInput) {
    auto bytes = platform.dump(); const auto first = parse_platform_deployment(bytes); const auto second = parse_platform_deployment(bytes + '\n');
    ASSERT_TRUE(first.document); ASSERT_TRUE(second.document); EXPECT_NE(first.document->sha256(), second.document->sha256());
    bytes.clear(); EXPECT_EQ(first.document->settings().revision, 1U);
}
TEST_F(DeploymentCatalog, UnknownAuthorityFlagsAndDuplicateKeysAreNeverAdmitted) {
    platform["verified"] = true; EXPECT_FALSE(platform_valid()); installed["booted"] = true; EXPECT_FALSE(installed_valid());
    auto bytes = platform.dump(); bytes.insert(1, "\"format_version\":1,"); EXPECT_FALSE(parse_platform_deployment(bytes).document);
    bytes = installed.dump(); bytes.insert(1, "\"role\":\"fallback\","); EXPECT_FALSE(parse_installed_reference(bytes).document);
}
TEST_F(DeploymentCatalog, FormatAndIntegerSpellingsAreStrict) {
    for (const Json& bad : {Json(1.0), Json(true), Json("1"), Json(-1), Json(2)}) {
        platform["format_version"] = bad; EXPECT_FALSE(platform_valid()); installed["format_version"] = bad; EXPECT_FALSE(installed_valid());
    }
}
TEST_F(DeploymentCatalog, RevisionIsPositiveCanonicalUint64String) {
    for (auto bad : {"0", "01", "-1", "18446744073709551616", "1.0"}) {
        platform["revision"] = bad; installed["revision"] = bad; EXPECT_FALSE(platform_valid()); EXPECT_FALSE(installed_valid());
    }
    platform["revision"] = "18446744073709551615"; EXPECT_TRUE(platform_valid());
}
TEST_F(DeploymentCatalog, RequiredSourceSetsCannotBeEmptyDuplicatedOrUnknownHealthService) {
    const auto original = platform;
    for (auto field : {"required_components", "required_data_owners", "required_health_services"}) {
        platform = original; platform[field] = Json::array(); EXPECT_FALSE(platform_valid());
        platform = original; platform[field].push_back(platform[field][0]); EXPECT_FALSE(platform_valid());
    }
    platform = original; platform["required_health_services"].push_back("missing-component"); EXPECT_FALSE(platform_valid());
}
TEST_F(DeploymentCatalog, DigestIdsMemoryAndClosedNestedPolicyAreValidated) {
    const auto original = platform;
    platform["platform"]["layout_sha256"] = std::string(64, '0'); EXPECT_FALSE(platform_valid());
    platform = original; platform["minimum_memtotal_kib"] = 1; EXPECT_FALSE(platform_valid());
    platform = original; platform["platform"]["abi"] = "../../target"; EXPECT_FALSE(platform_valid());
    platform = original; platform["platform"]["observed"] = true; EXPECT_FALSE(platform_valid());
}
TEST_F(DeploymentCatalog, InstalledRoleAndDistinctMappingAreExact) {
    const auto original = installed; installed["role"] = "candidate"; EXPECT_FALSE(installed_valid());
    installed = original; installed["components"][1]["id"] = installed["components"][0]["id"]; EXPECT_FALSE(installed_valid());
    installed = original; installed["components"][1]["path"] = installed["components"][0]["path"]; EXPECT_FALSE(installed_valid());
    installed = original; installed["components"][0]["sha256"] = std::string(64, '1'); EXPECT_FALSE(installed_valid());
    installed = original; installed["role"] = "fallback"; EXPECT_TRUE(installed_valid());
}
TEST_F(DeploymentCatalog, InstalledSlotV2HasNoRoleAndRequiresExactInstallLineage) {
    installed = Json::parse(read("tests/fixtures/update/installed-reference-v2.json"));
    const nlohmann::json_schema::json_validator schema(Json::parse(read("schemas/installed-release-v2.schema.json")));
    EXPECT_NO_THROW(schema.validate(installed));
    const auto result = parse_installed_reference(installed.dump());
    ASSERT_TRUE(result.document);
    const auto& ref = result.document->reference();
    EXPECT_FALSE(ref.role);
    ASSERT_TRUE(ref.installed_slot);
    EXPECT_EQ(ref.installed_slot->lineage.generation, 1U);
    EXPECT_EQ(ref.installed_slot->bundle_bytes, 65536U);

    const auto update = installed;
    installed["role"] = "current";
    EXPECT_FALSE(installed_valid());
    EXPECT_THROW(schema.validate(installed), std::exception);
    installed = update;
    installed["install_generation"] = "0";
    EXPECT_FALSE(installed_valid());
    EXPECT_THROW(schema.validate(installed), std::exception);
    installed["install_operation_id"] = nullptr;
    installed["job_id"] = nullptr;
    EXPECT_TRUE(installed_valid());
    EXPECT_NO_THROW(schema.validate(installed));
    installed["install_generation"] = "2";
    EXPECT_FALSE(installed_valid());
    EXPECT_THROW(schema.validate(installed), std::exception);
    installed = update;
    installed["archive_job"] = std::string(32, '0');
    EXPECT_FALSE(installed_valid());
    installed = update;
    installed["install_generation"] = "00";
    EXPECT_FALSE(installed_valid());
    installed = update;
    installed["bundle_bytes"] = "18446744073709551616";
    EXPECT_FALSE(installed_valid());
}
TEST_F(DeploymentCatalog, MappingPathsCannotEscapeOrAliasAnInstalledRoot) {
    for (auto path : {"/bin/app", "../app", "bin/../app", "./app", "bin//app", "bin/app/", "bin/./app", "C:\\app", "bin/a b", "bin/.."}) {
        installed["components"][0]["path"] = path; EXPECT_FALSE(installed_valid()) << path; EXPECT_FALSE(deployment_relative_path(path));
    }
    EXPECT_TRUE(deployment_relative_path("usr/lib/libstdc++.so.6")); EXPECT_FALSE(deployment_relative_path(std::string("bin/app\0alias", 13)));
}
TEST_F(DeploymentCatalog, DocumentCountDepthStringAndByteBudgetsAreBounded) {
    EXPECT_FALSE(parse_platform_deployment(std::string(deployment_document_max_bytes + 1, ' ')).document);
    EXPECT_FALSE(parse_installed_reference(std::string(deployment_document_max_bytes + 1, ' ')).document);
    installed["components"][0]["path"] = std::string(1025, 'a'); EXPECT_FALSE(installed_valid());
    installed["components"] = Json::array(); EXPECT_FALSE(installed_valid());
    platform["required_data_owners"] = Json::array();
    for (unsigned n = 0; n < 17; ++n) { platform["required_data_owners"].push_back("owner-" + std::to_string(n)); }
    EXPECT_FALSE(platform_valid());
}
}  // namespace
}  // namespace sbk::edge::update
