#include <sbk_edge/ipc/manager_config/credential_bundle.hpp>
#include <openssl/evp.h>
#include <openssl/crypto.h>
#include <algorithm>
#include <array>
namespace sbk::edge::ipc::manager_config {
namespace {
constexpr std::size_t version_offset = 4;
constexpr std::size_t entry_count_offset = 6;
std::size_t maximum_count(CredentialEntryType type) noexcept {
    return type == CredentialEntryType::private_key || type == CredentialEntryType::local_leaf
        ? 1U : credential_bundle_max_group_entries;
}
CredentialBundleResult failure(CredentialBundleError error) noexcept { return {std::nullopt, error}; }
std::uint16_t read_u16(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    return static_cast<std::uint16_t>((std::to_integer<std::uint16_t>(bytes[offset]) << 8U) |
        std::to_integer<std::uint16_t>(bytes[offset + 1]));
}
std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    return (std::to_integer<std::uint32_t>(bytes[offset]) << 24U) |
        (std::to_integer<std::uint32_t>(bytes[offset + 1]) << 16U) |
        (std::to_integer<std::uint32_t>(bytes[offset + 2]) << 8U) |
        std::to_integer<std::uint32_t>(bytes[offset + 3]);
}
bool payload_digest(std::span<const std::byte> bytes, std::array<unsigned char, 32>& output) noexcept {
    std::array<unsigned char, EVP_MAX_MD_SIZE> buffer{};
    unsigned int size{};
    if (EVP_Digest(bytes.data(), bytes.size(), buffer.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != output.size()) { return false; }
    std::copy_n(buffer.begin(), output.size(), output.begin());
    return true;
}
}
std::optional<CredentialBundleDescriptor> describe_credential_bundle(std::span<const std::byte> frame) noexcept {
    if (frame.size() > credential_bundle_max_bytes) { return std::nullopt; }
    CredentialBundleDescriptor descriptor;
    descriptor.version = credential_bundle_version;
    descriptor.total_bytes = static_cast<std::uint32_t>(frame.size());
    if (!payload_digest(frame, descriptor.sha256)) { return std::nullopt; }
    return descriptor;
}
CredentialBundleResult parse_credential_bundle(
    std::span<const std::byte> frame, const CredentialBundleDescriptor& descriptor) noexcept {
    if (frame.size() > credential_bundle_max_bytes) { return failure(CredentialBundleError::too_large); }
    if (descriptor.version != credential_bundle_version) { return failure(CredentialBundleError::unsupported_version); }
    if (descriptor.total_bytes != frame.size()) { return failure(CredentialBundleError::descriptor_mismatch); }
    std::array<unsigned char, credential_bundle_sha256_bytes> frame_digest{};
    if (!payload_digest(frame, frame_digest)) { return failure(CredentialBundleError::digest_failure); }
    if (CRYPTO_memcmp(frame_digest.data(), descriptor.sha256.data(), frame_digest.size()) != 0) {
        return failure(CredentialBundleError::digest_mismatch);
    }
    if (frame.size() < credential_bundle_header_bytes) { return failure(CredentialBundleError::truncated); }
    if (frame[0] != std::byte{'S'} || frame[1] != std::byte{'B'} || frame[2] != std::byte{'K'} ||
        frame[3] != std::byte{'C'}) { return failure(CredentialBundleError::bad_magic); }
    if (read_u16(frame, version_offset) != credential_bundle_version) { return failure(CredentialBundleError::unsupported_version); }
    const auto entry_count = read_u16(frame, entry_count_offset);
    if (entry_count < credential_bundle_min_entries || entry_count > credential_bundle_max_entries) {
        return failure(CredentialBundleError::invalid_entry_count);
    }
    CredentialBundleView bundle;
    std::array<std::size_t, 6> type_counts{};
    std::array<std::array<unsigned char, credential_bundle_sha256_bytes>, 6> previous_digests{};
    std::array<bool, 6> has_previous_digest{};
    std::size_t offset = credential_bundle_header_bytes;
    std::uint8_t previous_type{};
    for (std::size_t index = 0; index < entry_count; ++index) {
        if (frame.size() - offset < credential_bundle_entry_header_bytes) { return failure(CredentialBundleError::truncated); }
        const auto raw_type = std::to_integer<std::uint8_t>(frame[offset]);
        const auto flags = std::to_integer<std::uint8_t>(frame[offset + 1]);
        const auto length = read_u32(frame, offset + 2);
        offset += credential_bundle_entry_header_bytes;
        if (raw_type < static_cast<std::uint8_t>(CredentialEntryType::private_key) ||
            raw_type > static_cast<std::uint8_t>(CredentialEntryType::remote_crl)) {
            return failure(CredentialBundleError::invalid_entry_type);
        }
        if (flags != 0) { return failure(CredentialBundleError::invalid_flags); }
        if (raw_type < previous_type) { return failure(CredentialBundleError::noncanonical_order); }
        if (length == 0) { return failure(CredentialBundleError::zero_length); }
        if (static_cast<std::size_t>(length) > frame.size() - offset) {
            return failure(CredentialBundleError::length_out_of_bounds);
        }
        const auto type = static_cast<CredentialEntryType>(raw_type);
        auto& count = type_counts[raw_type];
        ++count;
        const auto max_for_type = maximum_count(type);
        if (count > max_for_type) { return failure(CredentialBundleError::invalid_entry_count); }
        const auto payload = frame.subspan(offset, static_cast<std::size_t>(length));
        if (type == CredentialEntryType::remote_ca || type == CredentialEntryType::remote_crl) {
            std::array<unsigned char, credential_bundle_sha256_bytes> current_digest{};
            if (!payload_digest(payload, current_digest)) { return failure(CredentialBundleError::digest_failure); }
            if (has_previous_digest[raw_type] &&
                !std::lexicographical_compare(previous_digests[raw_type].begin(), previous_digests[raw_type].end(),
                    current_digest.begin(), current_digest.end())) {
                return failure(CredentialBundleError::noncanonical_order);
            }
            previous_digests[raw_type] = current_digest;
            has_previous_digest[raw_type] = true;
        }
        bundle.entries[index] = {type, payload};
        bundle.count = index + 1;
        offset += static_cast<std::size_t>(length);
        previous_type = raw_type;
    }
    if (offset != frame.size()) { return failure(CredentialBundleError::trailing_bytes); }
    if (type_counts[static_cast<std::size_t>(CredentialEntryType::private_key)] != 1 ||
        type_counts[static_cast<std::size_t>(CredentialEntryType::local_leaf)] != 1 ||
        type_counts[static_cast<std::size_t>(CredentialEntryType::remote_ca)] == 0) {
        return failure(CredentialBundleError::missing_required_entry);
    }
    return {bundle, CredentialBundleError::none};
}
}  // namespace sbk::edge::ipc::manager_config
