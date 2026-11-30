#include <sbk_edge/vpn/credential_validation.hpp>

#include <gtest/gtest.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/pkcs12.h>
#include <openssl/x509v3.h>

#include <array>
#include <chrono>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>

namespace sbk::edge::vpn {
namespace {

using namespace std::chrono;
using Error = CredentialValidationError;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Certificate = std::unique_ptr<X509, decltype(&X509_free)>;
using MemoryBio = std::unique_ptr<BIO, decltype(&BIO_free)>;

constexpr sys_seconds now = sys_days{year{2025}/6/1};
constexpr sys_seconds not_before = now - days{1};
constexpr sys_seconds not_after = now + days{1};
constexpr std::string_view identity = "edge.example";
constexpr char root_name[] = "Local CA";
constexpr char leaf_name[] = "edge.example";

void add_extension(X509* cert, X509* issuer, int nid, const char* value) {
    X509V3_CTX context{};
    X509V3_set_ctx(&context, issuer, cert, nullptr, nullptr, 0);
    const std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> extension{
        X509V3_EXT_conf_nid(nullptr, &context, nid, value), X509_EXTENSION_free};
    ASSERT_TRUE(extension);
    ASSERT_EQ(X509_add_ext(cert, extension.get(), -1), 1);
}

struct CertificateOptions {
    const char* common_name = leaf_name;
    bool ca = false;
    const char* san = "DNS:edge.example";
    const char* key_usage = "critical,digitalSignature";
    const char* eku = nullptr;
    const EVP_MD* digest = EVP_sha256();
    sys_seconds from = not_before;
    sys_seconds until = not_after;
};

void make_certificate(X509* cert, EVP_PKEY* key, int serial, const CertificateOptions& options,
                      X509* issuer = nullptr, EVP_PKEY* signing_key = nullptr) {
    ASSERT_NE(cert, nullptr);
    ASSERT_NE(key, nullptr);
    ASSERT_EQ(X509_set_version(cert, 2), 1);
    ASSERT_EQ(ASN1_INTEGER_set(X509_get_serialNumber(cert), serial), 1);
    ASSERT_NE(ASN1_TIME_set(X509_getm_notBefore(cert),
                           static_cast<std::time_t>(options.from.time_since_epoch().count())), nullptr);
    ASSERT_NE(ASN1_TIME_set(X509_getm_notAfter(cert),
                           static_cast<std::time_t>(options.until.time_since_epoch().count())), nullptr);
    ASSERT_EQ(X509_set_pubkey(cert, key), 1);
    ASSERT_EQ(X509_NAME_add_entry_by_txt(X509_get_subject_name(cert), "CN", MBSTRING_ASC,
                  reinterpret_cast<const unsigned char*>(options.common_name), -1, -1, 0), 1);
    issuer = issuer ? issuer : cert;
    ASSERT_EQ(X509_set_issuer_name(cert, X509_get_subject_name(issuer)), 1);
    ASSERT_NO_FATAL_FAILURE(add_extension(cert, issuer, NID_basic_constraints,
        options.ca ? "critical,CA:TRUE" : "critical,CA:FALSE"));
    ASSERT_NO_FATAL_FAILURE(add_extension(cert, issuer, NID_subject_key_identifier, "hash"));
    ASSERT_NO_FATAL_FAILURE(add_extension(cert, issuer, NID_authority_key_identifier, "keyid:always"));
    if (options.key_usage) {
        ASSERT_NO_FATAL_FAILURE(add_extension(cert, issuer, NID_key_usage, options.key_usage));
    }
    if (options.san) {
        ASSERT_NO_FATAL_FAILURE(add_extension(cert, issuer, NID_subject_alt_name, options.san));
    }
    if (options.eku) {
        ASSERT_NO_FATAL_FAILURE(add_extension(cert, issuer, NID_ext_key_usage, options.eku));
    }
    ASSERT_GT(X509_sign(cert, signing_key ? signing_key : key, options.digest), 0);
}

std::string bio_string(BIO* bio) {
    char* buffer = nullptr;
    const long length = BIO_get_mem_data(bio, &buffer);
    return length > 0 ? std::string{buffer, static_cast<std::size_t>(length)} : std::string{};
}

std::string encode_certificate(X509* certificate, bool pem = false) {
    const MemoryBio bio{BIO_new(BIO_s_mem()), BIO_free};
    if (!bio) {
        return {};
    }
    const int result = pem ? PEM_write_bio_X509(bio.get(), certificate) :
                             i2d_X509_bio(bio.get(), certificate);
    return result == 1 ? bio_string(bio.get()) : std::string{};
}

std::string encode_key(EVP_PKEY* key, bool pem = false, bool encrypted = false) {
    const MemoryBio bio{BIO_new(BIO_s_mem()), BIO_free};
    if (!bio) {
        return {};
    }
    const EVP_CIPHER* cipher = encrypted ? EVP_aes_256_cbc() : nullptr;
    std::array<char, 4> fixture_password{'t', 'e', 's', 't'};
    char* password = encrypted ? fixture_password.data() : nullptr;
    const int password_size = encrypted ? static_cast<int>(fixture_password.size()) : 0;
    const int result = pem ?
        PEM_write_bio_PKCS8PrivateKey(bio.get(), key, cipher, password, password_size, nullptr, nullptr) :
        i2d_PKCS8PrivateKey_bio(bio.get(), key, cipher, password, password_size, nullptr, nullptr);
    return result == 1 ? bio_string(bio.get()) : std::string{};
}

void expect_error(const CredentialValidationResult& result, Error expected) {
    ASSERT_TRUE(std::holds_alternative<Error>(result));
    EXPECT_EQ(std::get<Error>(result), expected);
}

class CredentialValidationTest : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(root_key, nullptr);
        ASSERT_NE(leaf_key, nullptr);
        ASSERT_NO_FATAL_FAILURE(make_certificate(root.get(), root_key.get(), 1, ca_options));
        root_bytes = encode_certificate(root.get());
        ASSERT_FALSE(root_bytes.empty());
        anchors = {root_bytes};
        policy = {anchors, identity, now};
        ASSERT_NO_FATAL_FAILURE(set_leaf({}));
    }

    void set_leaf(const CertificateOptions& options, EVP_PKEY* key = nullptr) {
        leaf.reset(X509_new());
        auto* pair = key ? key : leaf_key.get();
        ASSERT_NO_FATAL_FAILURE(make_certificate(
            leaf.get(), pair, 2, options, root.get(), root_key.get()));
        leaf_bytes = encode_certificate(leaf.get());
        key_bytes = encode_key(pair);
        ASSERT_FALSE(leaf_bytes.empty());
        ASSERT_FALSE(key_bytes.empty());
        material = {leaf_bytes, key_bytes, {}};
    }

    CredentialValidationResult validate() const { return validate_credential(material, policy); }

    const CertificateOptions ca_options{
        .common_name = root_name, .ca = true, .san = nullptr, .key_usage = "critical,keyCertSign,cRLSign",
        .from = now - days{60}, .until = now + days{60}};
    const Key root_key{EVP_EC_gen("P-256"), EVP_PKEY_free};
    const Key leaf_key{EVP_EC_gen("P-256"), EVP_PKEY_free};
    const Certificate root{X509_new(), X509_free};
    Certificate leaf{nullptr, X509_free};
    std::string leaf_bytes;
    std::string key_bytes;
    std::string root_bytes;
    std::array<std::string_view, 1> anchors{};
    CredentialMaterialView material{};
    CredentialValidationPolicy policy{};
};

TEST_F(CredentialValidationTest, AcceptsOnePemOrDerAndReturnsOnlyStableMetadata) {
    const auto der_result = validate();
    ASSERT_TRUE(std::holds_alternative<ValidatedCredential>(der_result));
    const auto pem_leaf = encode_certificate(leaf.get(), true) + " \t\r\n";
    const auto pem_key = encode_key(leaf_key.get(), true) + "\r\n";
    const auto pem_root = encode_certificate(root.get(), true);
    material = {pem_leaf, pem_key, {}};
    anchors.front() = pem_root;
    const auto pem_result = validate();
    ASSERT_TRUE(std::holds_alternative<ValidatedCredential>(pem_result));
    const auto& validated_der = std::get<ValidatedCredential>(der_result);
    const auto& validated_pem = std::get<ValidatedCredential>(pem_result);
    EXPECT_EQ(validated_der.valid_until_utc, not_after);
    EXPECT_EQ(validated_pem.valid_until_utc, not_after);
    EXPECT_EQ(validated_der.leaf_sha256, validated_pem.leaf_sha256);
    const std::array<unsigned char, 32> empty_digest{};
    EXPECT_NE(validated_der.leaf_sha256, empty_digest);
}

TEST_F(CredentialValidationTest, AcceptsRsa2048AndP384) {
    const Key rsa{EVP_RSA_gen(2048), EVP_PKEY_free};
    const Key p384{EVP_EC_gen("P-384"), EVP_PKEY_free};
    ASSERT_TRUE(rsa);
    ASSERT_TRUE(p384);
    for (auto* key : {rsa.get(), p384.get()}) {
        ASSERT_NO_FATAL_FAILURE(set_leaf({.eku = "1.3.6.1.5.5.7.3.17"}, key));
        EXPECT_TRUE(std::holds_alternative<ValidatedCredential>(validate()));
    }
}

TEST_F(CredentialValidationTest, UsesEarliestChainExpiryAndRequiresIntermediate) {
    const Key intermediate_key{EVP_EC_gen("P-256"), EVP_PKEY_free};
    const Certificate intermediate{X509_new(), X509_free};
    auto options = ca_options;
    options.common_name = "Intermediate";
    options.until = now + hours{1};
    ASSERT_NO_FATAL_FAILURE(make_certificate(
        intermediate.get(), intermediate_key.get(), 3, options, root.get(), root_key.get()));
    leaf.reset(X509_new());
    ASSERT_NO_FATAL_FAILURE(make_certificate(
        leaf.get(), leaf_key.get(), 2, {}, intermediate.get(), intermediate_key.get()));
    leaf_bytes = encode_certificate(leaf.get());
    material.leaf_certificate = leaf_bytes;
    expect_error(validate(), Error::untrusted_chain);
    const auto intermediate_bytes = encode_certificate(intermediate.get());
    const std::array<std::string_view, 1> intermediates{intermediate_bytes};
    material.intermediates = intermediates;
    const auto result = validate();
    ASSERT_TRUE(std::holds_alternative<ValidatedCredential>(result));
    EXPECT_EQ(std::get<ValidatedCredential>(result).valid_until_utc, options.until);
    policy.trusted_utc = options.until;
    expect_error(validate(), Error::certificate_expired);
}

TEST_F(CredentialValidationTest, RequiresExactDnsSanWithoutCnOrWildcardFallback) {
    for (const char* san : {static_cast<const char*>(nullptr), "DNS:other.example",
                           "DNS:*.example", "DNS:EDGE.example", "email:edge@example"}) {
        SCOPED_TRACE(san ? san : "missing SAN");
        ASSERT_NO_FATAL_FAILURE(set_leaf({.san = san}));
        expect_error(validate(), Error::identity_mismatch);
    }
    ASSERT_NO_FATAL_FAILURE(set_leaf({.san = "DNS:other.example,DNS:edge.example"}));
    EXPECT_TRUE(std::holds_alternative<ValidatedCredential>(validate()));
}

TEST_F(CredentialValidationTest, ValidatesTheConfiguredIdentitySyntax) {
    for (const auto* invalid : {"edge", ".edge.example", "edge..example",
                                "edge.123", "edge.example.", "Edge.example", "e-.example"}) {
        policy.local_identity = invalid;
        expect_error(validate(), Error::invalid_identity);
    }
}

TEST_F(CredentialValidationTest, RejectsAnotherValidKeyForTheSameCurve) {
    const auto other_key = encode_key(root_key.get());
    material.private_key = other_key;
    expect_error(validate(), Error::key_mismatch);
}

TEST_F(CredentialValidationTest, UsesTrustedUtcAtBothValidityBoundaries) {
    policy.trusted_utc.reset();
    expect_error(validate(), Error::untrusted_time);
    policy.trusted_utc = sys_seconds::max();
    expect_error(validate(), Error::untrusted_time);
    policy.trusted_utc = sys_seconds{} - seconds{1};
    expect_error(validate(), Error::untrusted_time);
    policy.trusted_utc = not_before - seconds{1};
    expect_error(validate(), Error::certificate_not_yet_valid);
    policy.trusted_utc = not_before;
    EXPECT_TRUE(std::holds_alternative<ValidatedCredential>(validate()));
    policy.trusted_utc = not_after - seconds{1};
    EXPECT_TRUE(std::holds_alternative<ValidatedCredential>(validate()));
    policy.trusted_utc = not_after;
    expect_error(validate(), Error::certificate_expired);
}

TEST_F(CredentialValidationTest, CandidateCaDoesNotGrantTrust) {
    const Key other_key{EVP_EC_gen("P-256"), EVP_PKEY_free};
    const Certificate other_root{X509_new(), X509_free};
    ASSERT_NO_FATAL_FAILURE(make_certificate(other_root.get(), other_key.get(), 4, ca_options));
    const auto wrong_anchor = encode_certificate(other_root.get());
    anchors.front() = wrong_anchor;
    const std::array<std::string_view, 1> untrusted{root_bytes};
    material.intermediates = untrusted;
    expect_error(validate(), Error::untrusted_chain);
    policy.issuer_trust_anchors = {};
    expect_error(validate(), Error::missing_trust_anchors);
}

TEST_F(CredentialValidationTest, RejectsMalformedAndWrongKindObjects) {
    material.leaf_certificate = "malformed";
    expect_error(validate(), Error::malformed_certificate);
    material.leaf_certificate = key_bytes;
    expect_error(validate(), Error::malformed_certificate);
    material.leaf_certificate = leaf_bytes;
    anchors.front() = "malformed";
    expect_error(validate(), Error::malformed_certificate);
    anchors.front() = root_bytes;
    material.private_key = "\x30\x02\xff\xff";
    expect_error(validate(), Error::malformed_private_key);
    const std::array<std::string_view, 1> empty_intermediate{};
    material.private_key = key_bytes;
    material.intermediates = empty_intermediate;
    expect_error(validate(), Error::malformed_certificate);
    material.intermediates = {};
    const auto prefixed = "Unexpected preface\n" + encode_certificate(leaf.get(), true);
    material.leaf_certificate = prefixed;
    expect_error(validate(), Error::malformed_certificate);
}

TEST_F(CredentialValidationTest, RejectsConcatenatedObjectsAndBinarySuffix) {
    const std::string der_with_suffix = leaf_bytes + '\0';
    material.leaf_certificate = der_with_suffix;
    expect_error(validate(), Error::trailing_data);
    const auto pem = encode_certificate(leaf.get(), true);
    const auto pem_chain = pem + pem;
    material.leaf_certificate = pem_chain;
    expect_error(validate(), Error::trailing_data);
    auto same_line_suffix = pem;
    ASSERT_TRUE(same_line_suffix.ends_with('\n'));
    same_line_suffix.insert(same_line_suffix.size() - 1, "junk");
    material.leaf_certificate = same_line_suffix;
    expect_error(validate(), Error::trailing_data);
    material.leaf_certificate = leaf_bytes;
    const auto two_keys = key_bytes + key_bytes;
    material.private_key = two_keys;
    expect_error(validate(), Error::trailing_data);
}

TEST_F(CredentialValidationTest, ReportsEncryptedPkcs8WithoutTryingToDecrypt) {
    for (const bool pem : {false, true}) {
        const auto encrypted = encode_key(leaf_key.get(), pem, true);
        ASSERT_FALSE(encrypted.empty());
        material.private_key = encrypted;
        expect_error(validate(), Error::encrypted_private_key);
    }
}

TEST_F(CredentialValidationTest, RejectsKeysAndSignaturesOutsideTheIkeProfile) {
    const Key weak{EVP_RSA_gen(1024), EVP_PKEY_free};
    const Key other_curve{EVP_EC_gen("P-521"), EVP_PKEY_free};
    ASSERT_TRUE(weak);
    ASSERT_TRUE(other_curve);
    ASSERT_NO_FATAL_FAILURE(set_leaf({}, weak.get()));
    expect_error(validate(), Error::unsupported_key);
    ASSERT_NO_FATAL_FAILURE(set_leaf({}, other_curve.get()));
    expect_error(validate(), Error::unsupported_key);
    ASSERT_NO_FATAL_FAILURE(set_leaf({.digest = EVP_sha1()}));
    expect_error(validate(), Error::unsupported_signature);
    ASSERT_NO_FATAL_FAILURE(set_leaf({}));
    const auto weak_key = encode_key(weak.get());
    material.private_key = weak_key;
    expect_error(validate(), Error::unsupported_key);
}

TEST_F(CredentialValidationTest, EnforcesLeafAndIssuerUsage) {
    ASSERT_NO_FATAL_FAILURE(set_leaf({.key_usage = nullptr}));
    expect_error(validate(), Error::invalid_certificate_usage);
    ASSERT_NO_FATAL_FAILURE(set_leaf({.key_usage = "critical,keyEncipherment"}));
    expect_error(validate(), Error::invalid_certificate_usage);
    ASSERT_NO_FATAL_FAILURE(set_leaf({.eku = "serverAuth"}));
    expect_error(validate(), Error::invalid_certificate_usage);
    ASSERT_NO_FATAL_FAILURE(set_leaf({}));
    anchors.front() = leaf_bytes;
    expect_error(validate(), Error::invalid_certificate_usage);
}

TEST_F(CredentialValidationTest, AppliesLimitsBeforeDecoding) {
    const std::string long_certificate(CredentialLimits::certificate_bytes + 1, 'a');
    const std::string long_key(CredentialLimits::private_key_bytes + 1, 'a');
    material.leaf_certificate = long_certificate;
    expect_error(validate(), Error::input_limit);
    material.leaf_certificate = leaf_bytes;
    material.private_key = long_key;
    expect_error(validate(), Error::input_limit);
    material.private_key = key_bytes;
    anchors.front() = long_certificate;
    expect_error(validate(), Error::input_limit);
    anchors.front() = root_bytes;
    const std::array<std::string_view, CredentialLimits::ca_count_per_group + 1> too_many{};
    material.intermediates = too_many;
    expect_error(validate(), Error::input_limit);
    material.intermediates = {};
    policy.issuer_trust_anchors = too_many;
    expect_error(validate(), Error::input_limit);
    policy.issuer_trust_anchors = anchors;
    material.private_key = {};
    expect_error(validate(), Error::missing_material);
}

TEST_F(CredentialValidationTest, EnforcesAggregateLimitAcrossIndividuallyBoundedInputs) {
    constexpr auto group_count = CredentialLimits::ca_count_per_group;
    const std::string incomplete_cert(CredentialLimits::certificate_bytes, 'a');
    const std::array<std::string_view, group_count> max_group{
        incomplete_cert, incomplete_cert, incomplete_cert, incomplete_cert};
    material.intermediates = max_group;
    policy.issuer_trust_anchors = max_group;
    expect_error(validate(), Error::input_limit);
}

TEST_F(CredentialValidationTest, AcceptsAnObjectAtItsByteLimit) {
    auto padded_leaf = encode_certificate(leaf.get(), true);
    auto padded_key = encode_key(leaf_key.get(), true);
    padded_leaf.resize(CredentialLimits::certificate_bytes, ' ');
    padded_key.resize(CredentialLimits::private_key_bytes, '\n');
    material = {padded_leaf, padded_key, {}};
    EXPECT_TRUE(std::holds_alternative<ValidatedCredential>(validate()));
}

TEST_F(CredentialValidationTest, DoesNotLeaveParserDiagnostics) {
    ERR_clear_error();
    material.private_key = "\x30\x02\xff\xff";
    expect_error(validate(), Error::malformed_private_key);
    EXPECT_EQ(ERR_peek_error(), 0UL);
    ERR_raise(ERR_LIB_USER, 1);
    const auto caller_error = ERR_peek_error();
    expect_error(validate(), Error::malformed_private_key);
    EXPECT_EQ(ERR_get_error(), caller_error);
    EXPECT_EQ(ERR_peek_error(), 0UL);
}

}  // namespace
}  // namespace sbk::edge::vpn
