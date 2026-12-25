#include <sbk_edge/platform/linux/ethernet_resources.hpp>
#include <sbk_edge/platform/linux/netlink_link_observer.hpp>
#include "uart_metadata.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>

namespace sbk::edge::platform::linux {
namespace {
using namespace domain;
using NetworkNamespace = std::pair<std::uint64_t, std::uint64_t>;
constexpr std::uint64_t context_id = 1;  // Single production backend in a Runtime instance.

ResourceSelectorKind selector_kind(SelectorKind kind) {
    switch (kind) {
    case SelectorKind::interface_name: return ResourceSelectorKind::interface_name;
    case SelectorKind::mac_address: return ResourceSelectorKind::mac_address;
    case SelectorKind::device_tree_path: return ResourceSelectorKind::device_tree_path;
    }
    return ResourceSelectorKind::device_tree_path;
}

bool matches(const ResourceSelector& selector, const ObservedLink& link) {
    return selector.kind == ResourceSelectorKind::interface_name ? selector.value == link.name :
        selector.kind == ResourceSelectorKind::mac_address && selector.value == link.mac;
}

bool matches_identity(const ResourceBinding& binding, NetworkNamespace scope, const ObservedLink& link) {
    return binding.linux_ethernet == LinuxEthernetIdentity{scope.first, scope.second, link.index, link.mac} &&
        matches(binding.selector, link);
}

ResourceDiagnostic diagnostic(ResourceErrorCode code, ResourceStage stage, std::optional<ResourceKey> key = {}) {
    return {code, stage, std::move(key), {}, {}};
}

EthernetPreparation rejected(ResourceErrorCode code) {
    EthernetPreparation result;
    result.report.batch_error = diagnostic(code, ResourceStage::resolution);
    return result;
}

ResourceResolution unresolved(ResourceKey key, bool required, std::string adapter,
                              std::optional<ResourceSelector> selector, std::string path) {
    return {std::move(key), required, std::move(adapter), std::move(selector), ResolutionOutcome::unresolved,
            {}, {}, ResourceErrorCode::adapter_not_supported, std::move(path)};
}

class EthernetOwner final : public ResourceOwner {
public:
    EthernetOwner(ResourceBinding binding, std::unique_ptr<NetlinkLinkObserver> observer)
        : binding_(std::move(binding)), observer_(std::move(observer)) {}
    const ResourceBinding& binding() const noexcept override { return binding_; }
    bool active() const noexcept override { return bool(observer_); }
    void release() noexcept override { observer_.reset(); }

    ProbeResult observe(const ResourceOperation& operation) const {
        if (const auto interrupted = operation.interruption()) { return {Availability::unknown, interrupted, {}}; }
        const auto index = binding_.linux_ethernet->interface_index;
        const auto current = observer_->read(operation, index);
        if (const auto interrupted = operation.interruption()) { return {Availability::unknown, interrupted, {}}; }
        if (!current.valid || current.links.size() != 1 ||
            std::ranges::find(current.deleted, index) != current.deleted.end() ||
            !matches_identity(binding_, observer_->network_namespace(), current.links.front())) {
            return {Availability::unavailable, ResourceErrorCode::resource_unavailable, {}};
        }
        const auto& link = current.links.front();
        const auto carrier = link.carrier < 0 ? LinkState::unknown : link.carrier == 0 ? LinkState::down : LinkState::up;
        return {Availability::available, {}, {}, EthernetObservation{link.admin_up, carrier}};
    }
private:
    const ResourceBinding binding_;
    std::unique_ptr<NetlinkLinkObserver> observer_;
};

class UartOwner final : public ResourceOwner {
public:
    UartOwner(ResourceBinding binding, UartMetadata metadata)
        : binding_(std::move(binding)), metadata_(std::move(metadata)) {}
    const ResourceBinding& binding() const noexcept override { return binding_; }
    bool active() const noexcept override { return metadata_.has_value(); }
    void release() noexcept override { metadata_.reset(); }

    ProbeResult observe(const ResourceOperation& operation) const {
        const auto current = read_uart_metadata(binding_.selector.value, operation);
        if (!current.metadata) { return {Availability::unavailable, current.error, {}}; }
        if (!same_uart_metadata(*metadata_, *current.metadata)) {
            return {Availability::unavailable, ResourceErrorCode::resource_unavailable, {}};
        }
        return {Availability::available, {}, {}};
    }
private:
    const ResourceBinding binding_;
    std::optional<UartMetadata> metadata_;
};

class PortProbe final : public ResourceProbe {
public:
    ProbeResult probe(const ResourceOwner& owner, const ResourceOperation& operation) const override {
        if (!owner.active()) { return {Availability::unknown, ResourceErrorCode::resource_unavailable, {}}; }
        if (const auto* uart = dynamic_cast<const UartOwner*>(&owner)) { return uart->observe(operation); }
        const auto* ethernet = dynamic_cast<const EthernetOwner*>(&owner);
        if (!ethernet) { return {Availability::unknown, ResourceErrorCode::resource_unavailable, {}}; }
        return ethernet->observe(operation);
    }
};

// RuntimeCore calls create serially before committing the registry. A
// subscription kept since resolution bridges the handoff to each worker.
class EthernetFactory final : public ResourceFactory {
public:
    EthernetFactory(std::unique_ptr<NetlinkLinkObserver> resolver, std::vector<ResourceBinding> offered,
                    std::map<ResourceKey, UartMetadata> uarts)
        : resolver_(std::move(resolver)), offered_(std::move(offered)), uarts_(std::move(uarts)) {}

    ResourceOwnerResult create(const ResourceBinding& binding, const ResourceOperation& operation) const override {
        const auto fail = [&](ResourceErrorCode code) {
            return ResourceOwnerResult{{}, diagnostic(code, ResourceStage::initialization, binding.key)};
        };
        if (const auto interrupted = operation.interruption()) { return fail(*interrupted); }
        if (binding.key.kind == ResourceKind::rs485) {
            const auto original = uarts_.find(binding.key);
            const auto known = std::ranges::find(offered_, binding.key, &ResourceBinding::key);
            if (original == uarts_.end() || known == offered_.end() || binding.linux_uart != known->linux_uart ||
                binding.selector != known->selector || binding.physical_id != known->physical_id ||
                binding.backend_context_id != context_id || binding.adapter != linux_uart_adapter ||
                binding.provenance != SimulationProvenance::none || binding.simulated_link || binding.linux_ethernet) {
                return fail(ResourceErrorCode::resolution_contract_violation);
            }
            auto current = read_uart_metadata(binding.selector.value, operation);
            if (!current.metadata) { return fail(current.error); }
            if (!same_uart_metadata(original->second, *current.metadata)) { return fail(ResourceErrorCode::resource_unavailable); }
            uarts_.erase(original);
            return {std::make_unique<UartOwner>(binding, std::move(*current.metadata)), {}};
        }
        const auto known = std::ranges::find(offered_, binding.key, &ResourceBinding::key);
        if (known == offered_.end() || !binding.linux_ethernet || known->linux_ethernet != binding.linux_ethernet ||
            known->selector != binding.selector || known->physical_id != binding.physical_id ||
            binding.backend_context_id != context_id || binding.adapter != linux_ethernet_adapter ||
            binding.provenance != SimulationProvenance::none || binding.simulated_link) {
            return fail(ResourceErrorCode::resolution_contract_violation);
        }
        try {
            auto observer = std::make_unique<NetlinkLinkObserver>();
            const auto observed = resolver_->read(operation);
            if (const auto interrupted = operation.interruption()) { return fail(*interrupted); }
            if (!observed.valid || observer->network_namespace() != resolver_->network_namespace()) {
                return fail(ResourceErrorCode::resource_unavailable);
            }
            for (const auto& port : offered_) {
                if (!port.linux_ethernet) { continue; }
                const auto index = port.linux_ethernet->interface_index;
                if (std::ranges::find(observed.deleted, index) != observed.deleted.end()) { revoked_.insert(index); }
            }
            const auto index = binding.linux_ethernet->interface_index;
            const auto found = std::ranges::find(observed.links, index, &ObservedLink::index);
            if (revoked_.contains(index) || found == observed.links.end() ||
                !matches_identity(binding, observer->network_namespace(), *found)) {
                return fail(ResourceErrorCode::resource_unavailable);
            }
            return {std::make_unique<EthernetOwner>(binding, std::move(observer)), {}};
        } catch (const std::runtime_error&) {
            return fail(ResourceErrorCode::resource_unavailable);
        }
    }
private:
    const std::unique_ptr<NetlinkLinkObserver> resolver_;
    const std::vector<ResourceBinding> offered_;
    mutable std::map<ResourceKey, UartMetadata> uarts_;
    mutable std::set<int> revoked_;
};
}  // namespace

EthernetPreparation prepare_ethernet_resources(const HardwareInventory& inventory, const ResourceOperation& operation,
                                                bool observe_uart) {
    if (const auto interrupted = operation.interruption()) { return rejected(*interrupted); }
    if (inventory.environment != Environment::production) { return rejected(ResourceErrorCode::resolution_contract_violation); }
    if (std::ranges::none_of(inventory.ethernet_ports, &EthernetPort::required)) {
        return rejected(ResourceErrorCode::adapter_not_supported);
    }
    std::unique_ptr<NetlinkLinkObserver> observer;
    try { observer = std::make_unique<NetlinkLinkObserver>(); }
    catch (const std::runtime_error&) { return rejected(ResourceErrorCode::resource_unavailable); }
    const auto links = observer->read(operation);
    if (const auto interrupted = operation.interruption()) { return rejected(*interrupted); }
    if (!links.valid) { return rejected(ResourceErrorCode::resource_unavailable); }
    const auto [device, inode] = observer->network_namespace();

    EthernetPreparation result;
    auto& rows = result.report.entries;
    std::vector<ResourceBinding> offered;
    std::map<ResourceKey, UartMetadata> uarts;
    std::set<PhysicalResourceId> seen;
    for (std::size_t i = 0; i < inventory.ethernet_ports.size(); ++i) {
        if (const auto interrupted = operation.interruption()) { return rejected(*interrupted); }
        const auto& port = inventory.ethernet_ports[i];
        auto row = unresolved({ResourceKind::ethernet, port.id}, port.required, std::string(linux_ethernet_adapter),
            ResourceSelector{selector_kind(port.selector_kind), port.selector}, "/ethernet_ports/" + std::to_string(i));
        if (row.selector->kind != ResourceSelectorKind::device_tree_path) {
            const auto select = [&](const auto& link) { return matches(*row.selector, link); };
            const auto found = std::ranges::find_if(links.links, select);
            if (found == links.links.end()) { row.reason = ResourceErrorCode::resource_not_found; }
            else if (std::find_if(std::next(found), links.links.end(), select) != links.links.end()) {
                row.reason = ResourceErrorCode::resource_ambiguous;
            } else {
                const LinuxEthernetIdentity identity{device, inode, found->index, found->mac};
                row.observed_physical_id = identity.physical_id();
                if (!seen.insert(*row.observed_physical_id).second) {
                    row.reason = ResourceErrorCode::physical_resource_conflict;
                } else if (std::ranges::find(links.deleted, found->index) != links.deleted.end()) {
                    row.reason = ResourceErrorCode::resource_unavailable;
                } else {
                    row.reason.reset();
                    row.outcome = ResolutionOutcome::resolved;
                    row.binding = ResourceBinding{row.key, *row.selector, row.adapter, *row.observed_physical_id,
                        context_id, SimulationProvenance::none, {}, identity};
                    offered.push_back(*row.binding);
                }
            }
        }
        rows.push_back(std::move(row));
    }
    for (std::size_t i = 0; i < inventory.rs485_ports.size(); ++i) {
        const auto& port = inventory.rs485_ports[i];
        auto row = unresolved({ResourceKind::rs485, port.id}, port.required, port.adapter,
            ResourceSelector{ResourceSelectorKind::device_path, port.device}, "/rs485_ports/" + std::to_string(i));
        if (observe_uart && port.adapter == linux_uart_adapter) {
            auto selected = read_uart_metadata(port.device, operation);
            if (const auto interrupted = operation.interruption()) { return rejected(*interrupted); }
            if (selected.metadata) {
                const auto identity = selected.metadata->identity;
                row.observed_physical_id = identity.physical_id();
                if (!seen.insert(*row.observed_physical_id).second) {
                    row.reason = ResourceErrorCode::physical_resource_conflict;
                } else {
                    row.reason.reset();
                    row.outcome = ResolutionOutcome::resolved;
                    row.binding = ResourceBinding{row.key, *row.selector, row.adapter, *row.observed_physical_id,
                        context_id, SimulationProvenance::none, {}, {}, identity};
                    offered.push_back(*row.binding);
                    uarts.emplace(row.key, std::move(*selected.metadata));
                }
            } else {
                row.reason = selected.error;
            }
        }
        rows.push_back(std::move(row));
    }
    for (const auto& port : inventory.peripherals) {
        const auto kind = peripheral_kind_from_name(port.kind);
        if (!kind) { return rejected(ResourceErrorCode::resolution_contract_violation); }
        auto row = unresolved({*kind, {}}, port.required, port.adapter,
            port.device.empty() ? std::nullopt : std::optional(ResourceSelector{ResourceSelectorKind::device_path, port.device}),
            "/" + port.kind);
        if (!port.present) {
            row.outcome = ResolutionOutcome::not_declared;
            row.reason.reset();
        }
        rows.push_back(std::move(row));
    }
    if (result.report.resolution_allowed()) {
        result.resources = std::make_shared<EthernetFactory>(std::move(observer), std::move(offered), std::move(uarts));
        result.probe = std::make_shared<PortProbe>();
    }
    return result;
}
}  // namespace sbk::edge::platform::linux
