#include <sbk_edge/update/development/installed_catalog.hpp>
#include "support/durable_test_support.hpp"
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <gtest/gtest.h>
#include <fstream>
#include <iterator>
#include <functional>

namespace {
using namespace sbk::edge::update::development;
using Json = nlohmann::json;
std::string fixture(std::string_view path) {
    std::ifstream input(std::string(SBK_EDGE_SOURCE_ROOT) + '/' + std::string(path));
    if (!input) { throw std::runtime_error("installed_fixture"); }
    return {std::istreambuf_iterator<char>(input), {}};
}
class InstalledTrustParser : public ::testing::Test {
protected:
    Json value = Json::parse(fixture("tests/fixtures/update/installed-trust-v1.json"));
    void rejects(const std::function<void(Json&)>& change) { auto copy = value; change(copy); EXPECT_FALSE(parse_installed_trust(copy.dump())); }
};
TEST_F(InstalledTrustParser, ClosedModelAndSchemaDescribeSettingsWithoutMintingTrust) {
    const auto settings = parse_installed_trust(value.dump()); ASSERT_TRUE(settings);
    EXPECT_EQ(settings->revision, 1U); EXPECT_EQ(settings->prepare_timeout_ms, 30000);
    EXPECT_EQ(settings->current.files.expected_role, sbk::edge::update::InstallationRole::current);
    EXPECT_EQ(settings->fallback.files.expected_role, sbk::edge::update::InstallationRole::fallback);
    nlohmann::json_schema::json_validator schema;
    schema.set_root_schema(Json::parse(fixture("schemas/installed-trust-v1.schema.json")));
    EXPECT_NO_THROW(schema.validate(value)); value["verified"] = true; EXPECT_THROW(schema.validate(value), std::exception);
}
TEST_F(InstalledTrustParser, RejectsCallerAuthorityVersionsAndUnknownNestedKeys) {
    rejects([](auto& v) { v["verified"] = true; }); rejects([](auto& v) { v["format_version"] = 2; });
    rejects([](auto& v) { v["revision"] = "01"; }); rejects([](auto& v) { v["revision"] = 1; });
    rejects([](auto& v) { v["current"]["files"]["authority_uid"] = 21005; });
    rejects([](auto& v) { v["verifier"]["reader"]["sha256"] = std::string(64, '0'); });
    rejects([](auto& v) { v["fallback"]["artifact"]["job"] = std::string(32, 'A'); });
}
TEST_F(InstalledTrustParser, RejectsNoncanonicalPathsAndCollidingRoots) {
    rejects([](auto& v) { v["platform"]["root"] = "/etc/../etc"; });
    rejects([](auto& v) { v["platform"]["path"] = "../platform.json"; });
    rejects([](auto& v) { v["candidate_stage"] = v["current"]["stage_root"]; });
    rejects([](auto& v) { v["fallback"]["files"]["root"] = v["current"]["files"]["root"]; });
    rejects([](auto& v) { v["verifier"]["library_directory"] = "/tmp/lib:/usr/lib"; });
}
TEST_F(InstalledTrustParser, SharesNativeLimitsAndRejectsOverflowOrUnboundedWork) {
    rejects([](auto& v) { v["limits"]["artifact_bytes"] = "536870913"; });
    rejects([](auto& v) { v["limits"]["stage_quota_bytes"] = "536936447"; });
    rejects([](auto& v) { v["limits"]["reserve_free_bytes"] = "18446744073709551616"; });
    rejects([](auto& v) { v["limits"]["total_component_bytes"] = "1"; });
    rejects([](auto& v) { v["limits"]["prepare_timeout_ms"] = 30001; });
    rejects([](auto& v) { v["current"]["artifact"]["bytes"] = "536870913"; });
}
TEST_F(InstalledTrustParser, RejectsDuplicatesDeepOrOversizedDocuments) {
    EXPECT_FALSE(parse_installed_trust("{\"format\":1,\"format\":1}"));
    EXPECT_FALSE(parse_installed_trust(std::string(16385, ' ')));
    value["unexpected"] = Json::array(); auto* nested = &value["unexpected"];
    for (unsigned i = 0; i < 15; ++i) { nested->push_back(Json::array()); nested = &nested->at(0); }
    EXPECT_FALSE(parse_installed_trust(value.dump()));
}
TEST_F(InstalledTrustParser, V2UsesPhysicalSlotsWithIndependentRootsAndNoFixedRoles) {
    value = Json::parse(fixture("tests/fixtures/update/installed-trust-v2.json"));
    const nlohmann::json_schema::json_validator schema(Json::parse(fixture("schemas/installed-trust-v2.schema.json")));
    EXPECT_NO_THROW(schema.validate(value));
    auto settings = parse_installed_trust(value.dump());
    ASSERT_TRUE(settings && settings->slots);
    EXPECT_TRUE(settings->current.stage_root.empty());
    EXPECT_EQ(settings->slots->at(0).slot, "rootfs-a");
    EXPECT_EQ(settings->slots->at(0).record_root, settings->slots->at(1).record_root);
    std::swap(value["slots"][0], value["slots"][1]);
    settings = parse_installed_trust(value.dump());
    ASSERT_TRUE(settings && settings->slots);
    EXPECT_EQ(settings->slots->at(0).slot, "rootfs-b");

    rejects([](auto& v) { v["slots"].erase(1); });
    rejects([](auto& v) { v["slots"][0]["role"] = "current"; });
    rejects([](auto& v) { v["slots"][0]["slot"] = ".."; });
    rejects([](auto& v) { v["slots"][0]["slot"] = v["slots"][1]["slot"]; });
    rejects([](auto& v) { v["slots"][0]["component_root"] = v["slots"][1]["component_root"]; });
    rejects([](auto& v) { v["slots"][0]["record_root"] = v["slots"][1]["component_root"]; });
    rejects([](auto& v) { v["slots"][0]["retained_stage_root"] = v["candidate_stage"]; });
    rejects([](auto& v) { v["slots"][0]["retained_stage_root"] = v["slots"][1]["retained_stage_root"]; });
    value["current"] = Json::object();
    EXPECT_FALSE(parse_installed_trust(value.dump()));
    EXPECT_THROW(schema.validate(value), std::exception);
}
TEST_F(InstalledTrustParser, V2ResolvesOnlyTheCommittedSlotAndGenerationIntoRetainedStaging) {
    if (::geteuid() != 0) { GTEST_SKIP() << "requires isolated UID 0 for protected trust"; }
    using sbk::edge::storage::ConfigInstalledSlot;
    using sbk::edge::update::InstallationRole;
    value = Json::parse(fixture("tests/fixtures/update/installed-trust-v2.json"));
    file_test::TempRoot state;
    for (auto& slot : value["slots"]) { slot["record_root"] = state.path.string(); }
    const auto trust_path = state.path / "trust.json";
    file_test::put(trust_path, value.dump());
    class Clock final : public sbk::edge::update::UpdateClock {
        std::optional<sbk::edge::update::ClockPair> now() const noexcept override { return {{1000, 1100}}; }
    } clock;
    const sbk::edge::update::UpdateWindow window{clock, {1000, 1100}, 10000, 5, {}};
    const auto trusted = load_installed_bootstrap(trust_path, window);
    ASSERT_TRUE(trusted.bootstrap);
    auto ref = Json::parse(fixture("tests/fixtures/update/installed-reference-v2.json"));
    const ConfigInstalledSlot committed{"rootfs-a", ref["manifest_sha256"].get<std::string>(), 1,
        ref["install_operation_id"].get<std::string>(), ref["job_id"].get<std::string>()};
    const auto paths = installed_slot_paths(trusted.bootstrap->settings(), committed);
    ASSERT_TRUE(paths);
    EXPECT_EQ(paths->stage_root.parent_path(), "/var/lib/sbk/update/retained/a");
    EXPECT_TRUE(paths->stage_root.filename().string().starts_with("rootfs-a-g1-"));
    EXPECT_NE(paths->stage_root, trusted.bootstrap->settings().candidate_stage);
    EXPECT_FALSE(resolve_installed_slot_archive(*trusted.bootstrap, committed, InstallationRole::current, window));
    const auto reference = paths->record.root / paths->record.path;
    file_test::put(reference, ref.dump());
    const auto current = resolve_installed_slot_archive(*trusted.bootstrap, committed, InstallationRole::current, window);
    const auto fallback = resolve_installed_slot_archive(*trusted.bootstrap, committed, InstallationRole::fallback, window);
    ASSERT_TRUE(current && fallback);
    EXPECT_EQ(current->stage_root, fallback->stage_root);
    EXPECT_EQ(current->identity, fallback->identity);
    EXPECT_EQ(current->files.installed_slot->record_sha256, fallback->files.installed_slot->record_sha256);
    auto wrong = committed;
    wrong.generation = 2;
    EXPECT_FALSE(resolve_installed_slot_archive(*trusted.bootstrap, wrong, InstallationRole::current, window));
    wrong = committed;
    wrong.job_id = file_test::identifier(42);
    EXPECT_FALSE(resolve_installed_slot_archive(*trusted.bootstrap, wrong, InstallationRole::current, window));
    ref["slot"] = "rootfs-b";
    file_test::put(reference, ref.dump());
    EXPECT_FALSE(resolve_installed_slot_archive(*trusted.bootstrap, committed, InstallationRole::current, window));
}
TEST(InstalledRequestParser, IdentityOnlyCanonicalAndBounded) {
    const std::string prefix = "installed-catalog " + std::string(32, '1') + ' ' + std::string(64, '2') + ' ';
    const auto value = parse_installed_request(prefix + "65536"); ASSERT_TRUE(value); EXPECT_EQ(value->bytes, 65536U);
    for (const auto* suffix : {"0", "01", "-1", "18446744073709551616", "1 ", "1 /tmp/a", "1\n"}) { EXPECT_FALSE(parse_installed_request(prefix + suffix)); }
    EXPECT_FALSE(parse_installed_request("installed-catalog /tmp/file")); EXPECT_FALSE(parse_installed_request(prefix + std::string(200, '1')));
}
}  // namespace
