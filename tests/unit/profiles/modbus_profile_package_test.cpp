#include <sbk_edge/profiles/modbus_profile_package.hpp>

#include "profiles/eh12_golden.hpp"
#include "profiles/mx02_golden.hpp"
#include "profiles/pm5300_golden.hpp"
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdlib>
#include <limits>

namespace sbk::edge::profiles {
namespace {
using Json = nlohmann::json;
using Error = ProfilePackageError;
using namespace std::chrono_literals;
const auto* source_override = std::getenv("SBK_MX02_TEST_ROOT");
const auto source = std::filesystem::path(source_override ? source_override : SBK_EDGE_SOURCE_ROOT);
const auto dir = source / "configs/device-profiles";
constexpr auto sampled_at = domain::DeviceSnapshot::TimePoint{20s};

Json manifest(std::string_view bytes) {
    const auto raw = Json::parse(bytes);
    return {{"format", "sbk.device-profile-package"}, {"package_schema_version", 1},
        {"profile_id", raw.at("profile_id")}, {"profile_revision", raw.at("profile_revision")},
        {"profile_sha256", profile_package_sha256(bytes).value()}};
}

void compare(const ModbusReadProfile& raw, const ModbusReadProfile& packaged, std::size_t block,
    std::span<const std::uint16_t> words) {
    std::array<domain::PointSample, max_profile_points> a{}, b{};
    const auto size = raw.decode_block(block, BlockRead::received, words, sampled_at, a);
    ASSERT_TRUE(size);
    ASSERT_EQ(packaged.decode_block(block, BlockRead::received, words, sampled_at, b), size);
    for (std::size_t index = 0; index < *size; ++index) {
        EXPECT_EQ(a[index].key, b[index].key);
        EXPECT_EQ(a[index].reading.quality, b[index].reading.quality);
        EXPECT_EQ(a[index].reading.value, b[index].reading.value);
        EXPECT_EQ(a[index].reading.sampled_at, b[index].reading.sampled_at);
        const auto* canonical = domain::find_point_definition(b[index].key.id);
        ASSERT_NE(canonical, nullptr);
        EXPECT_FALSE(canonical->unit.empty());
    }
}

TEST(ModbusProfilePackage, ThreeExistingSchemasMatchTheRawReaderOnExactPayloadBytes) {
    constexpr std::array names{"schneider-pm5300-v1.json", "sungrow-sg33cx-v1.json", "eh12-emu-v1.json"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        SCOPED_TRACE(names[i]);
        const auto bytes = file_test::get(dir / names[i]);
        const auto raw = load_modbus_read_profile(bytes);
        const auto wrapped = load_modbus_profile_package(manifest(bytes).dump(), bytes);
        ASSERT_TRUE(raw.profile && wrapped.package);
        const auto& wrapped_profile = *wrapped.package->profile;
        EXPECT_EQ(wrapped.package->payload, bytes);
        EXPECT_EQ(raw.profile->id(), wrapped_profile.id());
        EXPECT_EQ(raw.profile->revision(), wrapped_profile.revision());
        EXPECT_EQ(raw.profile->function(), wrapped_profile.function());
        EXPECT_EQ(raw.profile->transport(), wrapped_profile.transport());
        if (i == 1) {
            EXPECT_TRUE(wrapped_profile.matches_device(fixtures::sg33cx::identity));
            auto wrong = fixtures::sg33cx::identity;
            wrong[10] = 1;
            EXPECT_FALSE(wrapped_profile.matches_device(wrong));
            auto sentinel = fixtures::sg33cx::telemetry;
            sentinel[16] = std::numeric_limits<std::uint16_t>::max();
            sentinel[28] = sentinel[29] = std::numeric_limits<std::uint16_t>::max();
            compare(*raw.profile, wrapped_profile, 0, sentinel);
        }
        if (i == 2) {
            auto out_of_range = fixtures::eh12::charging;
            out_of_range[4] = 1001;
            compare(*raw.profile, wrapped_profile, 0, out_of_range);
        }
        for (std::size_t block = 0; block < raw.profile->blocks().size(); ++block) {
            const auto address = raw.profile->blocks()[block].address;
            const auto words = i == 0 ? fixtures::pm5300::words_at(address) : i == 1 ?
                fixtures::sg33cx::words_at(address) : std::span<const std::uint16_t>(fixtures::eh12::charging);
            ASSERT_EQ(words.size(), raw.profile->blocks()[block].count);
            compare(*raw.profile, wrapped_profile, block, words);
            compare(*raw.profile, wrapped_profile, block, words.first(words.size() - 1));
        }
    }
}

TEST(ModbusProfilePackage, DistinctGoldenPowerForAAndBUsesOnlyTheNewOffset) {
    const auto a_text = file_test::get(dir / "sungrow-sg33cx-v1.json");
    const auto b_text = file_test::get(source / "tests/fixtures/profiles/sg33cx-mx02-rev2.json");
    const auto a = load_modbus_profile_package(manifest(a_text).dump(), a_text);
    const auto b = load_modbus_profile_package(manifest(b_text).dump(), b_text);
    ASSERT_TRUE(a.package && b.package);
    std::array<domain::PointSample, 5> old{}, next{};
    ASSERT_EQ(a.package->profile->decode_block(0, BlockRead::received, fixtures::mx02::telemetry, sampled_at, old), 5U);
    ASSERT_EQ(b.package->profile->decode_block(0, BlockRead::received, fixtures::mx02::telemetry, sampled_at, next), 5U);
    for (std::size_t index = 0; index < old.size(); ++index) {
        EXPECT_EQ(old[index].key, next[index].key);
        EXPECT_EQ(next[index].reading.quality, domain::PointQuality::good);
        if (next[index].key.id == domain::PointId::active_power_total) {
            EXPECT_EQ(old[index].reading.value, fixtures::mx02::a_power_w);
            EXPECT_EQ(next[index].reading.value, fixtures::mx02::b_power_w);
        } else {
            EXPECT_EQ(old[index].reading.value, next[index].reading.value);
        }
    }
}

TEST(ModbusProfilePackage, RejectsExtraOrDuplicateManifestFieldsAndConflictingContent) {
    const auto bytes = file_test::get(dir / "sungrow-sg33cx-v1.json");
    const auto valid = manifest(bytes);
    for (const auto key : {"package_schema_version", "profile_revision", "profile_id", "profile_sha256"}) {
        auto missing = valid;
        missing.erase(key);
        EXPECT_EQ(load_modbus_profile_package(missing.dump(), bytes).error, Error::manifest);
    }
    auto next = valid;
    next["package_schema_version"] = 2;
    EXPECT_EQ(load_modbus_profile_package(next.dump(), bytes).error, Error::manifest);
    next = valid;
    next["extra"] = true;
    EXPECT_EQ(load_modbus_profile_package(next.dump(), bytes).error, Error::manifest);
    EXPECT_EQ(load_modbus_profile_package(valid.dump().substr(0, valid.dump().size() - 1) +
        ",\"profile_revision\":1}", bytes).error, Error::manifest);
    EXPECT_EQ(load_modbus_profile_package(valid.dump(), bytes + ' ').error, Error::digest);
    next = valid;
    next["profile_revision"] = 2;
    EXPECT_EQ(load_modbus_profile_package(next.dump(), bytes).error, Error::identity);
    EXPECT_EQ(load_modbus_profile_package(std::string(max_profile_manifest_bytes + 1, ' '), bytes).error, Error::input_too_large);
    EXPECT_EQ(load_modbus_profile_package(valid.dump(), std::string(max_profile_bytes + 1, ' ')).error, Error::input_too_large);
    for (const auto& [key, replacement] : std::array<std::pair<const char*, Json>, 2>{{{"function", 6}, {"schema_version", 4}}}) {
        auto altered = Json::parse(bytes);
        altered[key] = replacement;
        const auto serialized = altered.dump();
        EXPECT_EQ(load_modbus_profile_package(manifest(serialized).dump(), serialized).error, Error::mapping);
    }
}

TEST(ModbusProfilePackage, RejectsMissingExtraAndLinkedPackageFiles) {
    file_test::TempRoot root;
    auto fs = file_test::files(root.path);
    const auto bytes = file_test::get(dir / "sungrow-sg33cx-v1.json");
    ASSERT_TRUE(fs->create_directory("candidate").ok());
    ASSERT_TRUE(fs->write_new("candidate/manifest.json", manifest(bytes).dump()).ok());
    EXPECT_EQ(load_modbus_profile_package(*fs, "candidate").error, Error::file_layout);
    ASSERT_TRUE(fs->write_new("candidate/profile.json", bytes).ok());
    EXPECT_TRUE(load_modbus_profile_package(*fs, "candidate").package);
    ASSERT_TRUE(fs->write_new("candidate/extra", "x").ok());
    EXPECT_EQ(load_modbus_profile_package(*fs, "candidate").error, Error::file_layout);
    ASSERT_TRUE(fs->remove_file("candidate/extra").ok());
    ASSERT_TRUE(fs->remove_file("candidate/profile.json").ok());
    std::filesystem::create_symlink(dir / "sungrow-sg33cx-v1.json", root.path / "candidate/profile.json");
    EXPECT_EQ(load_modbus_profile_package(*fs, "candidate").error, Error::file_layout);
    EXPECT_EQ(load_modbus_profile_package(*fs, "../candidate").error, Error::file_layout);
}
}  // namespace
}  // namespace sbk::edge::profiles
