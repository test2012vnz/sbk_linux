#pragma once

#include <sbk_edge/update/development/installed_bootstrap.hpp>
#include <algorithm>

namespace sbk::edge::update::development::installed_detail {
namespace native = platform::linux;
struct Fault {
    InstalledCatalogError error; int detail{};
    native::ReleaseFilesError source_native_error{native::ReleaseFilesError::none};
    std::string_view source_stage{};
};
inline void need(bool value, InstalledCatalogError error = InstalledCatalogError::bootstrap, int detail = 0) {
    if (!value) { throw Fault{error, detail}; }
}

inline void bootstrap_live(const InstalledBootstrap& bootstrap, const UpdateWindow& window) {
    const auto error = bootstrap.check(window); need(error == native::ReleaseFilesError::none, InstalledCatalogError::bootstrap, static_cast<int>(error));
}
inline bool has(std::span<const std::string> values, std::string_view value) { return std::find(values.begin(), values.end(), value) != values.end(); }
inline bool declarations_match(const PlatformRequirements& a, const PlatformRequirements& b) {
    return a.compatible == b.compatible && a.abi == b.abi && a.libc == b.libc && a.instruction == b.instruction && a.layout == b.layout &&
        a.bootloader_profile == b.bootloader_profile && a.resource_profile == b.resource_profile &&
        std::is_permutation(a.kernel_capabilities.begin(), a.kernel_capabilities.end(), b.kernel_capabilities.begin(), b.kernel_capabilities.end()) &&
        std::is_permutation(a.update_capabilities.begin(), a.update_capabilities.end(), b.update_capabilities.begin(), b.update_capabilities.end());
}
}  // namespace sbk::edge::update::development::installed_detail
