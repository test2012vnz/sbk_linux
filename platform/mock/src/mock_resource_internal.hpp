#pragma once

#include <sbk_edge/platform/mock/mock_resource_backend.hpp>

#include <atomic>
#include <optional>
#include <string>
#include <utility>

namespace sbk::edge::platform::mock::detail {

struct CatalogState {
    const std::vector<MockResourceDefinition> resources;
    const domain::SimulationProvenance provenance;
    const std::uint64_t context_id;
    std::unique_ptr<std::atomic_bool[]> leased;

    CatalogState(std::vector<MockResourceDefinition> definitions,
                 domain::SimulationProvenance origin, std::uint64_t id)
        : resources(std::move(definitions)), provenance(origin), context_id(id),
          leased(std::make_unique<std::atomic_bool[]>(resources.size())) {}
};

[[nodiscard]] bool valid_port_id(const std::string& id) noexcept;
[[nodiscard]] bool normalize_selector(domain::ResourceSelector& selector);
[[nodiscard]] bool selector_matches_kind(domain::ResourceKind kind,
                                         domain::ResourceSelectorKind selector) noexcept;
[[nodiscard]] std::optional<domain::ResourceErrorCode> inventory_error(
    const domain::HardwareInventory& inventory);
[[nodiscard]] domain::ResourceDiagnostic diagnostic(domain::ResourceErrorCode code,
    domain::ResourceStage stage, std::optional<domain::ResourceKey> key = std::nullopt,
    std::string path = {});
[[nodiscard]] domain::ResolutionReport batch_failure(domain::ResourceErrorCode code);
void finish_report(domain::ResolutionReport& report);

}  // namespace sbk::edge::platform::mock::detail
