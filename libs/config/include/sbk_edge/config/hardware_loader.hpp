#pragma once

#include <sbk_edge/domain/diagnostic.hpp>
#include <sbk_edge/domain/hardware.hpp>
#include <sbk_edge/domain/hardware_registry.hpp>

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

class ProfileHasher {
public:
    virtual ~ProfileHasher() = default;
    [[nodiscard]] virtual std::optional<std::string> digest(std::string_view bytes) const = 0;
};
class OpenSslProfileHasher final : public ProfileHasher {
public:
    [[nodiscard]] std::optional<std::string> digest(std::string_view bytes) const override;
};
enum class ProfileLoadFailure { hash_failed };
struct ProfileLoadResult {
    std::shared_ptr<const domain::HardwareProfile> profile;
    std::vector<domain::Diagnostic> diagnostics;
    std::optional<ProfileLoadFailure> internal_error;
    [[nodiscard]] bool valid() const noexcept { return profile && diagnostics.empty() && !internal_error; }
};

struct ValidationResult {
    std::optional<domain::HardwareInventory> inventory;
    std::vector<domain::Diagnostic> diagnostics;
    [[nodiscard]] bool valid() const noexcept { return inventory.has_value(); }
};

// Selected by the deployment composition independently of the hardware file.
enum class HardwareCapacityProfile { standard, low_memory_256_mib };
[[nodiscard]] std::optional<domain::Diagnostic> check_hardware_capacity(
    const domain::HardwareInventory&, HardwareCapacityProfile);

class HardwareConfigLoader {
public:
    HardwareConfigLoader();
    explicit HardwareConfigLoader(HardwareCapacityProfile);
    ~HardwareConfigLoader();
    HardwareConfigLoader(const HardwareConfigLoader&) = delete;
    HardwareConfigLoader& operator=(const HardwareConfigLoader&) = delete;

    [[nodiscard]] ValidationResult validate_text(std::string_view text) const;
    [[nodiscard]] ValidationResult load_file(const std::filesystem::path& path) const;
    [[nodiscard]] ProfileLoadResult load_profile_text(std::string_view text) const;
    [[nodiscard]] ProfileLoadResult load_profile_text(std::string_view text, const ProfileHasher& hasher) const;
    [[nodiscard]] ProfileLoadResult load_profile_file(const std::filesystem::path& path) const;
    [[nodiscard]] ProfileLoadResult load_profile_file(const std::filesystem::path& path, const ProfileHasher& hasher) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::config
