#pragma once

#include <sbk_edge/domain/hardware_registry.hpp>
#include <sbk_edge/profiles/modbus_read_profile.hpp>

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::config {
inline constexpr std::size_t polling_document_max_bytes = 16 * 1024;
inline constexpr std::size_t polling_generation_max_bytes = 32 * 1024;
inline constexpr std::size_t polling_v1_max_devices = 32;
inline constexpr std::size_t polling_v2_lab_max_devices = 60;

enum class PollingFormat { v1, v2_lab };
[[nodiscard]] constexpr std::string_view polling_binding(PollingFormat format) noexcept {
    return format == PollingFormat::v2_lab ? "polling-v2" : "polling-v1";
}
[[nodiscard]] std::size_t polling_device_limit(const domain::HardwareProfile&, PollingFormat);

struct PollingProfile {
    std::filesystem::path path;
    std::shared_ptr<const profiles::ModbusReadProfile> profile;
};
class PollingProfileCatalog final {
public:
    explicit PollingProfileCatalog(const std::filesystem::path&);
    [[nodiscard]] const PollingProfile& find(std::string_view id, std::uint32_t revision) const;
private:
    std::vector<PollingProfile> profiles_;
};
struct PollingPortBinding { std::string port_id; std::filesystem::path path; };

// Returns canonical, business-validated logical JSON. Throws on invalid input.
[[nodiscard]] std::string validate_polling_document(std::string_view, const domain::HardwareProfile&,
    const PollingProfileCatalog&, PollingFormat = PollingFormat::v1);
// The store writes indented JSON. Validation still caps the compact delivery at 16 KiB.
[[nodiscard]] std::string validate_stored_polling_v2(std::string_view, const domain::HardwareProfile&,
    const PollingProfileCatalog&);
// Physical paths are supplied by the trusted composition and never persisted in desired JSON.
[[nodiscard]] std::string resolve_polling_document(std::string_view, const domain::HardwareProfile&,
    const PollingProfileCatalog&, std::span<const PollingPortBinding>, std::uint64_t revision,
    PollingFormat = PollingFormat::v1);
}  // namespace sbk::edge::config
