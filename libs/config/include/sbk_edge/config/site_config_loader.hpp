#pragma once

#include <sbk_edge/config/site_config.hpp>
#include <sbk_edge/domain/hardware_registry.hpp>

#include <memory>
#include <span>

namespace sbk::edge::config {

class SiteConfigLoader final {
public:
    // Compiles the embedded schemas; a broken build-time schema can throw.
    SiteConfigLoader();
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
