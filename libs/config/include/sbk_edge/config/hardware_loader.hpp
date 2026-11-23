#pragma once

#include <sbk_edge/domain/diagnostic.hpp>
#include <sbk_edge/domain/hardware.hpp>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace sbk::edge::config {

inline constexpr std::size_t max_config_bytes = 1024U * 1024U;
inline constexpr int max_json_depth = 32;
inline constexpr std::size_t max_parse_events = 16384;
inline constexpr std::size_t max_json_string_bytes = 1024;
inline constexpr std::size_t max_diagnostics = 32;

struct ValidationResult {
    std::optional<domain::HardwareInventory> inventory;
    std::vector<domain::Diagnostic> diagnostics;
    [[nodiscard]] bool valid() const noexcept { return inventory.has_value(); }
};

class HardwareConfigLoader {
public:
    HardwareConfigLoader();
    ~HardwareConfigLoader();
    HardwareConfigLoader(const HardwareConfigLoader&) = delete;
    HardwareConfigLoader& operator=(const HardwareConfigLoader&) = delete;

    [[nodiscard]] ValidationResult validate_text(std::string_view text) const;
    [[nodiscard]] ValidationResult load_file(const std::filesystem::path& path) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::config
