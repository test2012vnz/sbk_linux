#include <sbk_edge/vpn/credential_validation.hpp>

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <ctime>
#include <memory>
#include <utility>

namespace sbk::edge::vpn {
namespace {

using Error = CredentialValidationError;
template <auto Free>
struct OpenSslDeleter {
    template <typename T>
    void operator()(T* object) const { Free(object); }
};

template <typename T, auto Free>
using OpenSslPtr = std::unique_ptr<T, OpenSslDeleter<Free>>;

constexpr auto free_x509_stack = [](STACK_OF(X509)* stack) { sk_X509_free(stack); };

constexpr std::size_t max_identity_bytes = 253;
constexpr std::chrono::sys_seconds latest_x509_utc{
    std::chrono::sys_days{std::chrono::year{9999}/12/31} + std::chrono::seconds{86399}};
constexpr std::string_view pem_prefix = "-----BEGIN ";
constexpr std::string_view pem_end_line_prefix = "\n-----END ";
constexpr std::string_view certificate_begin = "-----BEGIN CERTIFICATE-----";
constexpr std::string_view crl_begin = "-----BEGIN X509 CRL-----";
constexpr std::string_view private_key_begin = "-----BEGIN PRIVATE KEY-----";
constexpr std::string_view encrypted_key_begin = "-----BEGIN ENCRYPTED PRIVATE KEY-----";

class ScopedOpenSslErrors {
public:
    ScopedOpenSslErrors() : marked_(ERR_set_mark() == 1) {}
    ~ScopedOpenSslErrors() {
        if (marked_) {
            ERR_pop_to_mark();
        } else {
            ERR_clear_error();
        }
    }

    ScopedOpenSslErrors(const ScopedOpenSslErrors&) = delete;
    ScopedOpenSslErrors& operator=(const ScopedOpenSslErrors&) = delete;

private:
    bool marked_;
};

struct DecodedPem {
    std::string_view bytes;
    unsigned char* allocation{};

    DecodedPem() = default;
    ~DecodedPem() { OPENSSL_secure_clear_free(allocation, bytes.size()); }
    DecodedPem(const DecodedPem&) = delete;
    DecodedPem& operator=(const DecodedPem&) = delete;
};

bool lower_letter(char ch) {
    return ch >= 'a' && ch <= 'z';
}

bool digit_or_lower(char ch) {
    return (ch >= '0' && ch <= '9') || lower_letter(ch);
}

bool valid_dns_identity(std::string_view identity) {
    if (identity.size() < 3 || identity.size() > max_identity_bytes) {
        return false;
    }
    bool has_dot = false;
    for (;;) {
        const auto dot = identity.find('.');
        const auto label = identity.substr(0, dot);
        if (label.empty() || label.size() > 63 || !digit_or_lower(label.front()) ||
            !digit_or_lower(label.back()) ||
            !std::all_of(label.begin(), label.end(), [](char ch) {
                return digit_or_lower(ch) || ch == '-';
            })) {
            return false;
        }
        if (dot == std::string_view::npos) {
            return has_dot && lower_letter(label.front());
        }
        has_dot = true;
        identity.remove_prefix(dot + 1);
    }
}

std::optional<Error> check_input(const CredentialMaterialView& material,
                                  const CredentialValidationPolicy& policy) {
    if (material.leaf_certificate.size() > CredentialLimits::certificate_bytes ||
        material.private_key.size() > CredentialLimits::private_key_bytes ||
        material.intermediates.size() > CredentialLimits::ca_count_per_group ||
        policy.issuer_trust_anchors.size() > CredentialLimits::ca_count_per_group ||
        policy.local_identity.size() > max_identity_bytes) {
        return Error::input_limit;
    }
    if (material.leaf_certificate.empty() || material.private_key.empty()) {
        return Error::missing_material;
    }
    if (policy.issuer_trust_anchors.empty()) {
        return Error::missing_trust_anchors;
    }
    std::size_t bytes = material.leaf_certificate.size() + material.private_key.size() +
                        policy.local_identity.size();
    for (const auto group : {material.intermediates, policy.issuer_trust_anchors}) {
        for (const auto cert : group) {
            if (cert.size() > CredentialLimits::certificate_bytes) {
                return Error::input_limit;
            }
            if (cert.empty()) {
                return Error::malformed_certificate;
            }
            bytes += cert.size();
        }
    }
    if (bytes > CredentialLimits::total_bytes) {
        return Error::input_limit;
    }
    if (!valid_dns_identity(policy.local_identity)) {
        return Error::invalid_identity;
    }
    if (!policy.trusted_utc || *policy.trusted_utc < std::chrono::sys_seconds{} ||
        *policy.trusted_utc > latest_x509_utc ||
        !std::in_range<std::time_t>(policy.trusted_utc->time_since_epoch().count())) {
        return Error::untrusted_time;
    }
    return std::nullopt;
}

std::string_view pem_begin_line(std::string_view input) {
    if (const auto newline = input.find('\n'); newline != std::string_view::npos) {
        auto line = input.substr(0, newline);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        return line;
    }
    return {};
}

std::optional<Error> decode_pem(std::string_view input, DecodedPem& output, Error malformed) {
    const auto footer = input.find(pem_end_line_prefix);
    if (footer == std::string_view::npos) {
        return malformed;
    }
    const auto end_label = input.substr(footer + pem_end_line_prefix.size());
    const auto begin_label = pem_begin_line(input).substr(pem_prefix.size());
    if (!end_label.starts_with(begin_label)) {
        return malformed;
    }
    const auto suffix = end_label.substr(begin_label.size());
    if ((!suffix.empty() && !suffix.starts_with('\n') && !suffix.starts_with("\r\n")) ||
        suffix.find_first_not_of(" \t\r\n") != std::string_view::npos) {
        return Error::trailing_data;
    }
    const OpenSslPtr<BIO, BIO_free> bio{
        BIO_new_mem_buf(input.data(), static_cast<int>(input.size()))};
    if (!bio) {
        return Error::internal_error;
    }
    char* name = nullptr;
    char* header = nullptr;
    unsigned char* data = nullptr;
    long size = 0;
    if (PEM_read_bio_ex(bio.get(), &name, &header, &data, &size,
                        PEM_FLAG_SECURE | PEM_FLAG_ONLY_B64) != 1) {
        return malformed;
    }
    OPENSSL_secure_free(name);
    const bool has_header = header != nullptr && *header != '\0';
    OPENSSL_secure_free(header);
    output.allocation = data;
    output.bytes = {reinterpret_cast<const char*>(data), static_cast<std::size_t>(size)};
    if (has_header || output.bytes.empty()) {
        return malformed;
    }

    return std::nullopt;
}

template <typename T, auto Free, auto DerDecode>
std::optional<Error> decode_der(std::string_view input, OpenSslPtr<T, Free>& object, Error malformed) {
    const auto* start = reinterpret_cast<const unsigned char*>(input.data());
    const auto* current = start;
    object.reset(DerDecode(nullptr, &current, static_cast<long>(input.size())));
    if (!object) {
        return malformed;
    }
    if (current != start + input.size()) {
        return Error::trailing_data;
    }
    return std::nullopt;
}

using Certificate = OpenSslPtr<X509, X509_free>;
using Crl = OpenSslPtr<X509_CRL, X509_CRL_free>;
using PrivateKey = OpenSslPtr<EVP_PKEY, EVP_PKEY_free>;

std::optional<Error> decode_crl(std::string_view input, Crl& crl) {
    DecodedPem pem;
    if (input.starts_with(pem_prefix)) {
        if (pem_begin_line(input) != crl_begin) {
            return Error::malformed_certificate;
        }
        if (const auto error = decode_pem(input, pem, Error::malformed_certificate)) {
            return error;
        }
        input = pem.bytes;
    }
    return decode_der<X509_CRL, X509_CRL_free, d2i_X509_CRL>(
        input, crl, Error::malformed_certificate);
}

std::optional<Error> check_asn1_validity(
    const ASN1_TIME* not_before, const ASN1_TIME* not_after,
    std::chrono::sys_seconds trusted_utc, std::chrono::sys_seconds& valid_until_out) {
    if (!not_before || !not_after) {
        return Error::malformed_certificate;
    }
    const auto utc_seconds = static_cast<std::time_t>(trusted_utc.time_since_epoch().count());
    const OpenSslPtr<ASN1_TIME, ASN1_TIME_free> at{ASN1_TIME_set(nullptr, utc_seconds)};
    if (!at) {
        return Error::internal_error;
    }
    int days = 0;
    int seconds = 0;
    if (ASN1_TIME_diff(&days, &seconds, not_before, at.get()) != 1) {
        return Error::malformed_certificate;
    }
    if (days < 0 || seconds < 0) {
        return Error::certificate_not_yet_valid;
    }
    days = 0;
    seconds = 0;
    if (ASN1_TIME_diff(&days, &seconds, at.get(), not_after) != 1) {
        return Error::malformed_certificate;
    }
    if (days < 0 || seconds < 0 || (days == 0 && seconds == 0)) {
        return Error::certificate_expired;
    }
    valid_until_out = trusted_utc + std::chrono::days{days} + std::chrono::seconds{seconds};
    return std::nullopt;
}

std::optional<Error> decode_certificate(std::string_view input, Certificate& certificate) {
    DecodedPem pem;
    if (input.starts_with(pem_prefix)) {
        if (pem_begin_line(input) != certificate_begin) {
            return Error::malformed_certificate;
        }
        if (const auto error = decode_pem(input, pem, Error::malformed_certificate)) {
            return error;
        }
        input = pem.bytes;
    }
    return decode_der<X509, X509_free, d2i_X509>(input, certificate, Error::malformed_certificate);
}

std::optional<Error> decode_private_key(std::string_view input, PrivateKey& key) {
    DecodedPem pem;
    bool encrypted_pem = false;
    if (input.starts_with(pem_prefix)) {
        const auto label = pem_begin_line(input);
        encrypted_pem = label == encrypted_key_begin;
        if (!encrypted_pem && label != private_key_begin) {
            return Error::malformed_private_key;
        }
        if (const auto error = decode_pem(input, pem, Error::malformed_private_key)) {
            return error;
        }
        input = pem.bytes;
    }

    OpenSslPtr<PKCS8_PRIV_KEY_INFO, PKCS8_PRIV_KEY_INFO_free> info;
    if (!encrypted_pem) {
        const auto error = decode_der<PKCS8_PRIV_KEY_INFO, PKCS8_PRIV_KEY_INFO_free,
                                      d2i_PKCS8_PRIV_KEY_INFO>(
            input, info, Error::malformed_private_key);
        if (!error) {
            key.reset(EVP_PKCS82PKEY(info.get()));
            if (!key) {
                return Error::malformed_private_key;
            }
            return std::nullopt;
        }
        if (error == Error::trailing_data || pem.allocation) {
            return error;
        }
    }

    OpenSslPtr<X509_SIG, X509_SIG_free> encrypted;
    if (const auto error = decode_der<X509_SIG, X509_SIG_free, d2i_X509_SIG>(
            input, encrypted, Error::malformed_private_key)) {
        return error;
    }
    return Error::encrypted_private_key;
}

bool supported_key(EVP_PKEY* key) {
    if (EVP_PKEY_is_a(key, "RSA") == 1) {
        // Bound the cost of key validation and signature verification on a gateway.
        const int bits = EVP_PKEY_get_bits(key);
        return bits >= 2048 && bits <= 8192;
    }
    if (EVP_PKEY_is_a(key, "EC") != 1) {
        return false;
    }
    std::array<char, 32> group{};
    std::size_t length = 0;
    if (EVP_PKEY_get_group_name(key, group.data(), group.size(), &length) != 1 ||
        length >= group.size()) {
        return false;
    }
    const std::string_view name{group.data(), length};
    return name == "prime256v1" || name == "secp256r1" || name == "P-256" ||
           name == "secp384r1" || name == "P-384";
}

bool supported_signature(X509* certificate) {
    switch (X509_get_signature_nid(certificate)) {
        case NID_sha256WithRSAEncryption:
        case NID_sha384WithRSAEncryption:
        case NID_sha512WithRSAEncryption:
        case NID_ecdsa_with_SHA256:
        case NID_ecdsa_with_SHA384:
        case NID_ecdsa_with_SHA512:
            return true;
        case NID_rsassaPss: {
            int digest = NID_undef;
            return X509_get_signature_info(certificate, &digest, nullptr, nullptr, nullptr) == 1 &&
                   (digest == NID_sha256 || digest == NID_sha384 || digest == NID_sha512);
        }
        default:
            return false;
    }
}

std::optional<Error> check_certificate_profile(X509* certificate, bool issuer) {
    EVP_PKEY* key = X509_get0_pubkey(certificate);
    if (!key) {
        return Error::malformed_certificate;
    }
    if (!supported_key(key)) {
        return Error::unsupported_key;
    }
    if (!supported_signature(certificate)) {
        return Error::unsupported_signature;
    }
    const auto flags = X509_get_extension_flags(certificate);
    if ((flags & EXFLAG_INVALID) != 0) {
        return Error::malformed_certificate;
    }
    const auto usage = X509_get_key_usage(certificate);
    if (issuer) {
        if (X509_check_ca(certificate) != 1 || (flags & EXFLAG_KUSAGE) == 0 ||
            (usage & KU_KEY_CERT_SIGN) == 0) {
            return Error::invalid_certificate_usage;
        }
    } else if (X509_check_ca(certificate) != 0 || (flags & EXFLAG_KUSAGE) == 0 ||
               (usage & KU_DIGITAL_SIGNATURE) == 0 || (usage & KU_KEY_CERT_SIGN) != 0) {
        return Error::invalid_certificate_usage;
    }

    // An absent EKU leaves the purpose unrestricted. When present, require IKE.
    if ((flags & EXFLAG_XKUSAGE) != 0) {
        const OpenSslPtr<EXTENDED_KEY_USAGE, EXTENDED_KEY_USAGE_free> eku{
            static_cast<EXTENDED_KEY_USAGE*>(
                X509_get_ext_d2i(certificate, NID_ext_key_usage, nullptr, nullptr))};
        if (!eku) {
            return Error::malformed_certificate;
        }
        for (int i = 0; i < sk_ASN1_OBJECT_num(eku.get()); ++i) {
            if (OBJ_obj2nid(sk_ASN1_OBJECT_value(eku.get(), i)) == NID_ipsec_IKE) {
                return std::nullopt;
            }
        }
        return Error::invalid_certificate_usage;
    }
    return std::nullopt;
}

std::optional<Error> check_identity(X509* certificate, std::string_view expected) {
    int status = 0;
    const OpenSslPtr<GENERAL_NAMES, GENERAL_NAMES_free> names{
        static_cast<GENERAL_NAMES*>(
            X509_get_ext_d2i(certificate, NID_subject_alt_name, &status, nullptr))};
    if (!names) {
        return status == -1 ? Error::identity_mismatch : Error::malformed_certificate;
    }
    for (int i = 0; i < sk_GENERAL_NAME_num(names.get()); ++i) {
        const auto* name = sk_GENERAL_NAME_value(names.get(), i);
        if (name->type != GEN_DNS) {
            continue;
        }
        const auto* dns = name->d.dNSName;
        if (ASN1_STRING_length(dns) == static_cast<int>(expected.size()) &&
            std::string_view{reinterpret_cast<const char*>(ASN1_STRING_get0_data(dns)),
                             expected.size()} == expected) {
            return std::nullopt;
        }
    }
    return Error::identity_mismatch;
}

std::optional<Error> load_issuer(std::string_view bytes, Certificate& certificate) {
    if (const auto error = decode_certificate(bytes, certificate)) {
        return error;
    }
    return check_certificate_profile(certificate.get(), true);
}

Error verification_error(int code) {
    switch (code) {
        case X509_V_ERR_CERT_HAS_EXPIRED:
            return Error::certificate_expired;
        case X509_V_ERR_CERT_NOT_YET_VALID:
            return Error::certificate_not_yet_valid;
        case X509_V_ERR_ERROR_IN_CERT_NOT_BEFORE_FIELD:
        case X509_V_ERR_ERROR_IN_CERT_NOT_AFTER_FIELD:
            return Error::malformed_certificate;
        case X509_V_ERR_OUT_OF_MEM:
        case X509_V_ERR_UNSPECIFIED:
            return Error::internal_error;
        default:
            return Error::untrusted_chain;
    }
}

CredentialValidationResult verify_chain(X509* leaf, const CredentialMaterialView& material,
                                          const CredentialValidationPolicy& policy) {
    const OpenSslPtr<X509_STORE, X509_STORE_free> store{X509_STORE_new()};
    const OpenSslPtr<STACK_OF(X509), free_x509_stack> untrusted{sk_X509_new_null()};
    std::array<Certificate, CredentialLimits::ca_count_per_group> intermediates;
    const OpenSslPtr<X509_STORE_CTX, X509_STORE_CTX_free> context{
        X509_STORE_CTX_new()};
    if (!store || !untrusted || !context) {
        return Error::internal_error;
    }
    for (const auto bytes : policy.issuer_trust_anchors) {
        Certificate anchor;
        if (const auto error = load_issuer(bytes, anchor)) {
            return *error;
        }
        if (X509_STORE_add_cert(store.get(), anchor.get()) != 1) {
            return Error::internal_error;
        }
    }
    for (std::size_t i = 0; i < material.intermediates.size(); ++i) {
        auto& certificate = intermediates[i];
        if (const auto error = load_issuer(material.intermediates[i], certificate)) {
            return *error;
        }
        if (sk_X509_push(untrusted.get(), certificate.get()) <= 0) {
            return Error::internal_error;
        }
    }
    if (X509_STORE_CTX_init(context.get(), store.get(), leaf, untrusted.get()) != 1 ||
        X509_VERIFY_PARAM_set_flags(X509_STORE_CTX_get0_param(context.get()),
                                    X509_V_FLAG_X509_STRICT) != 1) {
        return Error::internal_error;
    }
    X509_VERIFY_PARAM_set_depth(X509_STORE_CTX_get0_param(context.get()),
                                static_cast<int>(CredentialLimits::ca_count_per_group));
    const auto utc_seconds = static_cast<std::time_t>(policy.trusted_utc->time_since_epoch().count());
    X509_STORE_CTX_set_time(context.get(), 0, utc_seconds);
    const int verified = X509_verify_cert(context.get());
    if (verified != 1) {
        return verified < 0 ? Error::internal_error :
                              verification_error(X509_STORE_CTX_get_error(context.get()));
    }

    const OpenSslPtr<ASN1_TIME, ASN1_TIME_free> at{ASN1_TIME_set(nullptr, utc_seconds)};
    const auto* chain = X509_STORE_CTX_get0_chain(context.get());
    if (!at || !chain || sk_X509_num(chain) <= 0) {
        return Error::internal_error;
    }
    auto valid_until = latest_x509_utc;
    for (int i = 0; i < sk_X509_num(chain); ++i) {
        int days = 0;
        int seconds = 0;
        if (ASN1_TIME_diff(&days, &seconds, at.get(),
                           X509_get0_notAfter(sk_X509_value(chain, i))) != 1) {
            return Error::malformed_certificate;
        }
        valid_until = std::min(valid_until, *policy.trusted_utc + std::chrono::days{days} +
                                              std::chrono::seconds{seconds});
    }
    ValidatedCredential credential{{}, valid_until};
    unsigned int size = 0;
    if (X509_digest(leaf, EVP_sha256(), credential.leaf_sha256.data(), &size) != 1 ||
        size != credential.leaf_sha256.size()) {
        return Error::internal_error;
    }
    return credential;
}

}  // namespace

CredentialValidationResult validate_credential(const CredentialMaterialView& material,
                                                 const CredentialValidationPolicy& policy) {
    if (const auto error = check_input(material, policy)) {
        return *error;
    }
    const ScopedOpenSslErrors errors;
    Certificate leaf;
    if (const auto error = decode_certificate(material.leaf_certificate, leaf)) {
        return *error;
    }
    if (const auto error = check_certificate_profile(leaf.get(), false)) {
        return *error;
    }
    if (const auto error = check_identity(leaf.get(), policy.local_identity)) {
        return *error;
    }

    PrivateKey key;
    if (const auto error = decode_private_key(material.private_key, key)) {
        return *error;
    }
    if (!supported_key(key.get())) {
        return Error::unsupported_key;
    }
    if (EVP_PKEY_eq(X509_get0_pubkey(leaf.get()), key.get()) != 1) {
        return Error::key_mismatch;
    }
    auto result = verify_chain(leaf.get(), material, policy);
    if (std::holds_alternative<Error>(result)) {
        return result;
    }
    const OpenSslPtr<EVP_PKEY_CTX, EVP_PKEY_CTX_free> key_context{
        EVP_PKEY_CTX_new_from_pkey(nullptr, key.get(), nullptr)};
    if (!key_context) {
        return Error::internal_error;
    }
    if (EVP_PKEY_pairwise_check(key_context.get()) != 1) {
        return Error::malformed_private_key;
    }
    return result;
}

RemoteTrustValidationResult validate_remote_trust(
    const RemoteTrustMaterialView& trust, std::optional<std::chrono::sys_seconds> trusted_utc) {
    if (trust.remote_cas.size() > CredentialLimits::ca_count_per_group ||
        trust.remote_crls.size() > CredentialLimits::ca_count_per_group) {
        return Error::input_limit;
    }
    if (trust.remote_cas.empty() || (trust.require_crl && trust.remote_crls.empty())) {
        return Error::missing_trust_anchors;
    }
    if (!trusted_utc || *trusted_utc < std::chrono::sys_seconds{} ||
        *trusted_utc > latest_x509_utc ||
        !std::in_range<std::time_t>(trusted_utc->time_since_epoch().count())) {
        return Error::untrusted_time;
    }

    std::size_t total = 0;
    for (const auto group : {trust.remote_cas, trust.remote_crls}) {
        for (const auto item : group) {
            if (item.size() > CredentialLimits::certificate_bytes) {
                return Error::input_limit;
            }
            if (item.empty()) {
                return Error::malformed_certificate;
            }
            total += item.size();
        }
    }
    if (total > CredentialLimits::total_bytes) {
        return Error::input_limit;
    }

    const ScopedOpenSslErrors errors;
    ValidatedRemoteTrust validated{};
    validated.valid_until_utc = latest_x509_utc;
    std::array<Certificate, CredentialLimits::ca_count_per_group> cas;

    for (std::size_t i = 0; i < trust.remote_cas.size(); ++i) {
        if (const auto error = load_issuer(trust.remote_cas[i], cas[i])) {
            return *error;
        }
        std::chrono::sys_seconds ca_until{};
        if (const auto error = check_asn1_validity(
                X509_get0_notBefore(cas[i].get()), X509_get0_notAfter(cas[i].get()),
                *trusted_utc, ca_until)) {
            return *error;
        }
        validated.valid_until_utc = std::min(validated.valid_until_utc, ca_until);
        unsigned int size = 0;
        if (X509_digest(cas[i].get(), EVP_sha256(), validated.ca_sha256[i].data(), &size) != 1 ||
            size != validated.ca_sha256[i].size()) {
            return Error::internal_error;
        }
        ++validated.ca_count;
    }

    for (std::size_t i = 0; i < trust.remote_crls.size(); ++i) {
        Crl crl;
        if (const auto error = decode_crl(trust.remote_crls[i], crl)) {
            return *error;
        }
        std::chrono::sys_seconds crl_until{};
        if (const auto error = check_asn1_validity(
                X509_CRL_get0_lastUpdate(crl.get()), X509_CRL_get0_nextUpdate(crl.get()),
                *trusted_utc, crl_until)) {
            return *error;
        }
        bool signed_by_ca = false;
        for (std::size_t c = 0; c < validated.ca_count; ++c) {
            EVP_PKEY* ca_key = X509_get0_pubkey(cas[c].get());
            if (ca_key && X509_CRL_verify(crl.get(), ca_key) == 1) {
                signed_by_ca = true;
                break;
            }
        }
        if (!signed_by_ca) {
            return Error::untrusted_chain;
        }
        validated.valid_until_utc = std::min(validated.valid_until_utc, crl_until);
        unsigned int size = 0;
        if (X509_CRL_digest(crl.get(), EVP_sha256(), validated.crl_sha256[i].data(), &size) != 1 ||
            size != validated.crl_sha256[i].size()) {
            return Error::internal_error;
        }
        ++validated.crl_count;
    }
    return validated;
}

std::optional<std::string> normalize_certificate_der(std::string_view input) {
    if (input.empty() || input.size() > CredentialLimits::certificate_bytes) {
        return std::nullopt;
    }
    const ScopedOpenSslErrors errors;
    Certificate cert;
    if (decode_certificate(input, cert)) {
        return std::nullopt;
    }
    const int len = i2d_X509(cert.get(), nullptr);
    if (len <= 0 || static_cast<std::size_t>(len) > CredentialLimits::certificate_bytes) {
        return std::nullopt;
    }
    std::string der(static_cast<std::size_t>(len), '\0');
    auto* ptr = reinterpret_cast<unsigned char*>(der.data());
    if (i2d_X509(cert.get(), &ptr) != len) {
        return std::nullopt;
    }
    return der;
}

std::optional<std::string> normalize_crl_der(std::string_view input) {
    if (input.empty() || input.size() > CredentialLimits::certificate_bytes) {
        return std::nullopt;
    }
    const ScopedOpenSslErrors errors;
    Crl crl;
    if (decode_crl(input, crl)) {
        return std::nullopt;
    }
    const int len = i2d_X509_CRL(crl.get(), nullptr);
    if (len <= 0 || static_cast<std::size_t>(len) > CredentialLimits::certificate_bytes) {
        return std::nullopt;
    }
    std::string der(static_cast<std::size_t>(len), '\0');
    auto* ptr = reinterpret_cast<unsigned char*>(der.data());
    if (i2d_X509_CRL(crl.get(), &ptr) != len) {
        return std::nullopt;
    }
    return der;
}

bool normalize_private_key_der(
    std::string_view input, std::span<char> output, std::size_t& written) noexcept {
    written = 0;
    if (input.empty() || input.size() > CredentialLimits::private_key_bytes) {
        return false;
    }
    const ScopedOpenSslErrors errors;
    DecodedPem pem;
    if (input.starts_with(pem_prefix)) {
        if (pem_begin_line(input) != private_key_begin) {
            return false;
        }
        if (decode_pem(input, pem, Error::malformed_private_key)) {
            return false;
        }
        input = pem.bytes;
    }
    OpenSslPtr<PKCS8_PRIV_KEY_INFO, PKCS8_PRIV_KEY_INFO_free> info;
    if (decode_der<PKCS8_PRIV_KEY_INFO, PKCS8_PRIV_KEY_INFO_free, d2i_PKCS8_PRIV_KEY_INFO>(
            input, info, Error::malformed_private_key)) {
        return false;
    }
    if (input.size() > output.size()) {
        return false;
    }
    std::copy(input.begin(), input.end(), output.begin());
    written = input.size();
    return true;
}

}  // namespace sbk::edge::vpn
