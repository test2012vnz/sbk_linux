#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
namespace sbk::edge::ipc::manager_config {
inline constexpr std::uint16_t credential_bundle_version = 1;
inline constexpr std::size_t credential_bundle_max_bytes = 128U * 1024U;
inline constexpr std::size_t credential_bundle_max_entries = 14;
inline constexpr std::size_t credential_bundle_min_entries = 3;
inline constexpr std::size_t credential_bundle_header_bytes = 8;
inline constexpr std::size_t credential_bundle_entry_header_bytes = 6;
inline constexpr std::size_t credential_bundle_max_group_entries = 4;
inline constexpr std::size_t credential_bundle_sha256_bytes = 32;
enum class CredentialEntryType : std::uint8_t { private_key = 1, local_leaf = 2, local_intermediate = 3, remote_ca = 4, remote_crl = 5 };
enum class CredentialBundleError { none, too_large, truncated, bad_magic, unsupported_version, invalid_entry_count, invalid_entry_type, noncanonical_order, invalid_flags, zero_length, length_out_of_bounds, missing_required_entry, digest_failure, descriptor_mismatch, digest_mismatch, trailing_bytes };
struct CredentialEntryView { CredentialEntryType type{}; std::span<const std::byte> bytes; };
struct CredentialBundleView { std::array<CredentialEntryView, credential_bundle_max_entries> entries{}; std::size_t count{}; };
struct CredentialBundleDescriptor {
    std::uint32_t version{};
    std::uint32_t total_bytes{};
    std::array<std::uint8_t, credential_bundle_sha256_bytes> sha256{};
    bool operator==(const CredentialBundleDescriptor&) const = default;
};
struct CredentialBundleResult {
    std::optional<CredentialBundleView> value;
    CredentialBundleError error{CredentialBundleError::none};
    [[nodiscard]] bool successful() const noexcept { return value.has_value() && error == CredentialBundleError::none; }
};
class CredentialBundleLease {
public:
    virtual ~CredentialBundleLease() = default;
    [[nodiscard]] virtual std::span<const std::byte> bytes() const noexcept = 0;
    [[nodiscard]] virtual CredentialBundleResult parse() const noexcept = 0;
};
// Returned entry views borrow the input frame and must not outlive it.
[[nodiscard]] std::optional<CredentialBundleDescriptor> describe_credential_bundle(
    std::span<const std::byte> frame) noexcept;
[[nodiscard]] CredentialBundleResult parse_credential_bundle(
    std::span<const std::byte> frame, const CredentialBundleDescriptor& descriptor) noexcept;
}  // namespace sbk::edge::ipc::manager_config
