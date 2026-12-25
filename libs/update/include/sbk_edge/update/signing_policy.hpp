#pragma once

#include <sbk_edge/update/release_manifest.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::update {

inline constexpr std::size_t signing_public_key_max_bytes = 4U * 1024U;
inline constexpr std::size_t signing_signature_max_bytes = 1024U;
inline constexpr std::size_t signing_keyring_max_keys = 32U;
inline constexpr std::size_t signing_keyring_max_revocations = 64U;
inline constexpr std::string_view release_signing_domain_prefix = "sbk-edge-release-manifest-v1\n";

enum class SigningChannel {
    dev,
    lab,
    release,
};

[[nodiscard]] constexpr std::string_view to_string(SigningChannel channel) noexcept {
    switch (channel) {
        case SigningChannel::dev: return "dev";
        case SigningChannel::lab: return "lab";
        case SigningChannel::release: return "release";
    }
    return "unknown";
}

enum class SigningKeyState {
    active,
    overlap,
    retiring,
    revoked,
};

[[nodiscard]] constexpr std::string_view to_string(SigningKeyState state) noexcept {
    switch (state) {
        case SigningKeyState::active: return "active";
        case SigningKeyState::overlap: return "overlap";
        case SigningKeyState::retiring: return "retiring";
        case SigningKeyState::revoked: return "revoked";
    }
    return "unknown";
}

enum class SignatureAlgorithm {
    ecdsa_p256_sha256,
    ecdsa_p384_sha384,
    rsa_pss_sha256,
    rsa_pss_sha384,
    rsa_pss_sha512,
};

[[nodiscard]] constexpr std::string_view to_string(SignatureAlgorithm algo) noexcept {
    switch (algo) {
        case SignatureAlgorithm::ecdsa_p256_sha256: return "ecdsa_p256_sha256";
        case SignatureAlgorithm::ecdsa_p384_sha384: return "ecdsa_p384_sha384";
        case SignatureAlgorithm::rsa_pss_sha256: return "rsa_pss_sha256";
        case SignatureAlgorithm::rsa_pss_sha384: return "rsa_pss_sha384";
        case SignatureAlgorithm::rsa_pss_sha512: return "rsa_pss_sha512";
    }
    return "unknown";
}

// Public-only trusted verification key. Private release keys must never exist on a gateway.
struct TrustedSigningKey {
    std::string key_id;
    SigningChannel channel{SigningChannel::release};
    SigningKeyState state{SigningKeyState::active};
    std::string public_key_spki_der;
    Digest spki_sha256{};
    std::int64_t not_before_utc{};
    std::int64_t not_after_utc{};
};

struct SigningKeyring {
    SigningChannel device_channel{SigningChannel::release};
    std::vector<TrustedSigningKey> keys;
    std::vector<std::string> revoked_key_ids;
    std::vector<Digest> revoked_spki_digests;
    bool allow_retiring_keys{true};
};

struct ReleaseSignatureEnvelope {
    std::string key_id;
    SigningChannel declared_channel{SigningChannel::release};
    SignatureAlgorithm algorithm{SignatureAlgorithm::ecdsa_p256_sha256};
    std::vector<std::uint8_t> signature;
};

struct VersionPolicy {
    ReleaseVersion current_version{};
    ReleaseVersion minimum_version{};
    std::uint32_t current_security_version{};
    std::uint32_t security_floor{};
    bool allow_same_version_reinstall{false};
    bool allow_semver_downgrade{false};
    bool allow_security_rollback_to_floor{false};
};

enum class SigningVerifyError {
    none,
    untrusted_time,
    invalid_keyring,
    private_key_material_forbidden,
    invalid_envelope,
    unknown_key,
    channel_mismatch,
    key_revoked,
    key_not_yet_valid,
    key_expired,
    key_retiring_disallowed,
    spki_digest_mismatch,
    unsupported_key_type,
    signature_invalid,
    crypto_error,
};

struct SigningVerifyResult {
    SigningVerifyError error{SigningVerifyError::none};
    std::string matched_key_id;
    SigningKeyState matched_key_state{SigningKeyState::revoked};
    Digest matched_spki_sha256{};

    [[nodiscard]] bool ok() const noexcept { return error == SigningVerifyError::none; }
};

enum class ReleaseAdmissionStatus {
    admitted,
    admitted_with_migration,
    rejected_signature,
    rejected_manifest,
    rejected_version_policy,
    rejected_compatibility,
};

struct ReleaseAdmissionReport {
    ReleaseAdmissionStatus status{ReleaseAdmissionStatus::rejected_signature};
    SigningVerifyResult signing{};
    ReleaseParseError parse_error{ReleaseParseError::none};
    std::vector<std::string> version_violations;
    CompatibilityReport compatibility{};
    std::shared_ptr<const ReleaseDocument> document;

    [[nodiscard]] bool admitted() const noexcept {
        return status == ReleaseAdmissionStatus::admitted ||
               status == ReleaseAdmissionStatus::admitted_with_migration;
    }
};

[[nodiscard]] std::optional<Digest> compute_spki_sha256(std::string_view spki_der);

[[nodiscard]] SigningVerifyResult verify_release_signature(
    std::string_view manifest_bytes,
    const ReleaseSignatureEnvelope& envelope,
    const SigningKeyring& keyring,
    std::optional<std::int64_t> trusted_utc_seconds);

[[nodiscard]] std::vector<std::string> check_version_policy(
    const ReleaseManifest& manifest,
    const VersionPolicy& policy);

[[nodiscard]] ReleaseAdmissionReport evaluate_release_admission(
    std::string_view manifest_bytes,
    const ReleaseSignatureEnvelope& envelope,
    const SigningKeyring& keyring,
    std::optional<std::int64_t> trusted_utc_seconds,
    const VersionPolicy& version_policy,
    const ReleaseTarget& target);

}  // namespace sbk::edge::update
