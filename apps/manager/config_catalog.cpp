#include <sbk_edge/manager/config_catalog.hpp>
#include <atomic>
#include <utility>

namespace sbk::edge::manager {
struct ConfigCatalogSample::Credit { std::atomic<unsigned> used{}; };
ConfigCatalogPool::ConfigCatalogPool() : credit_(std::make_shared<ConfigCatalogSample::Credit>()) {}
ConfigCatalogSample::ConfigCatalogSample(std::shared_ptr<Credit> credit, OwnerId producer, std::uint64_t serial,
    std::chrono::steady_clock::time_point sampled, storage::ConfigCatalogMetadata value, std::optional<storage::ConfigInventorySummary> physical)
    : instance(producer), sequence(serial), sampled_at(sampled), metadata(std::move(value)), inventory(std::move(physical)), credit_(std::move(credit)) {}
ConfigCatalogSample::~ConfigCatalogSample() { credit_->used.fetch_sub(1); }
std::shared_ptr<const ConfigCatalogSample> ConfigCatalogPool::make(OwnerId producer, std::uint64_t sequence,
    std::chrono::steady_clock::time_point sampled, storage::ConfigCatalogMetadata value, std::optional<storage::ConfigInventorySummary> inventory) {
    auto count = credit_->used.load();
    while (count < 8) {
        if (credit_->used.compare_exchange_weak(count, count + 1)) {
            ConfigCatalogSample* sample = nullptr;
            try {
                sample = new ConfigCatalogSample(credit_, producer, sequence, sampled, std::move(value), std::move(inventory));
                // shared_ptr deletes sample itself if control-block allocation fails.
                return std::shared_ptr<const ConfigCatalogSample>(sample);
            } catch (...) {
                if (!sample) { credit_->used.fetch_sub(1); }
                throw;
            }
        }
    }
    return {};
}
}
