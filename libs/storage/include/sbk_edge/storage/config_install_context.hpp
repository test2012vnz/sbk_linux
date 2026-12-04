#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::storage {
inline constexpr std::size_t config_install_context_max_bytes=16U*1024U;
inline constexpr std::size_t config_install_context_slot_limit=8;
struct ConfigInstalledSlot {
    std::string slot,release_sha256;
    std::uint64_t generation{};
    std::optional<std::string> operation_id,job_id;
    bool operator==(const ConfigInstalledSlot&) const=default;
};
struct ConfigInstallContext {
    std::string context_id;
    std::uint64_t revision{1};
    std::vector<ConfigInstalledSlot> slots;
    bool operator==(const ConfigInstallContext&) const=default;
};
enum class ConfigInstallContextError {none,invalid,capacity};
struct ConfigInstallContextParse {
    std::shared_ptr<const ConfigInstallContext> context{};
    ConfigInstallContextError error{ConfigInstallContextError::invalid};
};
// Content only. Root publication provenance, install readback and boot authority
// belong to the caller; these functions never create a grant from JSON.
[[nodiscard]] ConfigInstallContextParse parse_config_install_context(std::string_view) noexcept;
[[nodiscard]] std::optional<std::string> encode_config_install_context(const ConfigInstallContext&) noexcept;
} // namespace sbk::edge::storage
