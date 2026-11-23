#pragma once

#include <sbk_edge/runtime/runtime_core.hpp>
#include <sbk_edge/platform/mock/mock_resource_backend.hpp>

namespace sbk::edge::runtime {

using LabRuntimePolicy = RuntimePolicy;
struct LabRuntimeDependencies {
    std::shared_ptr<const platform::mock::MockResourceCatalog> catalog;
    std::shared_ptr<const platform::ResourceFactory> resources;
    std::shared_ptr<const platform::ResourceProbe> probe;
    std::shared_ptr<const platform::ResourceWorkerFactory> workers;
    std::shared_ptr<const platform::RuntimeEpochProvider> epochs;
};

// One start attempt per instance. The executable will own one instance per
// process; tests may model independent process lifetimes with new instances.
class LabRuntime final {
public:
    explicit LabRuntime(LabRuntimePolicy policy = {}, LabRuntimeDependencies dependencies = {});
    ~LabRuntime();
    LabRuntime(const LabRuntime&) = delete;
    LabRuntime& operator=(const LabRuntime&) = delete;
    [[nodiscard]] RuntimeStartResult start(const std::filesystem::path& config, std::stop_token cancellation = {});
    [[nodiscard]] RuntimeStartResult start_profile(std::shared_ptr<const domain::HardwareProfile> profile,
                                                 std::stop_token cancellation = {});
    void request_stop() noexcept;
    [[nodiscard]] bool stop();
    [[nodiscard]] domain::RuntimeLifecycle lifecycle() const;
    [[nodiscard]] RuntimeDiagnostics diagnostics() const;
    [[nodiscard]] std::shared_ptr<const platform::HardwareViewEnvelope> view() const noexcept;
    [[nodiscard]] std::shared_ptr<const platform::HardwareViewEnvelope> view(domain::RegistryVersion expected) const noexcept;
    [[nodiscard]] platform::ProbeEnqueueResult request_probe(const domain::ResourceKey& key,
                                                           domain::MonotonicTime deadline);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::runtime
