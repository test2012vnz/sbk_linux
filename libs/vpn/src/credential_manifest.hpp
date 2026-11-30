#pragma once

#include <sbk_edge/vpn/credential_store.hpp>

namespace sbk::edge::vpn::detail {

constexpr std::size_t manifest_limit = 8 * 1024;
using Digest = std::array<unsigned char, 32>;
constexpr std::array<std::string_view, 2 + CredentialLimits::ca_count_per_group> material_names{
    "leaf", "key", "intermediate-1", "intermediate-2", "intermediate-3", "intermediate-4"};

struct Manifest {
    CredentialStoreSnapshot snapshot;
    std::array<Digest, material_names.size()> digests{};
    std::size_t material_count{};
};

[[nodiscard]] bool valid_reference(std::string_view value);
[[nodiscard]] std::optional<Digest> hash_blob(std::string_view bytes);
[[nodiscard]] std::optional<Manifest> parse_manifest(std::string_view bytes);
[[nodiscard]] std::string serialize_manifest(const Manifest& manifest);

}  // namespace sbk::edge::vpn::detail
