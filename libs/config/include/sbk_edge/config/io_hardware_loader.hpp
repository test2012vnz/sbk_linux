#pragma once

#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/domain/io_inventory.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::config {

struct IoHardwareLoadResult {
    std::optional<domain::ExtendedHardwareInventory> inventory;
    std::vector<domain::Diagnostic> diagnostics;

    [[nodiscard]] bool valid() const noexcept {
        return inventory.has_value() && diagnostics.empty();
    }
};

// Loads both hardware schema v1 (yielding empty DI/DO/AI/CAN collections) and
// hardware schema v2 (empty or non-empty DI/DO/AI/CAN collections).
class IoHardwareConfigLoader final {
public:
    explicit IoHardwareConfigLoader(HardwareCapacityProfile profile = HardwareCapacityProfile::standard);
    ~IoHardwareConfigLoader();
    IoHardwareConfigLoader(const IoHardwareConfigLoader&) = delete;
    IoHardwareConfigLoader& operator=(const IoHardwareConfigLoader&) = delete;

    [[nodiscard]] IoHardwareLoadResult validate_text(std::string_view text) const;
    [[nodiscard]] IoHardwareLoadResult validate_file(const std::filesystem::path& path) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Formats a deterministic capabilities JSON payload for DI/DO/AI/CAN collections (empty or non-empty).
[[nodiscard]] std::string format_io_capabilities_json(const domain::ExtendedHardwareInventory& inventory,
    const domain::IoResolutionReport& resolution);

}  // namespace sbk::edge::config
