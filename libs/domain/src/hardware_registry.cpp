#include <sbk_edge/domain/hardware_registry.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace sbk::edge::domain {
namespace {
struct Declaration {
    bool present{true};
    bool required{};
    std::string adapter;
    std::optional<ResourceSelector> selector;
    std::string path;
};

std::optional<std::map<ResourceKey, Declaration>> declarations(const HardwareInventory& inventory) {
    std::map<ResourceKey, Declaration> result;
    for (std::size_t i = 0; i < inventory.rs485_ports.size(); ++i) {
        const auto& port = inventory.rs485_ports[i];
        result.emplace(ResourceKey{ResourceKind::rs485, port.id}, Declaration{true, port.required, port.adapter,
            ResourceSelector{ResourceSelectorKind::device_path, port.device}, "/rs485_ports/" + std::to_string(i)});
    }
    for (std::size_t i = 0; i < inventory.ethernet_ports.size(); ++i) {
        const auto& port = inventory.ethernet_ports[i];
        const auto kind = port.selector_kind == SelectorKind::interface_name ? ResourceSelectorKind::interface_name :
            port.selector_kind == SelectorKind::mac_address ? ResourceSelectorKind::mac_address : ResourceSelectorKind::device_tree_path;
        const auto adapter = inventory.environment == Environment::production ? linux_ethernet_adapter : "mock_ethernet";
        result.emplace(ResourceKey{ResourceKind::ethernet, port.id}, Declaration{true, port.required, std::string(adapter),
            ResourceSelector{kind, port.selector}, "/ethernet_ports/" + std::to_string(i)});
    }
    for (const auto& item : inventory.peripherals) {
        const auto kind = peripheral_kind_from_name(item.kind);
        if (!kind) { return std::nullopt; }
        result.emplace(ResourceKey{*kind, {}}, Declaration{item.present, item.required,
            item.adapter, item.device.empty() ? std::nullopt :
                std::optional(ResourceSelector{ResourceSelectorKind::device_path, item.device}), "/" + item.kind});
    }
    return result;
}

bool valid_physical_id(const PhysicalResourceId& identity, ResourceKind kind, bool production) {
    const std::string_view prefix = production ? (kind == ResourceKind::rs485 ? "linux:uart:" : "linux:ethernet:") :
        kind == ResourceKind::rs485 ? "mock:rs485:" : "mock:ethernet:";
    const auto& value = identity.value;
    return (kind == ResourceKind::rs485 || kind == ResourceKind::ethernet) && value.size() <= 128 &&
        value.size() > prefix.size() && value.starts_with(prefix) &&
        std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == ':' || c == '_' || c == '-' || c == '.';
        });
}

bool valid_linux_binding(const ResourceBinding& binding) {
    if (binding.key.kind == ResourceKind::rs485) {
        const auto& uart = binding.linux_uart;
        return binding.adapter == linux_uart_adapter && binding.provenance == SimulationProvenance::none &&
            !binding.simulated_link && !binding.linux_ethernet && uart && uart->node_inode &&
            uart->parent_inode && uart->character_device && uart->physical_id() == binding.physical_id &&
            binding.selector.kind == ResourceSelectorKind::device_path;
    }
    if (binding.key.kind != ResourceKind::ethernet || binding.adapter != linux_ethernet_adapter ||
        binding.provenance != SimulationProvenance::none || binding.simulated_link || !binding.linux_ethernet ||
        binding.linux_uart ||
        (binding.selector.kind != ResourceSelectorKind::interface_name && binding.selector.kind != ResourceSelectorKind::mac_address)) {
        return false;
    }
    const auto& identity = *binding.linux_ethernet;
    if (!identity.namespace_inode || identity.interface_index <= 0 || identity.mac.size() != 17 ||
        identity.physical_id() != binding.physical_id ||
        (binding.selector.kind == ResourceSelectorKind::mac_address && binding.selector.value != identity.mac)) { return false; }
    for (std::size_t i = 0; i < identity.mac.size(); ++i) {
        const char c = identity.mac[i];
        if (i % 3 == 2 ? c != ':' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { return false; }
    }
    return true;
}

bool valid_mock_binding(const ResourceBinding& binding) {
    if (binding.linux_ethernet || binding.linux_uart || (binding.provenance != SimulationProvenance::inventory_model &&
                                  binding.provenance != SimulationProvenance::explicit_catalog)) { return false; }
    if (binding.key.kind == ResourceKind::rs485) { return binding.adapter == "mock_rs485" && !binding.simulated_link; }
    return binding.key.kind == ResourceKind::ethernet && binding.simulated_link &&
        (*binding.simulated_link == LinkState::unknown || *binding.simulated_link == LinkState::up ||
         *binding.simulated_link == LinkState::down);
}

bool valid_unresolved_reason(ResourceErrorCode code) {
    return code == ResourceErrorCode::adapter_not_supported || code == ResourceErrorCode::resource_not_found ||
        code == ResourceErrorCode::resource_ambiguous || code == ResourceErrorCode::resource_unavailable;
}
}  // namespace

HardwareRegistry::HardwareRegistry(std::shared_ptr<const HardwareProfile> profile, RegistryVersion version,
                                   const std::vector<ResourceResolution>& entries)
    : profile_(std::move(profile)), version_(version), entries_([&entries] {
        auto copy = entries;
        std::sort(copy.begin(), copy.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
        return copy;
    }()) {}

const ResourceResolution* HardwareRegistry::find(const ResourceKey& key) const noexcept {
    const auto found = std::lower_bound(entries_.begin(), entries_.end(), key,
        [](const auto& item, const auto& lookup) { return item.key < lookup; });
    return found != entries_.end() && found->key == key ? &*found : nullptr;
}
const ResourceResolution* HardwareRegistry::find_port(std::string_view id) const noexcept {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [id](const auto& item) {
        return (item.key.kind == ResourceKind::rs485 || item.key.kind == ResourceKind::ethernet) && item.key.id == id;
    });
    return found == entries_.end() ? nullptr : &*found;
}

RegistryBuildResult build_registry(std::shared_ptr<const HardwareProfile> profile,
                                  const ResolutionReport& report, RegistryVersion version, Environment environment) {
    if (!profile || profile->inventory().environment != environment) {
        return {nullptr, RegistryError::invalid_profile};
    }
    const bool production = environment == Environment::production;
    if (!version.epoch.valid() || version.generation != 1) { return {nullptr, RegistryError::registry_version_mismatch}; }
    const auto expected = declarations(profile->inventory());
    if (!expected) { return {nullptr, RegistryError::invalid_profile}; }
    if (report.batch_error || report.entries.size() != expected->size() || report.diagnostics.size() > 32) {
        return {nullptr, RegistryError::invalid_resolution};
    }
    std::set<ResourceKey> seen;
    std::set<PhysicalResourceId> physical;
    std::optional<std::uint64_t> context;
    std::optional<SimulationProvenance> provenance;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> network_namespace;
    bool required_missing = false;
    for (const auto& item : report.entries) {
        if (item.key.id.size() > 64 || item.adapter.size() > 32 || item.config_path.size() > 128 ||
            (item.selector && item.selector->value.size() > 256)) { return {nullptr, RegistryError::invalid_resolution}; }
        const auto declared = expected->find(item.key);
        if (declared == expected->end() || !seen.insert(item.key).second) { return {nullptr, RegistryError::invalid_resolution}; }
        const auto& wanted = declared->second;
        if (item.required != wanted.required || item.adapter != wanted.adapter || item.selector != wanted.selector ||
            item.config_path != wanted.path) { return {nullptr, RegistryError::invalid_resolution}; }
        if (item.reason == ResourceErrorCode::physical_resource_conflict) {
            return {nullptr, RegistryError::physical_resource_conflict};
        }
        if (item.observed_physical_id) {
            if (!valid_physical_id(*item.observed_physical_id, item.key.kind, production)) { return {nullptr, RegistryError::invalid_resolution}; }
            if (!physical.insert(*item.observed_physical_id).second) { return {nullptr, RegistryError::physical_resource_conflict}; }
        }
        switch (item.outcome) {
            case ResolutionOutcome::resolved: {
                if (!wanted.present || !item.binding || item.reason || !item.selector || !item.observed_physical_id) {
                    return {nullptr, RegistryError::invalid_resolution};
                }
                const auto& binding = *item.binding;
                if (binding.key != item.key || binding.adapter != item.adapter || binding.selector != *item.selector ||
                    binding.physical_id != *item.observed_physical_id || binding.backend_context_id == 0 ||
                    (context && *context != binding.backend_context_id) || (provenance && *provenance != binding.provenance) ||
                    !(production ? valid_linux_binding(binding) : valid_mock_binding(binding))) {
                    return {nullptr, RegistryError::invalid_resolution};
                }
                context = binding.backend_context_id;
                provenance = binding.provenance;
                if (binding.linux_ethernet) {
                    const auto& identity = *binding.linux_ethernet;
                    const auto scope = std::pair{identity.namespace_device, identity.namespace_inode};
                    if (network_namespace && *network_namespace != scope) { return {nullptr, RegistryError::invalid_resolution}; }
                    network_namespace = scope;
                }
                break;
            }
            case ResolutionOutcome::unresolved:
                if (!wanted.present || item.binding || !item.reason || !valid_unresolved_reason(*item.reason) ||
                    (item.observed_physical_id && item.reason != ResourceErrorCode::resource_unavailable) ||
                    (item.reason == ResourceErrorCode::resource_unavailable && !item.observed_physical_id &&
                     !(production && item.key.kind == ResourceKind::rs485))) {
                    return {nullptr, RegistryError::invalid_resolution};
                }
                required_missing = required_missing || item.required;
                break;
            case ResolutionOutcome::not_declared:
                if (wanted.present || item.required || item.reason || item.binding || item.observed_physical_id) {
                    return {nullptr, RegistryError::invalid_resolution};
                }
                break;
            default: return {nullptr, RegistryError::invalid_resolution};
        }
    }
    if (required_missing) { return {nullptr, RegistryError::required_resource_unavailable}; }
    return {std::shared_ptr<const HardwareRegistry>(new HardwareRegistry(std::move(profile), version, report.entries)), std::nullopt};
}

}  // namespace sbk::edge::domain
