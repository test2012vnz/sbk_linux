#include <sbk_edge/storage/config_catalog.hpp>
#include <gtest/gtest.h>

namespace sbk::edge::storage {
namespace {
FileConfigSnapshot source() {
    return {{std::string(32, '1'), "local", std::string(32, '2'), 7, std::string(32, '3')}, std::string(64, 'a'), std::string(64, 'b'),
        {{"site.json", "sbk.site", "1", "secret body"}, {"network.json", "sbk.network", "2", "private body"}}, 1, {}};
}
TEST(ConfigCatalog, ProjectsCanonicalMetadataWithoutReadingDocumentBodies) {
    auto input = source(); const auto projected = describe_config_snapshot(input, 2); ASSERT_TRUE(projected);
    EXPECT_EQ(projected->version, input.version);
    EXPECT_EQ(projected->generation_metadata_format, 1U); EXPECT_EQ(projected->store_metadata_format, 2U);
    EXPECT_EQ(projected->documents, (std::vector<ConfigDocumentSchema>{{"network.json", "sbk.network", "2"}, {"site.json", "sbk.site", "1"}}));
    input.files[0].bytes.assign(4 * 1024 * 1024, 'x'); input.files[1].bytes = "changed bytes not inspected by metadata projection";
    EXPECT_EQ(describe_config_snapshot(input, 2), projected);
}
TEST(ConfigCatalog, RejectsMissingIdentitiesHashesFormatsAndFutureDocuments) {
    auto s = source(); s.version.revision = 0; EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.version.store_id.assign(32, '0'); EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.hardware_profile_digest.assign(64, '0'); EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.content_digest = "malformed"; EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.metadata_format = 2; EXPECT_FALSE(describe_config_snapshot(s, 1));
    EXPECT_TRUE(describe_config_snapshot(s, 2)); EXPECT_FALSE(describe_config_snapshot(s, 4));
    s = source(); s.files[0].name = "unknown.json"; EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.files.push_back(s.files[0]); EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.files[0].schema_id.assign(129, 'x'); EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.files[0].schema_version = std::string("1\0x", 3); EXPECT_FALSE(describe_config_snapshot(s, 2));
    s = source(); s.files.clear(); EXPECT_FALSE(describe_config_snapshot(s, 2));
}
TEST(ConfigCatalog, CoversExistingStoreDocumentCatalogWithinFixedBudget) {
    auto s = source(); s.files.clear();
    for (auto name : file_config_document_names) { s.files.push_back({std::string(name), "sbk.schema", "1", "unused"}); }
    ASSERT_TRUE(describe_config_snapshot(s, 2));
    s.files.push_back({"site.json", "sbk.schema", "1", ""}); EXPECT_FALSE(describe_config_snapshot(s, 2));
}
TEST(ConfigCatalog, ExistingFactoryResetControlFormatThreeIsIndependentOfGenerationFormat) {
    auto s = source(); s.metadata_format = 2;
    const auto metadata = describe_config_snapshot(s, 3);
    ASSERT_TRUE(metadata); EXPECT_EQ(metadata->generation_metadata_format, 2U); EXPECT_EQ(metadata->store_metadata_format, 3U);
    EXPECT_FALSE(describe_config_snapshot(s, 4));
}
}
}
