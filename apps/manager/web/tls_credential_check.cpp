#include <sbk_edge/manager/web/tls_credential_check.hpp>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <memory>

namespace sbk::edge::manager::web {
namespace {

struct BioFree { void operator()(BIO* p) const noexcept { BIO_free_all(p); } };
struct X509Free { void operator()(X509* p) const noexcept { X509_free(p); } };
struct PkeyFree { void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); } };
using BioPtr = std::unique_ptr<BIO, BioFree>;
using X509Ptr = std::unique_ptr<X509, X509Free>;
using PkeyPtr = std::unique_ptr<EVP_PKEY, PkeyFree>;

constexpr std::size_t kMaxSubjectChars = 512;
constexpr std::uint32_t kMinRsaBits = 2048;
constexpr std::uint32_t kMinEcBits = 256;

// Khóa mã hóa bằng passphrase không bao giờ được hỏi từ terminal: coi như không đọc được.
int no_passphrase(char*, int, int, void*) { return 0; }

bool asn1_to_epoch(const ASN1_TIME* value, std::int64_t& out) {
    std::tm tm{};
    if (value == nullptr || ASN1_TIME_to_tm(value, &tm) != 1) return false;
    out = static_cast<std::int64_t>(timegm(&tm));
    return true;
}

std::string hex_lower(const unsigned char* data, std::size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out(size * 2U, '0');
    for (std::size_t i = 0; i < size; ++i) {
        out[2U * i] = digits[data[i] >> 4U];
        out[2U * i + 1U] = digits[data[i] & 0x0FU];
    }
    return out;
}

std::string subject_of(const X509* cert) {
    BioPtr bio(BIO_new(BIO_s_mem()));
    if (!bio) return {};
    if (X509_NAME_print_ex(bio.get(), X509_get_subject_name(cert), 0, XN_FLAG_RFC2253) < 0) return {};
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio.get(), &data);
    if (size <= 0 || data == nullptr) return {};
    std::string subject(data, std::min<std::size_t>(static_cast<std::size_t>(size), kMaxSubjectChars));
    // Chỉ giữ ký tự in được: subject đi vào log/UI.
    std::replace_if(subject.begin(), subject.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20U || u == 0x7FU;
    }, '?');
    return subject;
}

bool key_strong_enough(const EVP_PKEY* key, std::uint32_t& bits) {
    const int raw_bits = EVP_PKEY_get_bits(key);
    bits = raw_bits > 0 ? static_cast<std::uint32_t>(raw_bits) : 0U;
    switch (EVP_PKEY_get_base_id(key)) {
        case EVP_PKEY_RSA:
        case EVP_PKEY_RSA_PSS: return bits >= kMinRsaBits;
        case EVP_PKEY_EC: return bits >= kMinEcBits;
        case EVP_PKEY_ED25519:
        case EVP_PKEY_ED448: return bits > 0;
        default: return false;  // DSA/DH/loại lạ: không chấp nhận
    }
}

TlsCredentialReport fail(TlsCredentialReport report, const char* reason) {
    report.valid = false;
    report.reason = reason;
    ERR_clear_error();
    return report;
}

}  // namespace

TlsCredentialReport validate_tls_keypair_pem(std::string_view cert_pem, std::string_view key_pem,
                                             std::chrono::system_clock::time_point now_utc) {
    TlsCredentialReport report;
    ERR_clear_error();
    if (cert_pem.empty() || key_pem.empty() || cert_pem.size() > kMaxTlsPemBytes ||
        key_pem.size() > kMaxTlsPemBytes) {
        return fail(std::move(report), "pem_too_large");
    }

    BioPtr cert_bio(BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size())));
    X509Ptr cert(cert_bio ? PEM_read_bio_X509(cert_bio.get(), nullptr, no_passphrase, nullptr) : nullptr);
    if (!cert) return fail(std::move(report), "cert_parse_failed");

    BioPtr key_bio(BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size())));
    PkeyPtr key(key_bio ? PEM_read_bio_PrivateKey(key_bio.get(), nullptr, no_passphrase, nullptr) : nullptr);
    if (!key) {
        report.subject = subject_of(cert.get());
        return fail(std::move(report), "key_parse_failed");
    }

    report.subject = subject_of(cert.get());
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_size = 0;
    if (X509_digest(cert.get(), EVP_sha256(), digest.data(), &digest_size) != 1 || digest_size != 32U) {
        return fail(std::move(report), "cert_parse_failed");
    }
    report.sha256_fingerprint_hex = hex_lower(digest.data(), digest_size);

    if (!asn1_to_epoch(X509_get0_notBefore(cert.get()), report.not_before_epoch) ||
        !asn1_to_epoch(X509_get0_notAfter(cert.get()), report.not_after_epoch)) {
        return fail(std::move(report), "cert_parse_failed");  // thời gian cert không hợp lệ: fail-closed
    }

    if (X509_check_private_key(cert.get(), key.get()) != 1) {
        return fail(std::move(report), "keypair_mismatch");
    }
    if (!key_strong_enough(key.get(), report.key_bits)) return fail(std::move(report), "weak_key");

    std::time_t now = std::chrono::system_clock::to_time_t(now_utc);  // X509_cmp_time nhận con trỏ không const
    const int before = X509_cmp_time(X509_get0_notBefore(cert.get()), &now);
    const int after = X509_cmp_time(X509_get0_notAfter(cert.get()), &now);
    if (before == 0 || after == 0) return fail(std::move(report), "cert_parse_failed");
    if (before > 0) return fail(std::move(report), "cert_not_yet_valid");
    if (after < 0) return fail(std::move(report), "cert_expired");

    report.valid = true;
    report.reason = "ok";
    ERR_clear_error();
    return report;
}

}  // namespace sbk::edge::manager::web
