#pragma once

#include <sbk_edge/ipc/query.hpp>

#include <memory>
#include <string>

namespace sbk::edge::manager::web {

struct CapabilitiesResponse {
    int status{503};
    std::string body;
};
enum class CapabilitiesSource { simulated = 1, linux_observer = 2, production_runtime = 3, production_uart = 4 };
[[nodiscard]] CapabilitiesSource capabilities_source(const ipc::QueryClientOptions&) noexcept;

// The caller establishes IPC auth/session admission. Projection checks DTO,
// clock identity/age and resource usability again at the time of each read.
[[nodiscard]] CapabilitiesResponse project_capabilities(const ipc::Message& message,
    const platform::linux::HostClockSample& now, ipc::ResourceProfile profile,
    CapabilitiesSource source = CapabilitiesSource::simulated);
[[nodiscard]] CapabilitiesResponse capabilities_unavailable(const char* reason,
    CapabilitiesSource source = CapabilitiesSource::simulated);

// One query-only client and one poll worker per Manager composition. HTTP code
// only calls read(), which pins immutable data and performs no device or IPC I/O.
class HardwareCapabilities final {
public:
    explicit HardwareCapabilities(ipc::QueryClientOptions options);
    ~HardwareCapabilities();
    HardwareCapabilities(const HardwareCapabilities&) = delete;
    HardwareCapabilities& operator=(const HardwareCapabilities&) = delete;
    [[nodiscard]] CapabilitiesResponse read();
    void stop() noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::manager::web
