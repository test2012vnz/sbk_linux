#pragma once

#include <sbk_edge/profiles/modbus_read_profile.hpp>

namespace sbk::edge::platform { class DurableFiles; }

namespace sbk::edge::profiles {

inline constexpr std::size_t max_profile_manifest_bytes = 4 * 1024;
inline constexpr std::string_view profile_manifest_name = "manifest.json";
inline constexpr std::string_view profile_payload_name = "profile.json";

enum class ProfilePackageError { file_layout, input_too_large, manifest, digest, mapping, identity };

struct ModbusProfilePackage {
    std::string manifest;
    std::string payload;
    std::string manifest_sha256;
    std::string profile_sha256;
    std::unique_ptr<const ModbusReadProfile> profile;
};

struct ProfilePackageLoad {
    std::optional<ModbusProfilePackage> package;
    std::optional<ProfilePackageError> error;
};

[[nodiscard]] std::optional<std::string> profile_package_sha256(std::string_view);
[[nodiscard]] ProfilePackageLoad load_modbus_profile_package(std::string manifest, std::string payload);

// The caller owns a trusted, locked root. The package is one child directory
// and contains only the two regular files above. Reads pin and bound the bytes.
[[nodiscard]] ProfilePackageLoad load_modbus_profile_package(platform::DurableFiles&, std::string_view directory);

}  // namespace sbk::edge::profiles
