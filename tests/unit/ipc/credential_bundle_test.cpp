#include <sbk_edge/ipc/manager_config/credential_bundle.hpp>
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>
namespace {
namespace mc = sbk::edge::ipc::manager_config;
using Bytes = std::vector<std::byte>;
struct Entry { std::uint8_t type; std::uint8_t flags{}; Bytes payload; };
Bytes bytes(std::string_view text) {
    Bytes output;
    output.reserve(text.size());
    for (const auto value : text) { output.push_back(static_cast<std::byte>(static_cast<unsigned char>(value))); }
    return output;
}
Bytes make_bundle(const std::vector<Entry>& entries) {
    Bytes output{std::byte{'S'}, std::byte{'B'}, std::byte{'K'}, std::byte{'C'}, std::byte{0}, std::byte{1},
        static_cast<std::byte>(static_cast<unsigned char>(entries.size() >> 8U)),
        static_cast<std::byte>(static_cast<unsigned char>(entries.size()))};
    for (const auto& entry : entries) {
        const auto length = static_cast<std::uint32_t>(entry.payload.size());
        output.push_back(static_cast<std::byte>(entry.type));
        output.push_back(static_cast<std::byte>(entry.flags));
        output.push_back(static_cast<std::byte>(static_cast<unsigned char>(length >> 24U)));
        output.push_back(static_cast<std::byte>(static_cast<unsigned char>(length >> 16U)));
        output.push_back(static_cast<std::byte>(static_cast<unsigned char>(length >> 8U)));
        output.push_back(static_cast<std::byte>(static_cast<unsigned char>(length)));
        output.insert(output.end(), entry.payload.begin(), entry.payload.end());
    }
    return output;
}
std::vector<Entry> minimum_entries() { return {{1, 0, bytes("k")}, {2, 0, bytes("l")}, {4, 0, bytes("c")}}; }
mc::CredentialBundleResult parse_bundle(std::span<const std::byte> frame) {
    const auto descriptor = mc::describe_credential_bundle(frame);
    if (!descriptor) { return {std::nullopt, mc::CredentialBundleError::too_large}; }
    return mc::parse_credential_bundle(frame, *descriptor);
}
Bytes golden_vector() {
    return {std::byte{0x53}, std::byte{0x42}, std::byte{0x4b}, std::byte{0x43}, std::byte{0x00}, std::byte{0x01},
        std::byte{0x00}, std::byte{0x03}, std::byte{0x01}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
        std::byte{0x00}, std::byte{0x01}, std::byte{0x00}, std::byte{0x02}, std::byte{0x00}, std::byte{0x00},
        std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x00}, std::byte{0x04}, std::byte{0x00},
        std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x00}};
}
TEST(CredentialBundle, ParsesGoldenVectorAsBorrowedViews) {
    const auto golden = golden_vector();
    const auto descriptor = mc::describe_credential_bundle(golden);
    ASSERT_TRUE(descriptor);
    EXPECT_EQ(descriptor->total_bytes, golden.size());
    const auto parsed = mc::parse_credential_bundle(golden, *descriptor);
    ASSERT_TRUE(parsed.successful());
    ASSERT_EQ(parsed.value->count, 3U);
    EXPECT_EQ(parsed.value->entries[0].type, mc::CredentialEntryType::private_key);
    EXPECT_EQ(parsed.value->entries[1].type, mc::CredentialEntryType::local_leaf);
    EXPECT_EQ(parsed.value->entries[2].type, mc::CredentialEntryType::remote_ca);
    EXPECT_EQ(parsed.value->entries[0].bytes.data(), golden.data() + 14);
    EXPECT_EQ(parsed.value->entries[2].bytes.size(), 1U);
}
TEST(CredentialBundle, RejectsEveryTruncatedGoldenVectorPrefix) {
    const auto golden = golden_vector();
    for (std::size_t size = 0; size < golden.size(); ++size) {
        EXPECT_FALSE(parse_bundle(std::span{golden}.first(size)).successful()) << size;
    }
}
TEST(CredentialBundle, RejectsInvalidHeaderAndCounts) {
    auto invalid = make_bundle(minimum_entries());
    invalid[0] = std::byte{'X'};
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::bad_magic);
    invalid = make_bundle(minimum_entries());
    invalid[5] = std::byte{2};
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::unsupported_version);
    invalid = make_bundle(minimum_entries());
    invalid[7] = std::byte{2};
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::invalid_entry_count);
    invalid = make_bundle(minimum_entries());
    invalid[7] = std::byte{15};
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::invalid_entry_count);
    invalid = make_bundle(minimum_entries());
    invalid[7] = std::byte{4};
    EXPECT_FALSE(parse_bundle(invalid).successful());
    invalid.resize(mc::credential_bundle_max_bytes + 1);
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::too_large);
}
TEST(CredentialBundle, RejectsMalformedEntriesAndTrailingData) {
    auto invalid = make_bundle({{1, 0, bytes("k")}, {2, 1, bytes("l")}, {4, 0, bytes("c")}});
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::invalid_flags);
    invalid = make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")}, {6, 0, bytes("c")}});
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::invalid_entry_type);
    invalid = make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")}, {4, 0, {}}});
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::zero_length);
    invalid = make_bundle({{1, 0, bytes("k")}, {4, 0, bytes("c")}, {2, 0, bytes("l")}});
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::noncanonical_order);
    invalid = make_bundle(minimum_entries());
    invalid.push_back(std::byte{0});
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::trailing_bytes);
    invalid = make_bundle(minimum_entries());
    invalid[24] = std::byte{0x7f};
    EXPECT_EQ(parse_bundle(invalid).error, mc::CredentialBundleError::length_out_of_bounds);
}
TEST(CredentialBundle, RequiresKeyLeafRemoteTrustAndBoundsRepeatedTypes) {
    EXPECT_EQ(parse_bundle(make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")},
        {3, 0, bytes("i")}})).error, mc::CredentialBundleError::missing_required_entry);
    EXPECT_EQ(parse_bundle(make_bundle({{1, 0, bytes("k")}, {4, 0, bytes("c")},
        {5, 0, bytes("r")}})).error, mc::CredentialBundleError::missing_required_entry);
    EXPECT_EQ(parse_bundle(make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")},
        {3, 0, bytes("a")}, {3, 0, bytes("b")}, {3, 0, bytes("c")}, {3, 0, bytes("d")},
        {3, 0, bytes("e")}, {4, 0, bytes("z")}})).error, mc::CredentialBundleError::invalid_entry_count);
    EXPECT_EQ(parse_bundle(make_bundle({{1, 0, bytes("k")}, {1, 0, bytes("q")},
        {2, 0, bytes("l")}, {4, 0, bytes("c")}})).error, mc::CredentialBundleError::invalid_entry_count);
    EXPECT_EQ(parse_bundle(make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")},
        {2, 0, bytes("m")}, {4, 0, bytes("c")}})).error, mc::CredentialBundleError::invalid_entry_count);
    const auto maximum = make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")},
        {3, 0, bytes("i")}, {3, 0, bytes("j")}, {3, 0, bytes("k")}, {3, 0, bytes("l")},
        {4, 0, bytes("d")}, {4, 0, bytes("c")}, {4, 0, bytes("b")}, {4, 0, bytes("a")},
        {5, 0, bytes("d")}, {5, 0, bytes("c")}, {5, 0, bytes("b")}, {5, 0, bytes("a")}});
    const auto maximum_parsed = parse_bundle(maximum);
    ASSERT_TRUE(maximum_parsed.successful());
    EXPECT_EQ(maximum_parsed.value->count, mc::credential_bundle_max_entries);
}
TEST(CredentialBundle, RequiresRemoteCaAndCrlEntriesSortedBySha256) {
    const auto sorted = make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")}, {4, 0, bytes("b")}, {4, 0, bytes("a")}});
    EXPECT_TRUE(parse_bundle(sorted).successful());
    const auto unsorted_ca = make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")}, {4, 0, bytes("a")}, {4, 0, bytes("b")}});
    EXPECT_EQ(parse_bundle(unsorted_ca).error, mc::CredentialBundleError::noncanonical_order);
    const auto unsorted_crl = make_bundle({{1, 0, bytes("k")}, {2, 0, bytes("l")}, {4, 0, bytes("c")},
        {5, 0, bytes("a")}, {5, 0, bytes("b")}});
    EXPECT_EQ(parse_bundle(unsorted_crl).error, mc::CredentialBundleError::noncanonical_order);
}
TEST(CredentialBundle, DescriptorBindsVersionTotalLengthAndWholeFrameDigest) {
    const auto golden = golden_vector();
    const auto descriptor = mc::describe_credential_bundle(golden);
    ASSERT_TRUE(descriptor);
    const std::array<std::uint8_t, mc::credential_bundle_sha256_bytes> expected_digest{
        0x63, 0xf1, 0xb1, 0x9e, 0x64, 0x69, 0x51, 0x04, 0x63, 0xff, 0x19, 0xbd, 0xd7, 0x2f, 0xcd, 0x9f,
        0x50, 0xa5, 0x9d, 0x1b, 0x8c, 0x22, 0xa0, 0xf3, 0xd3, 0xfd, 0x41, 0xdf, 0x67, 0xc2, 0xc5, 0x5d};
    EXPECT_EQ(descriptor->sha256, expected_digest);
    EXPECT_TRUE(mc::parse_credential_bundle(golden, *descriptor).successful());
    auto invalid = *descriptor;
    --invalid.total_bytes;
    EXPECT_EQ(mc::parse_credential_bundle(golden, invalid).error, mc::CredentialBundleError::descriptor_mismatch);
    invalid = *descriptor;
    invalid.version = 2;
    EXPECT_EQ(mc::parse_credential_bundle(golden, invalid).error, mc::CredentialBundleError::unsupported_version);
    invalid = *descriptor;
    invalid.sha256[0] ^= 1U;
    EXPECT_EQ(mc::parse_credential_bundle(golden, invalid).error, mc::CredentialBundleError::digest_mismatch);
}
}
