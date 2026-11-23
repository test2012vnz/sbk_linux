#include "mock_resource_internal.hpp"

#include <map>
#include <utility>

namespace sbk::edge::platform::mock {
namespace {
using namespace domain;

ResourceKind peripheral_kind(const std::string& kind) {
    if (kind == "wifi") { return ResourceKind::wifi; }
    if (kind == "bluetooth") { return ResourceKind::bluetooth; }
    if (kind == "cellular") { return ResourceKind::cellular; }
    if (kind == "rtc") { return ResourceKind::rtc; }
    return ResourceKind::watchdog;  // inventory_error already validates the closed set.
}

void resolve_entry(ResourceResolution& entry, const detail::CatalogState& state) {
    if (entry.outcome == ResolutionOutcome::not_declared) { return; }
    if ((entry.key.kind != ResourceKind::rs485 && entry.key.kind != ResourceKind::ethernet) ||
        (entry.key.kind == ResourceKind::rs485 && entry.adapter != "mock_rs485")) {
        entry.reason = ResourceErrorCode::adapter_not_supported;
        return;
    }
    const MockResourceDefinition* match = nullptr;
    for (const auto& definition : state.resources) {
        if (definition.kind != entry.key.kind) { continue; }
        for (const auto& selector : definition.selectors) {
            if (entry.selector == selector) {
                if (match) { entry.reason = ResourceErrorCode::resource_ambiguous; return; }
                match = &definition;
            }
        }
    }
    if (!match) { entry.reason = ResourceErrorCode::resource_not_found; return; }
    entry.observed_physical_id = match->physical_id;
    if (!match->available) { entry.reason = ResourceErrorCode::resource_unavailable; return; }
    entry.outcome = ResolutionOutcome::resolved;
    entry.binding = ResourceBinding{entry.key, *entry.selector, entry.adapter, match->physical_id,
        state.context_id, state.provenance,
        entry.key.kind == ResourceKind::ethernet ? std::optional(match->link_state) : std::nullopt};
}
}  // namespace

MockResourceResolver::MockResourceResolver(std::shared_ptr<const MockResourceCatalog> catalog)
    : catalog_(std::move(catalog)) {}

domain::ResolutionReport MockResourceResolver::resolve(const domain::HardwareInventory& inventory,
                                                     const ResourceOperation& operation) const {
    if (const auto error = operation.interruption()) { return detail::batch_failure(*error); }
    if (!catalog_) { return detail::batch_failure(ResourceErrorCode::resolution_contract_violation); }
    if (const auto error = detail::inventory_error(inventory)) { return detail::batch_failure(*error); }
    ResolutionReport report;
    report.entries.reserve(inventory.rs485_ports.size() + inventory.ethernet_ports.size() + inventory.peripherals.size());
    for (std::size_t i = 0; i < inventory.rs485_ports.size(); ++i) {
        const auto& port = inventory.rs485_ports[i];
        ResourceResolution entry;
        entry.key = {ResourceKind::rs485, port.id};
        entry.required = port.required;
        entry.adapter = port.adapter;
        entry.selector = ResourceSelector{ResourceSelectorKind::device_path, port.device};
        entry.config_path = "/rs485_ports/" + std::to_string(i);
        report.entries.push_back(std::move(entry));
    }
    for (std::size_t i = 0; i < inventory.ethernet_ports.size(); ++i) {
        const auto& port = inventory.ethernet_ports[i];
        const auto kind = port.selector_kind == SelectorKind::interface_name ? ResourceSelectorKind::interface_name :
            port.selector_kind == SelectorKind::mac_address ? ResourceSelectorKind::mac_address : ResourceSelectorKind::device_tree_path;
        ResourceResolution entry;
        entry.key = {ResourceKind::ethernet, port.id};
        entry.required = port.required;
        entry.adapter = "mock_ethernet";  // Selected only by the explicit lab backend, not a new schema field.
        entry.selector = ResourceSelector{kind, port.selector};
        if (!detail::normalize_selector(*entry.selector)) {
            return detail::batch_failure(ResourceErrorCode::resolution_contract_violation);
        }
        entry.config_path = "/ethernet_ports/" + std::to_string(i);
        report.entries.push_back(std::move(entry));
    }
    for (const auto& peripheral : inventory.peripherals) {
        ResourceResolution entry;
        entry.key = {peripheral_kind(peripheral.kind), {}};
        entry.required = peripheral.required;
        entry.adapter = peripheral.adapter;
        if (!peripheral.device.empty()) {
            entry.selector = ResourceSelector{ResourceSelectorKind::device_path, peripheral.device};
        }
        entry.outcome = peripheral.present ? ResolutionOutcome::unresolved : ResolutionOutcome::not_declared;
        entry.config_path = "/" + peripheral.kind;
        report.entries.push_back(std::move(entry));
    }
    for (auto& entry : report.entries) {
        if (const auto error = operation.interruption()) { return detail::batch_failure(*error); }
        resolve_entry(entry, *catalog_->state_);
    }
    std::map<PhysicalResourceId, std::vector<std::size_t>> bindings;
    for (std::size_t i = 0; i < report.entries.size(); ++i) {
        if (report.entries[i].observed_physical_id) {
            bindings[*report.entries[i].observed_physical_id].push_back(i);
        }
    }
    for (const auto& [identity, indices] : bindings) {
        (void)identity;
        if (indices.size() < 2) { continue; }
        for (const auto index : indices) {
            auto& entry = report.entries[index];
            entry.outcome = ResolutionOutcome::unresolved;
            entry.reason = ResourceErrorCode::physical_resource_conflict;
            entry.binding.reset();
        }
    }
    detail::finish_report(report);
    if (const auto error = operation.interruption()) { return detail::batch_failure(*error); }
    return report;
}

}  // namespace sbk::edge::platform::mock
