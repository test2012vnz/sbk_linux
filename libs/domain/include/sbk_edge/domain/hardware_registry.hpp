#pragma once

#include <sbk_edge/domain/hardware.hpp>
#include <sbk_edge/domain/resource_resolution.hpp>
#include <sbk_edge/domain/runtime_identity.hpp>

#include <memory>
#include <span>
#include <string_view>

namespace sbk::edge::config { class HardwareConfigLoader; }

namespace sbk::edge::domain {

// Only the config loader constructs profiles from validated bytes plus their hash.
// No original config bytes or mutable aliases are retained in the profile.
class HardwareProfile final {
public:
    HardwareProfile(const HardwareProfile&) = delete;
    HardwareProfile& operator=(const HardwareProfile&) = delete;
    [[nodiscard]] const HardwareInventory& inventory() const noexcept { return inventory_; }
    [[nodiscard]] const std::string& sha256() const noexcept { return sha256_; }
private:
    HardwareProfile(const HardwareInventory& inventory, const std::string& hash)
        : inventory_(inventory), sha256_(hash) {}
    const HardwareInventory inventory_;
    const std::string sha256_;
    friend class sbk::edge::config::HardwareConfigLoader;
};

class HardwareRegistry;
struct RegistryBuildResult {
    std::shared_ptr<const HardwareRegistry> registry;
    std::optional<RegistryError> error;
    [[nodiscard]] bool successful() const noexcept { return registry && !error; }
};

[[nodiscard]] RegistryBuildResult build_registry(std::shared_ptr<const HardwareProfile> profile,
    const ResolutionReport& report, RegistryVersion version, Environment environment = Environment::lab);

class HardwareRegistry final {
public:
    HardwareRegistry(const HardwareRegistry&) = delete;
    HardwareRegistry& operator=(const HardwareRegistry&) = delete;
    [[nodiscard]] const HardwareProfile& profile() const noexcept { return *profile_; }
    [[nodiscard]] RegistryVersion version() const noexcept { return version_; }
    [[nodiscard]] std::span<const ResourceResolution> entries() const noexcept { return entries_; }
    // Returned pointers borrow this registry. Keep the shared view pinned while using them.
    [[nodiscard]] const ResourceResolution* find(const ResourceKey& key) const noexcept;
    [[nodiscard]] const ResourceResolution* find_port(std::string_view id) const noexcept;
private:
    HardwareRegistry(std::shared_ptr<const HardwareProfile> profile, RegistryVersion version,
                     const std::vector<ResourceResolution>& entries);
    const std::shared_ptr<const HardwareProfile> profile_;
    const RegistryVersion version_;
    const std::vector<ResourceResolution> entries_;
    friend RegistryBuildResult build_registry(std::shared_ptr<const HardwareProfile>,
        const ResolutionReport&, RegistryVersion, Environment);
};

}  // namespace sbk::edge::domain
