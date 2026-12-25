#pragma once

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::domain {

enum class ResourceKind { rs485, ethernet, wifi, bluetooth, cellular, rtc, watchdog };

[[nodiscard]] constexpr std::optional<ResourceKind> peripheral_kind_from_name(std::string_view name) noexcept {
    if (name == "wifi") { return ResourceKind::wifi; }
    if (name == "bluetooth") { return ResourceKind::bluetooth; }
    if (name == "cellular") { return ResourceKind::cellular; }
    if (name == "rtc") { return ResourceKind::rtc; }
    if (name == "watchdog") { return ResourceKind::watchdog; }
    return std::nullopt;
}
enum class ResourceSelectorKind { device_path, interface_name, mac_address, device_tree_path };
enum class ResolutionOutcome { resolved, unresolved, not_declared };
enum class SimulationProvenance { inventory_model, explicit_catalog, none };
enum class LinkState { unknown, up, down };
enum class ResourceStage { validation, resolution, conflict_check, initialization, runtime, shutdown };
enum class ResourceErrorCode {
    lab_environment_required,
    adapter_not_supported,
    resource_not_found,
    resource_ambiguous,
    physical_resource_conflict,
    resolution_contract_violation,
    resource_initialization_failed,
    resource_deadline_exceeded,
    resource_operation_cancelled,
    resource_unavailable
};

[[nodiscard]] constexpr const char* resource_error_code_name(ResourceErrorCode code) noexcept {
    switch (code) {
        case ResourceErrorCode::lab_environment_required: return "lab_environment_required";
        case ResourceErrorCode::adapter_not_supported: return "adapter_not_supported";
        case ResourceErrorCode::resource_not_found: return "resource_not_found";
        case ResourceErrorCode::resource_ambiguous: return "resource_ambiguous";
        case ResourceErrorCode::physical_resource_conflict: return "physical_resource_conflict";
        case ResourceErrorCode::resolution_contract_violation: return "resolution_contract_violation";
        case ResourceErrorCode::resource_initialization_failed: return "resource_initialization_failed";
        case ResourceErrorCode::resource_deadline_exceeded: return "resource_deadline_exceeded";
        case ResourceErrorCode::resource_operation_cancelled: return "resource_operation_cancelled";
        case ResourceErrorCode::resource_unavailable: return "resource_unavailable";
    }
    return "unknown";
}

[[nodiscard]] constexpr const char* simulation_provenance_name(SimulationProvenance value) noexcept {
    switch (value) {
        case SimulationProvenance::inventory_model: return "simulated_from_inventory";
        case SimulationProvenance::explicit_catalog: return "simulated_catalog";
        case SimulationProvenance::none: return "not_simulated";
    }
    return "unknown";
}

// Port IDs are globally unique across RS485/Ethernet. Singleton keys use an empty ID
// and a distinct kind, so a port named "rtc" cannot collide with the RTC peripheral.
struct ResourceKey {
    ResourceKind kind{};
    std::string id;
    auto operator<=>(const ResourceKey&) const = default;
};

struct ResourceSelector {
    ResourceSelectorKind kind{};
    std::string value;
    auto operator<=>(const ResourceSelector&) const = default;
};

struct PhysicalResourceId {
    std::string value;
    auto operator<=>(const PhysicalResourceId&) const = default;
};

inline constexpr std::string_view linux_ethernet_adapter = "linux_ethernet";
inline constexpr std::string_view linux_uart_adapter = "linux_termios";

struct LinuxUartIdentity {
    std::uint64_t node_device{}, node_inode{}, character_device{}, parent_device{}, parent_inode{};
    bool operator==(const LinuxUartIdentity&) const = default;

    [[nodiscard]] PhysicalResourceId physical_id() const {
        return {"linux:uart:" + std::to_string(character_device)};
    }
};

struct LinuxEthernetIdentity {
    std::uint64_t namespace_device{}, namespace_inode{};
    int interface_index{};
    std::string mac;
    bool operator==(const LinuxEthernetIdentity&) const = default;

    [[nodiscard]] PhysicalResourceId physical_id() const {
        return {"linux:ethernet:" + std::to_string(namespace_device) + ":" +
                std::to_string(namespace_inode) + ":" + std::to_string(interface_index)};
    }
};

struct EthernetObservation {
    bool admin_up{};
    LinkState carrier{LinkState::unknown};
    bool operator==(const EthernetObservation&) const = default;
};

// Context IDs are process-local catalog instance identifiers, not runtime epochs,
// trusted board identities or permissions. Bindings contain values, never handles.
struct ResourceBinding {
    ResourceKey key;
    ResourceSelector selector;
    std::string adapter;
    PhysicalResourceId physical_id;
    std::uint64_t backend_context_id{};
    SimulationProvenance provenance{SimulationProvenance::explicit_catalog};
    std::optional<LinkState> simulated_link;
    std::optional<LinuxEthernetIdentity> linux_ethernet{};
    std::optional<LinuxUartIdentity> linux_uart{};
};

struct ResourceResolution {
    ResourceKey key;
    bool required{};
    std::string adapter;
    std::optional<ResourceSelector> selector;
    ResolutionOutcome outcome{ResolutionOutcome::unresolved};
    // Preserve known identity even when the matched resource is unavailable, so
    // aliases still participate in conflict checks without granting a binding.
    std::optional<PhysicalResourceId> observed_physical_id;
    std::optional<ResourceBinding> binding;
    std::optional<ResourceErrorCode> reason;
    std::string config_path;
};

struct ResourceDiagnostic {
    ResourceErrorCode code{};
    ResourceStage stage{ResourceStage::resolution};
    std::optional<ResourceKey> resource_key;
    std::string path;
    std::string message;
};

struct ResolutionReport {
    std::vector<ResourceResolution> entries;
    // Fatal batch errors (invalid input/cancellation/deadline) invalidate all entries.
    std::optional<ResourceDiagnostic> batch_error;
    std::vector<ResourceDiagnostic> diagnostics;

    [[nodiscard]] std::size_t diagnostic_total() const noexcept {
        return static_cast<std::size_t>(std::count_if(entries.begin(), entries.end(),
            [](const auto& entry) { return entry.reason.has_value(); })) +
            (batch_error ? 1U : 0U);
    }
    [[nodiscard]] bool diagnostics_truncated() const noexcept {
        return diagnostic_total() > diagnostics.size();
    }
    // Resolution eligibility only; does not assert initialization or runtime health.
    [[nodiscard]] bool resolution_allowed() const noexcept {
        if (batch_error) { return false; }
        for (const auto& entry : entries) {
            if (entry.reason == ResourceErrorCode::physical_resource_conflict ||
                entry.reason == ResourceErrorCode::resolution_contract_violation) { return false; }
            switch (entry.outcome) {
                case ResolutionOutcome::resolved:
                    if (!entry.binding || entry.reason || entry.binding->key != entry.key ||
                        entry.binding->physical_id.value.empty() || entry.binding->backend_context_id == 0) {
                        return false;
                    }
                    break;
                case ResolutionOutcome::unresolved:
                    if (entry.required || !entry.reason || entry.binding) { return false; }
                    break;
                case ResolutionOutcome::not_declared:
                    if (entry.required || entry.reason || entry.binding) { return false; }
                    break;
                default: return false;
            }
        }
        return true;
    }
};

}  // namespace sbk::edge::domain
