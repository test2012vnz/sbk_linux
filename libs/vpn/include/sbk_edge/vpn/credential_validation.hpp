#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace sbk::edge::vpn {

struct CredentialLimits {
    static constexpr std::size_t certificate_bytes = 16 * 1024;
    static constexpr std::size_t private_key_bytes = 32 * 1024;
    static constexpr std::size_t ca_count_per_group = 4;
    static constexpr std::size_t total_bytes = 128 * 1024;
};

// Each view holds one PEM or binary DER object. The caller owns all buffers.
struct CredentialMaterialView {
    std::string_view leaf_certificate;
    std::string_view private_key;
    std::span<const std::string_view> intermediates;
};

struct CredentialValidationPolicy {
    std::span<const std::string_view> issuer_trust_anchors;
    std::string_view local_identity;
    // Present only when the caller has a trusted UTC sample.
    std::optional<std::chrono::sys_seconds> trusted_utc;
};

enum class CredentialValidationError {
    input_limit,
    missing_material,
    missing_trust_anchors,
    invalid_identity,
    untrusted_time,
    malformed_certificate,
    malformed_private_key,
    trailing_data,
    encrypted_private_key,
    unsupported_key,
    unsupported_signature,
    invalid_certificate_usage,
    identity_mismatch,
    key_mismatch,
    certificate_not_yet_valid,
    certificate_expired,
    untrusted_chain,
    internal_error,
};

struct ValidatedCredential {
    std::array<unsigned char, 32> leaf_sha256;
    // Earliest notAfter in the verified chain, exclusive.
    std::chrono::sys_seconds valid_until_utc;
};

using CredentialValidationResult = std::variant<ValidatedCredential, CredentialValidationError>;

// Remote peer trust bundle validated independently from local issuer anchors.
struct RemoteTrustMaterialView {
    std::span<const std::string_view> remote_cas;
    std::span<const std::string_view> remote_crls;
    bool require_crl{true};
};

struct ValidatedRemoteTrust {
    std::size_t ca_count{};
    std::size_t crl_count{};
    std::array<std::array<unsigned char, 32>, CredentialLimits::ca_count_per_group> ca_sha256{};
    std::array<std::array<unsigned char, 32>, CredentialLimits::ca_count_per_group> crl_sha256{};
    // Earliest notAfter (CA) or nextUpdate (CRL), exclusive.
    std::chrono::sys_seconds valid_until_utc;
};

using RemoteTrustValidationResult = std::variant<ValidatedRemoteTrust, CredentialValidationError>;

// Validates the local gateway identity against caller-selected issuer trust.
// Results contain no certificate, private material or crypto library diagnostics.
[[nodiscard]] CredentialValidationResult validate_credential(
    const CredentialMaterialView& material, const CredentialValidationPolicy& policy);

// Validates remote peer CA certificates and optional/strict CRLs against trusted UTC.
[[nodiscard]] RemoteTrustValidationResult validate_remote_trust(
    const RemoteTrustMaterialView& trust, std::optional<std::chrono::sys_seconds> trusted_utc);

// Normalizes a PEM or DER object into canonical DER without leaking diagnostics.
[[nodiscard]] std::optional<std::string> normalize_certificate_der(std::string_view input);
[[nodiscard]] std::optional<std::string> normalize_crl_der(std::string_view input);
[[nodiscard]] bool normalize_private_key_der(
    std::string_view input, std::span<char> output, std::size_t& written) noexcept;

}  // namespace sbk::edge::vpn
