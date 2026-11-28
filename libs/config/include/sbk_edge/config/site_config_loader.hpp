#pragma once

#include <sbk_edge/config/site_config.hpp>
#include <sbk_edge/domain/hardware_registry.hpp>

#include <memory>
#include <span>

namespace sbk::edge::config {

enum class NetworkSchemaSupport { v1_only, v1_and_v2 };
// Checks the network document and relationships between its ports and policy.
// The IPC consumer separately checks membership against its trusted inventory.
[[nodiscard]] bool valid_network_v2_projection(std::string_view bytes);

class SiteConfigLoader final {
public:
    // Compiles the embedded schemas; a broken build-time schema can throw.
    SiteConfigLoader();
    explicit SiteConfigLoader(NetworkSchemaSupport support);
    ~SiteConfigLoader();
    SiteConfigLoader(const SiteConfigLoader&) = delete;
    SiteConfigLoader& operator=(const SiteConfigLoader&) = delete;

    // In-memory validation only. Does not authorize, save or apply configuration.
    // A failure never returns a bundle. Internal allocation failures may have no diagnostic.
    [[nodiscard]] SiteConfigLoadResult load(std::span<const SiteConfigInput> documents,
        std::shared_ptr<const domain::HardwareProfile> hardware_profile) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::config
