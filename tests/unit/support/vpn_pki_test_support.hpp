#pragma once

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <chrono>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>

namespace sbk::edge::vpn_test {

using CertPtr = std::unique_ptr<X509, decltype(&X509_free)>;
using CrlPtr = std::unique_ptr<X509_CRL, decltype(&X509_CRL_free)>;
using KeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

inline constexpr std::chrono::sys_seconds kVerifyTime =
    std::chrono::sys_days{std::chrono::year{2025} / 6 / 1};
inline constexpr std::string_view kIdentity = "edge.example";

inline KeyPtr make_ec_key() {
    KeyPtr key{EVP_EC_gen("P-256"), EVP_PKEY_free};
    EXPECT_NE(key, nullptr);
    return key;
}

template <auto Encode, typename T>
inline std::string to_der(T* object) {
    const int size = Encode(object, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    auto* out = reinterpret_cast<unsigned char*>(result.data());
    return Encode(object, &out) == size ? result : std::string{};
}

inline std::string encode_pkcs8_der(EVP_PKEY* key) {
    const std::unique_ptr<PKCS8_PRIV_KEY_INFO, decltype(&PKCS8_PRIV_KEY_INFO_free)> info{
        EVP_PKEY2PKCS8(key), PKCS8_PRIV_KEY_INFO_free};
    return info ? to_der<i2d_PKCS8_PRIV_KEY_INFO>(info.get()) : std::string{};
}

inline void add_ext(X509* cert, X509* issuer, int nid, const char* value) {
    X509V3_CTX ctx{};
    X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
    const std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> ext{
        X509V3_EXT_conf_nid(nullptr, &ctx, nid, value), X509_EXTENSION_free};
    ASSERT_TRUE(ext);
    ASSERT_EQ(X509_add_ext(cert, ext.get(), -1), 1);
}

inline CertPtr make_cert(
    EVP_PKEY* key, const char* cn, long serial, X509* issuer, EVP_PKEY* signing_key,
    std::chrono::sys_seconds at = kVerifyTime,
    std::time_t not_before_offset = -86400,
    std::time_t not_after_offset = 86400,
    const char* dns_san = "DNS:edge.example") {
    CertPtr cert{X509_new(), X509_free};
    EXPECT_NE(cert, nullptr);
    EXPECT_EQ(X509_set_version(cert.get(), 2), 1);
    EXPECT_EQ(ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), serial), 1);
    const auto utc = static_cast<std::time_t>(at.time_since_epoch().count());
    EXPECT_NE(ASN1_TIME_set(X509_getm_notBefore(cert.get()), utc + not_before_offset), nullptr);
    EXPECT_NE(ASN1_TIME_set(X509_getm_notAfter(cert.get()), utc + not_after_offset), nullptr);
    EXPECT_EQ(X509_set_pubkey(cert.get(), key), 1);
    EXPECT_EQ(X509_NAME_add_entry_by_txt(
                  X509_get_subject_name(cert.get()), "CN", MBSTRING_ASC,
                  reinterpret_cast<const unsigned char*>(cn), -1, -1, 0),
              1);
    const bool root = issuer == nullptr;
    X509* eff_issuer = root ? cert.get() : issuer;
    EXPECT_EQ(X509_set_issuer_name(cert.get(), X509_get_subject_name(eff_issuer)), 1);
    add_ext(cert.get(), eff_issuer, NID_basic_constraints, root ? "critical,CA:TRUE" : "critical,CA:FALSE");
    add_ext(cert.get(), eff_issuer, NID_key_usage,
            root ? "critical,keyCertSign,cRLSign" : "critical,digitalSignature");
    add_ext(cert.get(), eff_issuer, NID_subject_key_identifier, "hash");
    add_ext(cert.get(), eff_issuer, NID_authority_key_identifier, "keyid:always");
    if (!root && dns_san != nullptr) {
        add_ext(cert.get(), eff_issuer, NID_subject_alt_name, dns_san);
    }
    EXPECT_GT(X509_sign(cert.get(), signing_key, EVP_sha256()), 0);
    return cert;
}

inline std::string make_crl_der(
    X509* issuer, EVP_PKEY* signing_key,
    std::chrono::sys_seconds at = kVerifyTime,
    std::time_t last_update_offset = -3600,
    std::time_t next_update_offset = 86400) {
    CrlPtr crl{X509_CRL_new(), X509_CRL_free};
    EXPECT_NE(crl, nullptr);
    EXPECT_EQ(X509_CRL_set_version(crl.get(), 1), 1);
    EXPECT_EQ(X509_CRL_set_issuer_name(crl.get(), X509_get_subject_name(issuer)), 1);
    const auto utc = static_cast<std::time_t>(at.time_since_epoch().count());
    const std::unique_ptr<ASN1_TIME, decltype(&ASN1_TIME_free)> last_u{
        ASN1_TIME_set(nullptr, utc + last_update_offset), ASN1_TIME_free};
    const std::unique_ptr<ASN1_TIME, decltype(&ASN1_TIME_free)> next_u{
        ASN1_TIME_set(nullptr, utc + next_update_offset), ASN1_TIME_free};
    EXPECT_EQ(X509_CRL_set1_lastUpdate(crl.get(), last_u.get()), 1);
    EXPECT_EQ(X509_CRL_set1_nextUpdate(crl.get(), next_u.get()), 1);
    EXPECT_GT(X509_CRL_sign(crl.get(), signing_key, EVP_sha256()), 0);
    return to_der<i2d_X509_CRL>(crl.get());
}

struct PkiFixture {
    KeyPtr issuer_key{nullptr, EVP_PKEY_free};
    CertPtr issuer_cert{nullptr, X509_free};
    std::string issuer_der;

    KeyPtr remote_ca_key{nullptr, EVP_PKEY_free};
    CertPtr remote_ca_cert{nullptr, X509_free};
    std::string remote_ca_der;
    std::string remote_crl_der;
    std::string expired_crl_der;

    KeyPtr leaf1_key{nullptr, EVP_PKEY_free};
    std::string leaf1_key_der;
    std::string leaf1_der;

    KeyPtr leaf2_key{nullptr, EVP_PKEY_free};
    std::string leaf2_key_der;
    std::string leaf2_der;

    static PkiFixture create() {
        PkiFixture f;
        f.issuer_key = make_ec_key();
        f.issuer_cert = make_cert(f.issuer_key.get(), "Local Issuer CA", 10, nullptr, f.issuer_key.get());
        f.issuer_der = to_der<i2d_X509>(f.issuer_cert.get());

        f.remote_ca_key = make_ec_key();
        f.remote_ca_cert = make_cert(f.remote_ca_key.get(), "Remote Peer CA", 20, nullptr, f.remote_ca_key.get());
        f.remote_ca_der = to_der<i2d_X509>(f.remote_ca_cert.get());
        f.remote_crl_der = make_crl_der(f.remote_ca_cert.get(), f.remote_ca_key.get(), kVerifyTime, -3600, 86400);
        f.expired_crl_der = make_crl_der(f.remote_ca_cert.get(), f.remote_ca_key.get(), kVerifyTime, -7200, -60);

        f.leaf1_key = make_ec_key();
        f.leaf1_key_der = encode_pkcs8_der(f.leaf1_key.get());
        auto l1 = make_cert(f.leaf1_key.get(), "edge-leaf-1", 101, f.issuer_cert.get(), f.issuer_key.get());
        f.leaf1_der = to_der<i2d_X509>(l1.get());

        f.leaf2_key = make_ec_key();
        f.leaf2_key_der = encode_pkcs8_der(f.leaf2_key.get());
        auto l2 = make_cert(f.leaf2_key.get(), "edge-leaf-2", 102, f.issuer_cert.get(), f.issuer_key.get());
        f.leaf2_der = to_der<i2d_X509>(l2.get());
        return f;
    }
};

}  // namespace sbk::edge::vpn_test
