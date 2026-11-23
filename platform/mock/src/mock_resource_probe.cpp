#include "mock_resource_internal.hpp"

namespace sbk::edge::platform::mock {

MockResourceProbe::MockResourceProbe(std::shared_ptr<const MockResourceCatalog> catalog) : catalog_(std::move(catalog)) {}

ProbeResult MockResourceProbe::probe(const ResourceOwner& owner, const ResourceOperation& operation) const {
    if (const auto error = operation.interruption()) { return {domain::Availability::unknown, error, std::nullopt}; }
    if (!catalog_ || !owner.active()) {
        return {domain::Availability::unavailable, domain::ResourceErrorCode::resource_unavailable, std::nullopt};
    }
    const auto& binding = owner.binding();
    if (binding.backend_context_id != catalog_->state_->context_id || binding.provenance != catalog_->state_->provenance) {
        return {domain::Availability::unknown, domain::ResourceErrorCode::resolution_contract_violation, std::nullopt};
    }
    for (const auto& resource : catalog_->resources()) {
        if (resource.physical_id != binding.physical_id || resource.kind != binding.key.kind) { continue; }
        if (!resource.available) {
            return {domain::Availability::unavailable, domain::ResourceErrorCode::resource_unavailable, std::nullopt};
        }
        return {domain::Availability::available, std::nullopt,
            resource.kind == domain::ResourceKind::ethernet ? std::optional(resource.link_state) : std::nullopt};
    }
    return {domain::Availability::unavailable, domain::ResourceErrorCode::resource_not_found, std::nullopt};
}

}  // namespace sbk::edge::platform::mock
