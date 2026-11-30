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
    const PollingProfileCatalog&);
// Physical paths are supplied by the trusted composition and never persisted in desired JSON.
[[nodiscard]] std::string resolve_polling_document(std::string_view, const domain::HardwareProfile&,
    const PollingProfileCatalog&, std::span<const PollingPortBinding>, std::uint64_t revision);
}  // namespace sbk::edge::config
