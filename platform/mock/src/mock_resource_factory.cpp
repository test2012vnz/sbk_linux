#include "mock_resource_internal.hpp"

#include <algorithm>
#include <exception>
#include <utility>

namespace sbk::edge::platform::mock {
namespace {
using namespace domain;

class LeaseGuard {
public:
    LeaseGuard(detail::CatalogState& state, std::size_t index) : state_(state), index_(index) {}
    LeaseGuard(const LeaseGuard&) = delete;
    LeaseGuard& operator=(const LeaseGuard&) = delete;
    ~LeaseGuard() { if (held_) { state_.leased[index_].store(false, std::memory_order_release); } }
    void transfer() noexcept { held_ = false; }
private:
    detail::CatalogState& state_;
    std::size_t index_;
    bool held_{true};
};

class MockResourceOwner final : public ResourceOwner {
public:
    MockResourceOwner(ResourceBinding binding, std::shared_ptr<detail::CatalogState> state, std::size_t index)
        : binding_(std::move(binding)), state_(std::move(state)), index_(index) {}
    ~MockResourceOwner() override { release(); }
    const ResourceBinding& binding() const noexcept override { return binding_; }
    bool active() const noexcept override { return active_.load(std::memory_order_acquire); }
    void release() noexcept override {
        if (active_.exchange(false, std::memory_order_acq_rel)) {
            state_->leased[index_].store(false, std::memory_order_release);
        }
    }
private:
    const ResourceBinding binding_;
    const std::shared_ptr<detail::CatalogState> state_;
    const std::size_t index_;
    std::atomic_bool active_{true};
};

ResourceOwnerResult failure(ResourceErrorCode code, std::optional<ResourceKey> key = std::nullopt) {
    return {nullptr, detail::diagnostic(code, ResourceStage::initialization, std::move(key))};
}
}  // namespace

MockResourceFactory::MockResourceFactory(std::shared_ptr<const MockResourceCatalog> catalog)
    : catalog_(std::move(catalog)) {}

ResourceOwnerResult MockResourceFactory::create(const domain::ResourceBinding& binding,
                                               const ResourceOperation& operation) const {
    if (const auto error = operation.interruption()) { return failure(*error); }
    if (!catalog_ || !detail::valid_port_id(binding.key.id) ||
        !detail::selector_matches_kind(binding.key.kind, binding.selector.kind) ||
        binding.physical_id.value.size() > 128 || binding.selector.value.size() > 256 ||
        binding.adapter != (binding.key.kind == ResourceKind::rs485 ? "mock_rs485" : "mock_ethernet")) {
        return failure(ResourceErrorCode::resolution_contract_violation);
    }
    auto selector = binding.selector;
    if (!detail::normalize_selector(selector) || selector != binding.selector ||
        binding.backend_context_id != catalog_->state_->context_id || binding.provenance != catalog_->state_->provenance) {
        return failure(ResourceErrorCode::resolution_contract_violation);
    }
    auto state = catalog_->state_;
    std::optional<std::size_t> index;
    for (std::size_t i = 0; i < state->resources.size(); ++i) {
        const auto& definition = state->resources[i];
        if (definition.kind == binding.key.kind &&
            std::find(definition.selectors.begin(), definition.selectors.end(), selector) != definition.selectors.end()) {
            if (index) { return failure(ResourceErrorCode::resolution_contract_violation, binding.key); }
            index = i;
        }
    }
    if (!index || state->resources[*index].physical_id != binding.physical_id) {
        return failure(ResourceErrorCode::resolution_contract_violation, binding.key);
    }
    const auto& definition = state->resources[*index];
    if (binding.key.kind == ResourceKind::ethernet) {
        if (!binding.simulated_link || *binding.simulated_link != definition.link_state) {
            return failure(ResourceErrorCode::resolution_contract_violation, binding.key);
        }
    } else if (binding.simulated_link) {
        return failure(ResourceErrorCode::resolution_contract_violation, binding.key);
    }
    if (!definition.available) { return failure(ResourceErrorCode::resource_unavailable, binding.key); }
    if (definition.initialization_fault == InitializationFault::before_acquire) {
        return failure(ResourceErrorCode::resource_initialization_failed, binding.key);
    }
    if (const auto error = operation.interruption()) { return failure(*error, binding.key); }
    bool expected = false;
    if (!state->leased[*index].compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return failure(ResourceErrorCode::resource_initialization_failed, binding.key);
    }
    LeaseGuard guard(*state, *index);
    if (definition.initialization_fault == InitializationFault::after_acquire) {
        return failure(ResourceErrorCode::resource_initialization_failed, binding.key);
    }
    if (const auto error = operation.interruption()) { return failure(*error, binding.key); }
    try {
        auto owner = std::make_unique<MockResourceOwner>(binding, state, *index);
        guard.transfer();
        if (const auto error = operation.interruption()) { return failure(*error, binding.key); }
        return {std::move(owner), std::nullopt};
    } catch (const std::exception&) {
        return failure(ResourceErrorCode::resource_initialization_failed, binding.key);
    }
}

}  // namespace sbk::edge::platform::mock
