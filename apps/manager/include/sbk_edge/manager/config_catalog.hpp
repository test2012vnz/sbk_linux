#pragma once
#include <sbk_edge/manager/config_authority.hpp>
#include <sbk_edge/storage/config_catalog.hpp>
#include <sbk_edge/storage/storage_inventory.hpp>

namespace sbk::edge::manager {
// Only a producer worker emits this sample. Socket/consumer must preserve its
// sequence/time; reading it again cannot refresh progress after a worker stalls.
class ConfigCatalogPool;
class ConfigCatalogSample final {
public:
    ~ConfigCatalogSample();
    ConfigCatalogSample(const ConfigCatalogSample&) = delete;
    ConfigCatalogSample& operator=(const ConfigCatalogSample&) = delete;
    const OwnerId instance;
    const std::uint64_t sequence;
    const std::chrono::steady_clock::time_point sampled_at;
    const storage::ConfigCatalogMetadata metadata;
    const std::optional<storage::ConfigInventorySummary> inventory;
private:
    friend class ConfigCatalogPool;
    struct Credit;
    ConfigCatalogSample(std::shared_ptr<Credit>, OwnerId, std::uint64_t, std::chrono::steady_clock::time_point,
        storage::ConfigCatalogMetadata, std::optional<storage::ConfigInventorySummary>);
    std::shared_ptr<Credit> credit_;
};
class ConfigCatalogPool final {
public:
    ConfigCatalogPool();
    ConfigCatalogPool(const ConfigCatalogPool&) = delete;
    ConfigCatalogPool& operator=(const ConfigCatalogPool&) = delete;
    [[nodiscard]] std::shared_ptr<const ConfigCatalogSample> make(OwnerId, std::uint64_t,
        std::chrono::steady_clock::time_point, storage::ConfigCatalogMetadata, std::optional<storage::ConfigInventorySummary> = {});
private:
    std::shared_ptr<ConfigCatalogSample::Credit> credit_;
};
}
