#include "mock_resource_internal.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <string_view>
#include <utility>

namespace sbk::edge::platform::mock {
namespace {
using namespace domain;
std::atomic<std::uint64_t> next_context{1};

std::optional<std::uint64_t> allocate_context() noexcept {
    auto current = next_context.load(std::memory_order_relaxed);
    while (current != std::numeric_limits<std::uint64_t>::max()) {
        if (next_context.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) {
            return current;
        }
    }
    return std::nullopt;
}

bool ascii_letter(char value) noexcept {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}
bool ascii_digit(char value) noexcept { return value >= '0' && value <= '9'; }
bool canonical_path(std::string_view value) {
    if (value.empty() || value.front() != '/' || value.back() == '/' || value.find("//") != value.npos) {
        return false;
    }
    std::size_t start = 1;
    while (start < value.size()) {
        const auto end = value.find('/', start);
        const auto part = value.substr(start, end == value.npos ? value.size() - start : end - start);
        if (part == "." || part == "..") { return false; }
        if (end == value.npos) { break; }
        start = end + 1;
    }
    return true;
}
bool valid_adapter(const std::string& value) {
    return !value.empty() && value.size() <= 32 && value.front() >= 'a' && value.front() <= 'z' &&
        std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || ascii_digit(c) || c == '_';
        });
}

CatalogBuildResult catalog_failure(ResourceErrorCode code) {
    return {nullptr, {detail::diagnostic(code, ResourceStage::resolution)}};
}
}  // namespace

namespace detail {
bool valid_port_id(const std::string& id) noexcept {
    return !id.empty() && id.size() <= 64 && id.front() >= 'a' && id.front() <= 'z' &&
        std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || ascii_digit(c) || c == '_' || c == '-';
        });
}

bool selector_matches_kind(ResourceKind kind, ResourceSelectorKind selector) noexcept {
    if (kind == ResourceKind::rs485) { return selector == ResourceSelectorKind::device_path; }
    if (kind == ResourceKind::ethernet) {
        return selector == ResourceSelectorKind::interface_name ||
            selector == ResourceSelectorKind::mac_address || selector == ResourceSelectorKind::device_tree_path;
    }
    return false;
}

bool normalize_selector(ResourceSelector& selector) {
    auto& value = selector.value;
    if (value.empty() || value.size() > 256) { return false; }
    switch (selector.kind) {
        case ResourceSelectorKind::device_path:
        case ResourceSelectorKind::device_tree_path: {
            if (!canonical_path(value)) { return false; }
            if (selector.kind == ResourceSelectorKind::device_path && !value.starts_with("/dev/")) {
                return false;
            }
            const std::string_view punctuation = selector.kind == ResourceSelectorKind::device_path
                ? "/_.:+@-" : "/_.@,+:-";
            return std::all_of(value.begin(), value.end(), [punctuation](char c) {
                return ascii_letter(c) || ascii_digit(c) || punctuation.find(c) != punctuation.npos;
            });
        }
        case ResourceSelectorKind::interface_name:
            return value.size() <= 15 && std::all_of(value.begin(), value.end(), [](char c) {
                return ascii_letter(c) || ascii_digit(c) || c == '_' || c == '.' || c == '-';
            });
        case ResourceSelectorKind::mac_address:
            if (value.size() != 17) { return false; }
            for (std::size_t i = 0; i < value.size(); ++i) {
                auto& c = value[i];
                if (i % 3 == 2) {
                    if (c != ':') { return false; }
                } else {
                    if (c >= 'A' && c <= 'F') { c = static_cast<char>(c - 'A' + 'a'); }
                    if (!ascii_digit(c) && !(c >= 'a' && c <= 'f')) { return false; }
                }
            }
            return true;
    }
    return false;
}

std::optional<ResourceErrorCode> inventory_error(const HardwareInventory& inventory) {
    if (inventory.environment != Environment::lab) { return ResourceErrorCode::lab_environment_required; }
    if (inventory.schema_version != 1 || !valid_port_id(inventory.profile_id) ||
        inventory.profile_revision == 0 || inventory.board.model.empty() || inventory.board.model.size() > 128 ||
        inventory.board.revision.empty() || inventory.board.revision.size() > 32 ||
        !valid_port_id(inventory.board.update_platform_id) || inventory.rs485_ports.size() > 64 ||
        inventory.ethernet_ports.size() > 64 || inventory.peripherals.size() != 5 ||
        inventory.resource_limits.max_configured_devices < 1 || inventory.resource_limits.max_configured_devices > 10000 ||
        inventory.resource_limits.max_tcp_connections < 1 || inventory.resource_limits.max_tcp_connections > 512 ||
        inventory.resource_limits.max_pending_control_requests < 1 || inventory.resource_limits.max_pending_control_requests > 4096) {
        return ResourceErrorCode::resolution_contract_violation;
    }
    std::set<std::string> ids;
    std::set<ResourceSelector> selectors;
    for (const auto& port : inventory.rs485_ports) {
        if (port.device.size() > 256) { return ResourceErrorCode::resolution_contract_violation; }
        ResourceSelector selector{ResourceSelectorKind::device_path, port.device};
        if (!valid_port_id(port.id) || !ids.insert(port.id).second || !valid_adapter(port.adapter) ||
            !normalize_selector(selector) || !selectors.insert(selector).second ||
            port.direction_backend.size() > 32 ||
            (port.adapter == "mock_rs485" && port.direction_backend != "mock") ||
            (port.adapter == "linux_termios" && port.direction_backend != "kernel_rs485")) {
            return ResourceErrorCode::resolution_contract_violation;
        }
    }
    for (const auto& port : inventory.ethernet_ports) {
        if (port.selector.size() > 256) { return ResourceErrorCode::resolution_contract_violation; }
        ResourceSelectorKind kind{};
        switch (port.selector_kind) {
            case SelectorKind::interface_name: kind = ResourceSelectorKind::interface_name; break;
            case SelectorKind::mac_address: kind = ResourceSelectorKind::mac_address; break;
            case SelectorKind::device_tree_path: kind = ResourceSelectorKind::device_tree_path; break;
            default: return ResourceErrorCode::resolution_contract_violation;
        }
        ResourceSelector selector{kind, port.selector};
        if (!valid_port_id(port.id) || !ids.insert(port.id).second || !normalize_selector(selector) ||
            !selectors.insert(selector).second) { return ResourceErrorCode::resolution_contract_violation; }
    }
    std::set<std::string> peripherals;
    for (const auto& peripheral : inventory.peripherals) {
        if ((peripheral.kind != "wifi" && peripheral.kind != "bluetooth" && peripheral.kind != "cellular" &&
             peripheral.kind != "rtc" && peripheral.kind != "watchdog") ||
            !peripherals.insert(peripheral.kind).second || (!peripheral.present && peripheral.required) ||
            peripheral.adapter.size() > 32 || peripheral.device.size() > 256 || peripheral.allowed_modes.size() > 2 ||
            std::any_of(peripheral.allowed_modes.begin(), peripheral.allowed_modes.end(),
                [](const auto& mode) { return mode != "sta" && mode != "ap"; })) {
            return ResourceErrorCode::resolution_contract_violation;
        }
    }
    return std::nullopt;
}

ResourceDiagnostic diagnostic(ResourceErrorCode code, ResourceStage stage,
                              std::optional<ResourceKey> key, std::string path) {
    const char* message = "Resource operation failed.";
    switch (code) {
        case ResourceErrorCode::lab_environment_required: message = "An explicit lab hardware profile is required."; break;
        case ResourceErrorCode::adapter_not_supported: message = "Resource adapter is not supported by this mock backend."; break;
        case ResourceErrorCode::resource_not_found: message = "Selector does not match a catalog resource."; break;
        case ResourceErrorCode::resource_ambiguous: message = "Selector matches multiple physical catalog resources."; break;
        case ResourceErrorCode::physical_resource_conflict: message = "Multiple logical resources resolve to one physical resource."; break;
        case ResourceErrorCode::resolution_contract_violation: message = "Input, catalog or binding violates the resource contract."; break;
        case ResourceErrorCode::resource_initialization_failed: message = "Resource initialization failed or the resource is already owned."; break;
        case ResourceErrorCode::resource_deadline_exceeded: message = "Resource operation exceeded its monotonic deadline."; break;
        case ResourceErrorCode::resource_operation_cancelled: message = "Resource operation was cancelled."; break;
        case ResourceErrorCode::resource_unavailable: message = "The catalog resource is unavailable."; break;
    }
    return {code, stage, std::move(key), std::move(path), message};
}

ResolutionReport batch_failure(ResourceErrorCode code) {
    ResolutionReport report;
    report.batch_error = diagnostic(code, ResourceStage::resolution);
    finish_report(report);
    return report;
}

void finish_report(ResolutionReport& report) {
    std::sort(report.entries.begin(), report.entries.end(), [](const auto& left, const auto& right) {
        return left.key < right.key;
    });
    report.diagnostics.clear();
    if (report.batch_error) { report.diagnostics.push_back(*report.batch_error); }
    for (const auto& entry : report.entries) {
        if (entry.reason && report.diagnostics.size() < max_resource_diagnostics) {
            const auto stage = entry.reason == ResourceErrorCode::physical_resource_conflict
                ? ResourceStage::conflict_check : ResourceStage::resolution;
            report.diagnostics.push_back(diagnostic(*entry.reason, stage, entry.key, entry.config_path));
        }
    }
}
}  // namespace detail

MockResourceCatalog::MockResourceCatalog(std::shared_ptr<detail::CatalogState> state) : state_(std::move(state)) {}

CatalogBuildResult MockResourceCatalog::build(std::span<const MockResourceDefinition> definitions) {
    return build_catalog(definitions, SimulationProvenance::explicit_catalog);
}

CatalogBuildResult MockResourceCatalog::build_catalog(std::span<const MockResourceDefinition> definitions,
                                                     SimulationProvenance provenance) {
    if (definitions.size() > max_mock_resources) { return catalog_failure(ResourceErrorCode::resolution_contract_violation); }
    std::size_t selector_count = 0;
    for (const auto& definition : definitions) {
        if (definition.selectors.empty() || definition.selectors.size() > max_mock_selectors - selector_count ||
            definition.physical_id.value.size() > 128) {
            return catalog_failure(ResourceErrorCode::resolution_contract_violation);
        }
        selector_count += definition.selectors.size();
        for (const auto& selector : definition.selectors) {
            if (selector.value.size() > 256) { return catalog_failure(ResourceErrorCode::resolution_contract_violation); }
        }
    }
    // Copy, rather than move caller-owned storage: retained mutable aliases cannot
    // modify definitions after they have been validated and published.
    std::vector<MockResourceDefinition> copy(definitions.begin(), definitions.end());
    std::set<PhysicalResourceId> physical_ids;
    for (auto& definition : copy) {
        const auto prefix = definition.kind == ResourceKind::rs485 ? "mock:rs485:" : "mock:ethernet:";
        const auto& id = definition.physical_id.value;
        if ((definition.kind != ResourceKind::rs485 && definition.kind != ResourceKind::ethernet) ||
            !id.starts_with(prefix) || id.size() <= std::string_view(prefix).size() ||
            !std::all_of(id.begin(), id.end(), [](char c) {
                return ascii_letter(c) || ascii_digit(c) || c == ':' || c == '_' || c == '-' || c == '.';
            }) || !physical_ids.insert(definition.physical_id).second ||
            (definition.initialization_fault != InitializationFault::none &&
             definition.initialization_fault != InitializationFault::before_acquire &&
             definition.initialization_fault != InitializationFault::after_acquire) ||
            (definition.link_state != LinkState::unknown && definition.link_state != LinkState::up &&
             definition.link_state != LinkState::down) ||
            (definition.kind == ResourceKind::rs485 && definition.link_state != LinkState::unknown)) {
            return catalog_failure(ResourceErrorCode::resolution_contract_violation);
        }
        std::set<ResourceSelector> unique;
        for (auto& selector : definition.selectors) {
            if (!detail::selector_matches_kind(definition.kind, selector.kind) ||
                !detail::normalize_selector(selector) || !unique.insert(selector).second) {
                return catalog_failure(ResourceErrorCode::resolution_contract_violation);
            }
        }
        std::sort(definition.selectors.begin(), definition.selectors.end());
    }
    std::sort(copy.begin(), copy.end(), [](const auto& left, const auto& right) {
        return left.physical_id < right.physical_id;
    });
    const auto id = allocate_context();
    if (!id) { return catalog_failure(ResourceErrorCode::resolution_contract_violation); }
    auto state = std::make_shared<detail::CatalogState>(std::move(copy), provenance, *id);
    return {std::shared_ptr<const MockResourceCatalog>(new MockResourceCatalog(std::move(state))), {}};
}

CatalogBuildResult MockResourceCatalog::from_inventory(const HardwareInventory& inventory) {
    if (const auto error = detail::inventory_error(inventory)) { return catalog_failure(*error); }
    std::set<ResourceSelector> serial_selectors;
    std::set<ResourceSelector> ethernet_selectors;
    for (const auto& port : inventory.rs485_ports) {
        if (port.adapter == "mock_rs485") {
            serial_selectors.insert({ResourceSelectorKind::device_path, port.device});
        }
    }
    for (const auto& port : inventory.ethernet_ports) {
        const auto kind = port.selector_kind == SelectorKind::interface_name ? ResourceSelectorKind::interface_name :
            port.selector_kind == SelectorKind::mac_address ? ResourceSelectorKind::mac_address :
            ResourceSelectorKind::device_tree_path;
        ResourceSelector selector{kind, port.selector};
        if (!detail::normalize_selector(selector)) { return catalog_failure(ResourceErrorCode::resolution_contract_violation); }
        ethernet_selectors.insert(std::move(selector));
    }
    std::vector<MockResourceDefinition> definitions;
    for (const auto& selector : serial_selectors) {
        definitions.push_back({ResourceKind::rs485,
            {"mock:rs485:resource-" + std::to_string(definitions.size() + 1)}, {selector}});
    }
    std::size_t index = 0;
    for (const auto& selector : ethernet_selectors) {
        definitions.push_back({ResourceKind::ethernet,
            {"mock:ethernet:resource-" + std::to_string(++index)}, {selector}});
    }
    return build_catalog(definitions, SimulationProvenance::inventory_model);
}

std::span<const MockResourceDefinition> MockResourceCatalog::resources() const noexcept { return state_->resources; }

std::size_t MockResourceCatalog::active_lease_count() const noexcept {
    std::size_t count = 0;
    for (std::size_t i = 0; i < state_->resources.size(); ++i) {
        if (state_->leased[i].load(std::memory_order_acquire)) { ++count; }
    }
    return count;
}

}  // namespace sbk::edge::platform::mock
