#include "../registry_fixture.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::test;

class FailingHasher final : public config::ProfileHasher {
public:
    explicit FailingHasher(unsigned mode) : mode_(mode) {}
    std::optional<std::string> digest(std::string_view) const override {
        if (mode_ == 0) { return std::nullopt; }
        if (mode_ == 1) { return std::string(64, 'Z'); }
        if (mode_ == 2) { throw std::runtime_error("Private diagnostic must not escape."); }
        return std::string(65, 'a');
    }
private:
    unsigned mode_;
};

TEST(ProfileHash, GoldenVectorsAndInputBound) {
    config::OpenSslProfileHasher hasher;
    EXPECT_EQ(hasher.digest(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(hasher.digest("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_FALSE(hasher.digest(std::string(config::max_config_bytes + 1, 'a')));
}

TEST(ProfileHash, ProfileMatchesExactFixtureBytesAndOwnsItsInventory) {
    config::HardwareConfigLoader loader;
    auto bytes = fixture_bytes();
    const auto loaded = loader.load_profile_text(bytes);
    ASSERT_TRUE(loaded.valid());
    EXPECT_EQ(loaded.profile->sha256(), SBK_EDGE_PROFILE_FIXTURE_SHA256);
    bytes.assign(bytes.size(), 'x');
    EXPECT_EQ(loaded.profile->inventory().rs485_ports.front().id, "rs485_1");
    EXPECT_EQ(loaded.profile->inventory().ethernet_ports.front().id, "eth_1");
}

TEST(ProfileHash, WhitespaceChangesHashWithoutChangingBinding) {
    config::HardwareConfigLoader loader;
    const auto original = loader.load_profile_text(fixture_bytes());
    const auto changed = loader.load_profile_text(" \n" + fixture_bytes());
    ASSERT_TRUE(original.valid());
    ASSERT_TRUE(changed.valid());
    EXPECT_NE(original.profile->sha256(), changed.profile->sha256());
    EXPECT_EQ(original.profile->inventory().rs485_ports.front().device,
              changed.profile->inventory().rs485_ports.front().device);
}

TEST(ProfileHash, InvalidAndOversizedInputsNeverProduceProfile) {
    config::HardwareConfigLoader loader;
    for (const auto& bytes : {std::string("{}"), std::string("not json"), std::string(config::max_config_bytes + 1, 'x')}) {
        const auto result = loader.load_profile_text(bytes);
        EXPECT_FALSE(result.valid());
        EXPECT_FALSE(result.profile);
        EXPECT_FALSE(result.diagnostics.empty());
        EXPECT_FALSE(result.internal_error);
    }
    const auto missing = loader.load_profile_file(fixture_path("nonexistent.hardware.json"));
    EXPECT_FALSE(missing.valid());
    ASSERT_FALSE(missing.diagnostics.empty());
    EXPECT_EQ(missing.diagnostics.front().code, domain::DiagnosticCode::input_io_error);
    const auto invalid_before_hash = loader.load_profile_text("{}", FailingHasher(2));
    EXPECT_FALSE(invalid_before_hash.internal_error);
    EXPECT_FALSE(invalid_before_hash.diagnostics.empty());
}

class HashFailureTest : public testing::TestWithParam<unsigned> {};
TEST_P(HashFailureTest, ProviderFailureDoesNotPublishProfile) {
    config::HardwareConfigLoader loader;
    const auto result = loader.load_profile_text(fixture_bytes(), FailingHasher(GetParam()));
    EXPECT_FALSE(result.valid());
    EXPECT_FALSE(result.profile);
    EXPECT_TRUE(result.diagnostics.empty());
    EXPECT_EQ(result.internal_error, config::ProfileLoadFailure::hash_failed);
}
INSTANTIATE_TEST_SUITE_P(NullMalformedThrowAndLength, HashFailureTest, testing::Range(0U, 4U));

class FileReplacingHasher final : public config::ProfileHasher {
public:
    explicit FileReplacingHasher(std::filesystem::path path) : path_(std::move(path)) {}
    std::optional<std::string> digest(std::string_view bytes) const override {
        std::ofstream replacement(path_, std::ios::binary | std::ios::trunc);
        replacement << "{}";
        replacement.close();
        return config::OpenSslProfileHasher{}.digest(bytes);
    }
private:
    std::filesystem::path path_;
};

TEST(ProfileHash, FileReplacementDuringHashCannotChangeValidatedBuffer) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("sbk-edge-profile-" + std::to_string(::getpid()));
    ASSERT_TRUE(std::filesystem::create_directory(directory));
    const auto path = directory / "hardware.json";
    struct Cleanup {
        std::filesystem::path file, directory;
        ~Cleanup() { std::error_code error; std::filesystem::remove(file, error); std::filesystem::remove(directory, error); }
    } cleanup{path, directory};
    {
        std::ofstream output(path, std::ios::binary);
        output << fixture_bytes();
    }
    config::HardwareConfigLoader loader;
    const auto result = loader.load_profile_file(path, FileReplacingHasher(path));
    ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.profile->sha256(), SBK_EDGE_PROFILE_FIXTURE_SHA256);
    EXPECT_EQ(result.profile->inventory().profile_id, "lab-1rs485-1eth");
    EXPECT_FALSE(loader.load_profile_file(path).valid());
}
}  // namespace
