#pragma once
#include <sbk_edge/ipc/codec.hpp>
#include <sbk_edge/ipc/compatibility.hpp>
#include "../internal/value_validation.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace sbk::edge::ipc::detail {
template<class T> Result<T> fail(CodecError error) { return {std::nullopt, error}; }
inline bool identifier(std::string_view value, bool dotted = false) {
    return !value.empty() && value.size() <= limits::text_id && value.front() >= 'a' && value.front() <= 'z' &&
        std::all_of(value.begin(), value.end(), [dotted](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || (dotted && c == '.');
        });
}
inline bool clock_valid(const ClockIdentity& clock) {
    return clock.mode == ClockMode::time_namespace ? clock.namespace_device && clock.namespace_inode && *clock.namespace_inode != 0 :
        clock.mode == ClockMode::host_boot_only && !clock.namespace_device && !clock.namespace_inode;
}
inline bool lab_valid(const LabState& state) { return state.simulated && !state.resources_verified && !state.ready_for_control; }
template<class T> std::span<const std::pair<T, int>> enum_values();
#define SBK_IPC_ENUM(TYPE, ...) \
template<> inline std::span<const std::pair<TYPE, int>> enum_values<TYPE>() { \
    static constexpr std::array values{__VA_ARGS__}; return values; }
#define SBK_IPC_VALUE(TYPE, VALUE, NUMBER) std::pair{TYPE::VALUE, NUMBER}
SBK_IPC_ENUM(domain::ResourceKind,
    SBK_IPC_VALUE(domain::ResourceKind, rs485, 1), SBK_IPC_VALUE(domain::ResourceKind, ethernet, 2),
    SBK_IPC_VALUE(domain::ResourceKind, wifi, 3), SBK_IPC_VALUE(domain::ResourceKind, bluetooth, 4),
    SBK_IPC_VALUE(domain::ResourceKind, cellular, 5), SBK_IPC_VALUE(domain::ResourceKind, rtc, 6),
    SBK_IPC_VALUE(domain::ResourceKind, watchdog, 7))
SBK_IPC_ENUM(domain::ResolutionOutcome,
    SBK_IPC_VALUE(domain::ResolutionOutcome, resolved, 1), SBK_IPC_VALUE(domain::ResolutionOutcome, unresolved, 2),
    SBK_IPC_VALUE(domain::ResolutionOutcome, not_declared, 3))
SBK_IPC_ENUM(domain::Availability,
    SBK_IPC_VALUE(domain::Availability, unknown, 1), SBK_IPC_VALUE(domain::Availability, available, 2),
    SBK_IPC_VALUE(domain::Availability, unavailable, 3), SBK_IPC_VALUE(domain::Availability, not_applicable, 4))
SBK_IPC_ENUM(domain::ResourceHealth,
    SBK_IPC_VALUE(domain::ResourceHealth, not_started, 1), SBK_IPC_VALUE(domain::ResourceHealth, starting, 2),
    SBK_IPC_VALUE(domain::ResourceHealth, healthy, 3), SBK_IPC_VALUE(domain::ResourceHealth, degraded, 4),
    SBK_IPC_VALUE(domain::ResourceHealth, failed, 5), SBK_IPC_VALUE(domain::ResourceHealth, stopped, 6),
    SBK_IPC_VALUE(domain::ResourceHealth, not_applicable, 7))
SBK_IPC_ENUM(domain::RuntimeLifecycle,
    SBK_IPC_VALUE(domain::RuntimeLifecycle, created, 1), SBK_IPC_VALUE(domain::RuntimeLifecycle, starting, 2),
    SBK_IPC_VALUE(domain::RuntimeLifecycle, running, 3), SBK_IPC_VALUE(domain::RuntimeLifecycle, degraded, 4),
    SBK_IPC_VALUE(domain::RuntimeLifecycle, stopping, 5), SBK_IPC_VALUE(domain::RuntimeLifecycle, stopped, 6),
    SBK_IPC_VALUE(domain::RuntimeLifecycle, failed, 7))
SBK_IPC_ENUM(domain::LinkState,
    SBK_IPC_VALUE(domain::LinkState, unknown, 1), SBK_IPC_VALUE(domain::LinkState, up, 2), SBK_IPC_VALUE(domain::LinkState, down, 3))
SBK_IPC_ENUM(domain::ResourceErrorCode,
    SBK_IPC_VALUE(domain::ResourceErrorCode, lab_environment_required, 1), SBK_IPC_VALUE(domain::ResourceErrorCode, adapter_not_supported, 2),
    SBK_IPC_VALUE(domain::ResourceErrorCode, resource_not_found, 3), SBK_IPC_VALUE(domain::ResourceErrorCode, resource_ambiguous, 4),
    SBK_IPC_VALUE(domain::ResourceErrorCode, physical_resource_conflict, 5), SBK_IPC_VALUE(domain::ResourceErrorCode, resolution_contract_violation, 6),
    SBK_IPC_VALUE(domain::ResourceErrorCode, resource_initialization_failed, 7), SBK_IPC_VALUE(domain::ResourceErrorCode, resource_deadline_exceeded, 8),
    SBK_IPC_VALUE(domain::ResourceErrorCode, resource_operation_cancelled, 9), SBK_IPC_VALUE(domain::ResourceErrorCode, resource_unavailable, 10))
#undef SBK_IPC_ENUM
#undef SBK_IPC_VALUE
template<class T> std::optional<int> to_wire(T value) {
    for (const auto& [domain_value, wire_value] : enum_values<T>()) { if (value == domain_value) { return wire_value; } }
    return std::nullopt;
}
template<class T> std::optional<T> from_wire(int value) {
    for (const auto& [domain_value, wire_value] : enum_values<T>()) { if (value == wire_value) { return domain_value; } }
    return std::nullopt;
}
inline bool key_valid(const domain::ResourceKey& key) {
    return to_wire(key.kind) && ((key.kind == domain::ResourceKind::rs485 || key.kind == domain::ResourceKind::ethernet) ?
        identifier(key.id) : key.id.empty());
}
inline bool reason_valid(const std::optional<domain::ResourceErrorCode>& value) { return !value || to_wire(*value).has_value(); }
[[nodiscard]] bool snapshot_valid(const Snapshot& snapshot, bool production_uart = false);
[[nodiscard]] bool service_valid(const ServiceStatus& status);
[[nodiscard]] std::optional<CodecError> validate_payload(const Header&, const Payload&, Channel) noexcept;
}  // namespace sbk::edge::ipc::detail
