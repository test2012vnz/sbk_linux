#pragma once

#include <sbk_edge/vpn/credential_store.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::vpn::detail {

constexpr std::size_t manifest_limit = 16 * 1024;
using Digest = std::array<unsigned char, 32>;

constexpr std::size_t v1_material_count_max = 2 + CredentialLimits::ca_count_per_group;
constexpr std::size_t v2_material_count_max = 2 + CredentialLimits::ca_count_per_group * 3;

constexpr std::array<std::string_view, v2_material_count_max> material_names{
    "leaf",
    "key",
    "intermediate-1",
    "intermediate-2",
    "intermediate-3",
    "intermediate-4",
    "remote-ca-1",
    "remote-ca-2",
    "remote-ca-3",
    "remote-ca-4",
    "remote-crl-1",
    "remote-crl-2",
    "remote-crl-3",
    "remote-crl-4",
};

struct SlotFiles {
    std::size_t intermediate_count{};
    std::size_t remote_ca_count{};
    std::size_t remote_crl_count{};
    std::array<Digest, v2_material_count_max> digests{};

    [[nodiscard]] std::size_t total_files() const noexcept {
        return 2 + intermediate_count + remote_ca_count + remote_crl_count;
    }
    [[nodiscard]] std::size_t index_for_slot_position(std::size_t pos) const noexcept {
        if (pos < 2 + intermediate_count) {
            return pos;
        }
        const std::size_t after_int = pos - (2 + intermediate_count);
        if (after_int < remote_ca_count) {
            return 6 + after_int;
        }
        return 10 + (after_int - remote_ca_count);
    }
};

struct Manifest {
    CredentialStoreSnapshot snapshot;
    // v1 compatibility digests (used when format_version == 1)
    std::array<Digest, v1_material_count_max> digests{};
    std::size_t material_count{};
    // v2 per-slot file digest tables
    std::optional<SlotFiles> staged_files;
    std::optional<SlotFiles> active_files;
    std::optional<SlotFiles> previous_files;
};

[[nodiscard]] bool valid_reference(std::string_view value);
[[nodiscard]] bool valid_operation_id(std::string_view value);
[[nodiscard]] std::optional<Digest> hash_blob(std::string_view bytes);
[[nodiscard]] std::optional<BindingDigest> compute_binding_digest(
    const CredentialSlotRecord& record, const SlotFiles& files);
[[nodiscard]] std::optional<Manifest> parse_manifest(std::string_view bytes);
[[nodiscard]] std::string serialize_manifest(const Manifest& manifest);

}  // namespace sbk::edge::vpn::detail
