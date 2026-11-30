#pragma once

#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/platform/hardware_registry_store.hpp>
#include <sbk_edge/platform/resource_worker.hpp>
#include <sbk_edge/platform/runtime_identity.hpp>

namespace sbk::edge::runtime {

struct RuntimePolicy {
    platform::WorkerPolicy worker;
    std::chrono::milliseconds startup_timeout{2000};
    std::chrono::milliseconds heartbeat_timeout{600};
    std::chrono::milliseconds monitor_interval{20};
    std::chrono::milliseconds shutdown_timeout{2000};
    std::size_t max_workers{128};
    config::HardwareCapacityProfile hardware_capacity{config::HardwareCapacityProfile::standard};
};
enum class RuntimeError {
    invalid_state, invalid_policy, profile_failed, lab_required, epoch_failed,
    resolution_failed, registry_failed, initialization_failed, startup_timeout,
    worker_failed, heartbeat_expired, publish_failed, cancelled, shutdown_timeout, internal_error,
    invalid_dependencies
};
struct RuntimeFailure {
    RuntimeError code{};
    std::optional<domain::ResourceKey> resource;
    std::optional<domain::ResourceErrorCode> detail;
};
struct RuntimeStartResult {
    bool started{false};
    std::optional<RuntimeFailure> failure;
    [[nodiscard]] bool successful() const noexcept { return started && !failure; }
};
struct RuntimeDiagnostics {
    domain::RuntimeLifecycle lifecycle{domain::RuntimeLifecycle::created};
    std::optional<RuntimeFailure> failure;
    std::optional<RuntimeFailure> cleanup_failure;
    // Conservative until registry/identity/control contracts support real I/O.
    bool simulated{true};
    bool resources_verified{false};
    bool ready_for_control{false};
    bool startup_finished{false};
    bool cleanup_complete{true};
    std::vector<platform::WorkerObservation> workers;
    std::vector<domain::Diagnostic> profile_errors;
};

struct RuntimePreparation {
    domain::ResolutionReport report;
    std::shared_ptr<const platform::ResourceFactory> resources;
    std::shared_ptr<const platform::ResourceProbe> probe;
    std::optional<RuntimeFailure> failure;
};
// Supplied by a trusted composition root, never loaded from a config path.
// Called once after profile validation, outside state locks. Respect the shared
// startup deadline/cancellation; preparation must not acquire resource owners.
class RuntimeBackend {
public:
    virtual ~RuntimeBackend() = default;
    [[nodiscard]] virtual RuntimePreparation prepare(const domain::HardwareProfile& profile,
        const platform::ResourceOperation& operation) const = 0;
};
struct RuntimeCoreDependencies {
    std::shared_ptr<const RuntimeBackend> backend;
    std::shared_ptr<const platform::ResourceWorkerFactory> workers;
    std::shared_ptr<const platform::RuntimeEpochProvider> epochs;
};

// One start attempt per instance. No default backend or OS epoch provider.
// The current registry builder still accepts lab bindings only.
class RuntimeCore final {
public:
    explicit RuntimeCore(RuntimePolicy policy, RuntimeCoreDependencies dependencies);
    ~RuntimeCore();
    RuntimeCore(const RuntimeCore&) = delete;
    RuntimeCore& operator=(const RuntimeCore&) = delete;
    [[nodiscard]] RuntimeStartResult start(const std::filesystem::path& config, std::stop_token cancellation = {});
    [[nodiscard]] RuntimeStartResult start_profile(std::shared_ptr<const domain::HardwareProfile> profile,
                                                 std::stop_token cancellation = {});
    void request_stop() noexcept;
    [[nodiscard]] bool stop();
    // Scalar observation under the state lock; does not inspect workers/views.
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
