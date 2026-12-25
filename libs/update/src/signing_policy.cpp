#include <sbk_edge/update/signing_policy.hpp>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <memory>
#include <set>
#include <string>

namespace sbk::edge::update {
namespace {

template <auto Free>
struct OpenSslDeleter {
    template <typename T>
    void operator()(T* ptr) const noexcept {
        Free(ptr);
    }
};

template <typename T, auto Free>
using OpenSslPtr = std::unique_ptr<T, OpenSslDeleter<Free>>;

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

bool valid_key_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64) {
        return false;
    }
    const auto first = id.front();
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) {
        return false;
    }
    return std::all_of(id.begin(), id.end(), [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
               ch == '.' || ch == '_' || ch == '-';
    });
}

bool looks_like_private_key(std::string_view bytes) noexcept {
    if (bytes.find("PRIVATE KEY") != std::string_view::npos) {
        return true;
    }
    if (bytes.empty() || bytes.size() > 32U * 1024U) {
        return false;
    }
    const auto* start = reinterpret_cast<const unsigned char*>(bytes.data());
    const auto* cur = start;
    const OpenSslPtr<PKCS8_PRIV_KEY_INFO, PKCS8_PRIV_KEY_INFO_free> p8{
        d2i_PKCS8_PRIV_KEY_INFO(nullptr, &cur, static_cast<long>(bytes.size()))};
    if (p8 && cur == start + bytes.size()) {
        return true;
    }
    cur = start;
    const OpenSslPtr<X509_SIG, X509_SIG_free> enc{
        d2i_X509_SIG(nullptr, &cur, static_cast<long>(bytes.size()))};
    return enc && cur == start + bytes.size();
}

const EVP_MD* md_for(SignatureAlgorithm algo) noexcept {
    switch (algo) {
        case SignatureAlgorithm::ecdsa_p256_sha256:
        case SignatureAlgorithm::rsa_pss_sha256:
            return EVP_sha256();
        case SignatureAlgorithm::ecdsa_p384_sha384:
        case SignatureAlgorithm::rsa_pss_sha384:
            return EVP_sha384();
        case SignatureAlgorithm::rsa_pss_sha512:
            return EVP_sha512();
    }
    return nullptr;
}

bool key_matches_algorithm(EVP_PKEY* pkey, SignatureAlgorithm algo) noexcept {
    if (!pkey) {
        return false;
    }
    switch (algo) {
        case SignatureAlgorithm::ecdsa_p256_sha256:
        case SignatureAlgorithm::ecdsa_p384_sha384: {
            if (EVP_PKEY_is_a(pkey, "EC") != 1) {
                return false;
            }
            std::array<char, 32> group{};
            std::size_t len = 0;
            if (EVP_PKEY_get_group_name(pkey, group.data(), group.size(), &len) != 1 || len >= group.size()) {
                return false;
            }
            const std::string_view name{group.data(), len};
            if (algo == SignatureAlgorithm::ecdsa_p256_sha256) {
                return name == "prime256v1" || name == "secp256r1" || name == "P-256";
            }
            return name == "secp384r1" || name == "P-384";
        }
        case SignatureAlgorithm::rsa_pss_sha256:
        case SignatureAlgorithm::rsa_pss_sha384:
        case SignatureAlgorithm::rsa_pss_sha512: {
            if (EVP_PKEY_is_a(pkey, "RSA") != 1 && EVP_PKEY_is_a(pkey, "RSA-PSS") != 1) {
                return false;
            }
            const int bits = EVP_PKEY_get_bits(pkey);
            return bits >= 2048 && bits <= 8192;
        }
    }
    return false;
}

bool is_rsa_pss(SignatureAlgorithm algo) noexcept {
    return algo == SignatureAlgorithm::rsa_pss_sha256 ||
           algo == SignatureAlgorithm::rsa_pss_sha384 ||
           algo == SignatureAlgorithm::rsa_pss_sha512;
}

}  // namespace

std::optional<Digest> compute_spki_sha256(std::string_view spki_der) {
    if (spki_der.empty() || spki_der.size() > signing_public_key_max_bytes) {
        return std::nullopt;
    }
    Digest out{};
    unsigned int size = 0;
    if (EVP_Digest(spki_der.data(), spki_der.size(), out.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != out.size()) {
        return std::nullopt;
    }
    return out;
}

SigningVerifyResult verify_release_signature(
    std::string_view manifest_bytes,
    const ReleaseSignatureEnvelope& envelope,
    const SigningKeyring& keyring,
    std::optional<std::int64_t> trusted_utc_seconds) {
    SigningVerifyResult result{};
    const ScopedOpenSslErrors ssl_guard;

    if (!trusted_utc_seconds || *trusted_utc_seconds <= 0) {
        result.error = SigningVerifyError::untrusted_time;
        return result;
    }
    if (keyring.keys.empty() || keyring.keys.size() > signing_keyring_max_keys ||
        keyring.revoked_key_ids.size() > signing_keyring_max_revocations ||
        keyring.revoked_spki_digests.size() > signing_keyring_max_revocations) {
        result.error = SigningVerifyError::invalid_keyring;
        return result;
    }

    // Validate the whole keyring up front (no duplicate IDs, zero private keys on gateway).
    std::set<std::string_view> seen_ids;
    for (const auto& k : keyring.keys) {
        if (looks_like_private_key(k.public_key_spki_der)) {
            result.error = SigningVerifyError::private_key_material_forbidden;
            return result;
        }
        if (!valid_key_id(k.key_id) || !seen_ids.insert(k.key_id).second ||
            k.public_key_spki_der.empty() || k.public_key_spki_der.size() > signing_public_key_max_bytes ||
            k.not_before_utc <= 0 || k.not_after_utc <= k.not_before_utc) {
            result.error = SigningVerifyError::invalid_keyring;
            return result;
        }
    }

    if (manifest_bytes.empty() || manifest_bytes.size() > release_manifest_max_bytes ||
        !valid_key_id(envelope.key_id) || envelope.signature.empty() ||
        envelope.signature.size() > signing_signature_max_bytes) {
        result.error = SigningVerifyError::invalid_envelope;
        return result;
    }

    // Strict channel isolation: declared channel must match device channel before key lookup.
    if (envelope.declared_channel != keyring.device_channel) {
        result.error = SigningVerifyError::channel_mismatch;
        return result;
    }

    // Check key_id revocation list before matching.
    if (std::find(keyring.revoked_key_ids.begin(), keyring.revoked_key_ids.end(),
                  envelope.key_id) != keyring.revoked_key_ids.end()) {
        result.error = SigningVerifyError::key_revoked;
        return result;
    }

    const TrustedSigningKey* matched = nullptr;
    for (const auto& k : keyring.keys) {
        if (k.key_id == envelope.key_id) {
            matched = &k;
            break;
        }
    }
    if (!matched) {
        result.error = SigningVerifyError::unknown_key;
        return result;
    }

    // Strict channel isolation on the trusted key itself (e.g. production rejects dev/lab keys).
    if (matched->channel != keyring.device_channel) {
        result.error = SigningVerifyError::channel_mismatch;
        return result;
    }

    const auto computed_digest = compute_spki_sha256(matched->public_key_spki_der);
    if (!computed_digest || *computed_digest != matched->spki_sha256) {
        result.error = SigningVerifyError::spki_digest_mismatch;
        return result;
    }

    if (matched->state == SigningKeyState::revoked ||
        std::find(keyring.revoked_spki_digests.begin(), keyring.revoked_spki_digests.end(),
                  *computed_digest) != keyring.revoked_spki_digests.end()) {
        result.error = SigningVerifyError::key_revoked;
        return result;
    }
    if (matched->state == SigningKeyState::retiring && !keyring.allow_retiring_keys) {
        result.error = SigningVerifyError::key_retiring_disallowed;
        return result;
    }
    if (*trusted_utc_seconds < matched->not_before_utc) {
        result.error = SigningVerifyError::key_not_yet_valid;
        return result;
    }
    if (*trusted_utc_seconds >= matched->not_after_utc) {
        result.error = SigningVerifyError::key_expired;
        return result;
    }

    const auto* start = reinterpret_cast<const unsigned char*>(matched->public_key_spki_der.data());
    const auto* cur = start;
    const OpenSslPtr<EVP_PKEY, EVP_PKEY_free> pkey{
        d2i_PUBKEY(nullptr, &cur, static_cast<long>(matched->public_key_spki_der.size()))};
    if (!pkey || cur != start + matched->public_key_spki_der.size()) {
        result.error = SigningVerifyError::unsupported_key_type;
        return result;
    }
    if (!key_matches_algorithm(pkey.get(), envelope.algorithm)) {
        result.error = SigningVerifyError::unsupported_key_type;
        return result;
    }

    const EVP_MD* md = md_for(envelope.algorithm);
    if (!md) {
        result.error = SigningVerifyError::unsupported_key_type;
        return result;
    }

    const OpenSslPtr<EVP_MD_CTX, EVP_MD_CTX_free> ctx{EVP_MD_CTX_new()};
    if (!ctx) {
        result.error = SigningVerifyError::crypto_error;
        return result;
    }
    EVP_PKEY_CTX* pctx = nullptr;
    if (EVP_DigestVerifyInit(ctx.get(), &pctx, md, nullptr, pkey.get()) != 1) {
        result.error = SigningVerifyError::crypto_error;
        return result;
    }
    if (is_rsa_pss(envelope.algorithm)) {
        if (!pctx ||
            EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) <= 0 ||
            EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) <= 0) {
            result.error = SigningVerifyError::crypto_error;
            return result;
        }
    }
    if (EVP_DigestVerifyUpdate(ctx.get(), release_signing_domain_prefix.data(),
                               release_signing_domain_prefix.size()) != 1 ||
        EVP_DigestVerifyUpdate(ctx.get(), manifest_bytes.data(), manifest_bytes.size()) != 1) {
        result.error = SigningVerifyError::crypto_error;
        return result;
    }
    const int verified = EVP_DigestVerifyFinal(
        ctx.get(), envelope.signature.data(), envelope.signature.size());
    if (verified != 1) {
        result.error = SigningVerifyError::signature_invalid;
        return result;
    }

    result.error = SigningVerifyError::none;
    result.matched_key_id = matched->key_id;
    result.matched_key_state = matched->state;
    result.matched_spki_sha256 = *computed_digest;
    return result;
}

std::vector<std::string> check_version_policy(
    const ReleaseManifest& manifest, const VersionPolicy& policy) {
    std::vector<std::string> violations;

    if (manifest.security_version == 0) {
        violations.emplace_back("security_version_zero");
    }
    if (manifest.security_version < policy.security_floor) {
        violations.emplace_back("security_version_below_floor");
    }
    if (!policy.allow_security_rollback_to_floor &&
        manifest.security_version < policy.current_security_version) {
        violations.emplace_back("security_version_downgrade");
    }
    if (manifest.version < policy.minimum_version) {
        violations.emplace_back("version_below_minimum");
    }
    if (!policy.allow_same_version_reinstall && manifest.version == policy.current_version) {
        violations.emplace_back("same_version_reinstall_disallowed");
    }
    if (!policy.allow_semver_downgrade && manifest.version < policy.current_version) {
        violations.emplace_back("semver_downgrade_disallowed");
    }
    return violations;
}

ReleaseAdmissionReport evaluate_release_admission(
    std::string_view manifest_bytes,
    const ReleaseSignatureEnvelope& envelope,
    const SigningKeyring& keyring,
    std::optional<std::int64_t> trusted_utc_seconds,
    const VersionPolicy& version_policy,
    const ReleaseTarget& target) {
    ReleaseAdmissionReport report{};

    // 1. Fail-closed signature, channel isolation, key rotation & revocation verification first.
    report.signing = verify_release_signature(manifest_bytes, envelope, keyring, trusted_utc_seconds);
    if (!report.signing.ok()) {
        report.status = ReleaseAdmissionStatus::rejected_signature;
        return report;
    }

    // 2. Parse & validate release manifest structure.
    auto parsed = parse_release_manifest(manifest_bytes);
    report.parse_error = parsed.error;
    if (!parsed.document || parsed.error != ReleaseParseError::none) {
        report.status = ReleaseAdmissionStatus::rejected_manifest;
        return report;
    }
    report.document = std::move(parsed.document);

    // 3. Enforce version and anti-downgrade policy.
    report.version_violations = check_version_policy(report.document->manifest(), version_policy);
    if (!report.version_violations.empty()) {
        report.status = ReleaseAdmissionStatus::rejected_version_policy;
        return report;
    }

    // 4. Assess full platform/board/ABI/layout/hardware_schema/data_owner compatibility.
    report.compatibility = assess_release(*report.document, target);
    if (report.compatibility.decision == CompatibilityDecision::compatible) {
        report.status = ReleaseAdmissionStatus::admitted;
    } else if (report.compatibility.decision == CompatibilityDecision::needs_migration) {
        report.status = ReleaseAdmissionStatus::admitted_with_migration;
    } else {
        report.status = ReleaseAdmissionStatus::rejected_compatibility;
    }
    return report;
}

}  // namespace sbk::edge::update
