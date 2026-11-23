#pragma once

#include <sbk_edge/platform/resource_owner.hpp>
#include <sbk_edge/platform/resource_worker.hpp>

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace sbk::edge::platform::mock {

inline constexpr std::size_t max_mock_resources = 128;
inline constexpr std::size_t max_mock_selectors = 256;
inline constexpr std::size_t max_resource_diagnostics = 32;
inline constexpr std::size_t max_resource_message_bytes = 256;

enum class InitializationFault { none, before_acquire, after_acquire };

struct MockResourceDefinition {
    domain::ResourceKind kind{};
    domain::PhysicalResourceId physical_id;
    std::vector<domain::ResourceSelector> selectors;
    bool available{true};
    InitializationFault initialization_fault{InitializationFault::none};
    domain::LinkState link_state{domain::LinkState::unknown};
};

namespace detail { struct CatalogState; }
class MockResourceCatalog;

struct CatalogBuildResult {
    std::shared_ptr<const MockResourceCatalog> catalog;
    std::vector<domain::ResourceDiagnostic> diagnostics;
    [[nodiscard]] bool valid() const noexcept { return catalog && diagnostics.empty(); }
};

// Definitions are deep-copied and immutable. Active leases are shared by all
// factories using this catalog. There is no global device/network interaction.
class MockResourceCatalog {
public:
    MockResourceCatalog(const MockResourceCatalog&) = delete;
    MockResourceCatalog& operator=(const MockResourceCatalog&) = delete;
    [[nodiscard]] static CatalogBuildResult build(std::span<const MockResourceDefinition> definitions);
    [[nodiscard]] static CatalogBuildResult from_inventory(const domain::HardwareInventory& inventory);
    [[nodiscard]] std::span<const MockResourceDefinition> resources() const noexcept;
    // Diagnostic observation, not an atomic snapshot across all resources.
    [[nodiscard]] std::size_t active_lease_count() const noexcept;

private:
    [[nodiscard]] static CatalogBuildResult build_catalog(
        std::span<const MockResourceDefinition> definitions, domain::SimulationProvenance provenance);
    explicit MockResourceCatalog(std::shared_ptr<detail::CatalogState> state);
    std::shared_ptr<detail::CatalogState> state_;
    friend class MockResourceResolver;
    friend class MockResourceFactory;
    friend class MockResourceProbe;
};

class MockResourceResolver final : public ResourceResolver {
public:
    explicit MockResourceResolver(std::shared_ptr<const MockResourceCatalog> catalog);
    [[nodiscard]] domain::ResolutionReport resolve(
        const domain::HardwareInventory& inventory, const ResourceOperation& operation) const override;
private:
    std::shared_ptr<const MockResourceCatalog> catalog_;
};

class MockResourceFactory final : public ResourceFactory {
public:
    explicit MockResourceFactory(std::shared_ptr<const MockResourceCatalog> catalog);
    [[nodiscard]] ResourceOwnerResult create(
        const domain::ResourceBinding& binding, const ResourceOperation& operation) const override;
private:
    std::shared_ptr<const MockResourceCatalog> catalog_;
};

class MockResourceProbe final : public ResourceProbe {
public:
    explicit MockResourceProbe(std::shared_ptr<const MockResourceCatalog> catalog);
    [[nodiscard]] ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override;
private:
    std::shared_ptr<const MockResourceCatalog> catalog_;
};

}  // namespace sbk::edge::platform::mock
