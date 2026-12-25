#pragma once
#include <sbk_edge/ipc/types.hpp>

namespace sbk::edge::platform { class HardwareViewEnvelope; }
namespace sbk::edge::runtime { struct RuntimeDiagnostics; }
namespace sbk::edge::ipc {
struct CaptureSample {
    std::int64_t wire_before_ns{}, wire_after_ns{};
    domain::MonotonicTime domain_now;
    std::int64_t resource_max_age_ns{};
};
// Keep the immutable envelope pinned across this call. No registry pointers,
// selector/physical handle, raw diagnostics or credentials leave the adapter.
[[nodiscard]] Result<Snapshot> project_snapshot(const platform::HardwareViewEnvelope& view,
    const CaptureSample& sample, bool production_ports = false, bool production_uart = false) noexcept;
[[nodiscard]] Result<ServiceStatus> project_service_status(const runtime::RuntimeDiagnostics& diagnostics) noexcept;
}  // namespace sbk::edge::ipc
