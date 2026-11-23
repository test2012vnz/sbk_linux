#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>

namespace sbk::edge::domain {

struct RuntimeEpoch {
    std::array<std::uint8_t, 16> bytes{};
    [[nodiscard]] bool valid() const noexcept {
        return std::any_of(bytes.begin(), bytes.end(), [](auto value) { return value != 0; });
    }
    auto operator<=>(const RuntimeEpoch&) const = default;
};

struct RegistryVersion {
    RuntimeEpoch epoch;
    std::uint64_t generation{1};
    auto operator<=>(const RegistryVersion&) const = default;
};

enum class RegistryError {
    invalid_profile, invalid_resolution, required_resource_unavailable,
    physical_resource_conflict, registry_version_mismatch, invalid_status,
    status_revision_conflict, status_revision_exhausted, already_published, store_closed
};

}  // namespace sbk::edge::domain
