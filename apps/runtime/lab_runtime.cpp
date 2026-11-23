#include <sbk_edge/runtime/lab_runtime.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>

#include <utility>

namespace sbk::edge::runtime {
namespace {
using namespace domain;
using namespace platform;

class LabBackend final : public RuntimeBackend {
public:
    explicit LabBackend(LabRuntimeDependencies dependencies)
        : catalog_(std::move(dependencies.catalog)), resources_(std::move(dependencies.resources)),
          probe_(std::move(dependencies.probe)) {}
    RuntimePreparation prepare(const HardwareProfile& profile, const ResourceOperation& operation) const override {
        if (profile.inventory().environment != Environment::lab) {
            return {{}, {}, {}, RuntimeFailure{RuntimeError::lab_required, {}, {}}};
        }
        auto catalog = catalog_;
        if (!catalog) {
            auto modeled = mock::MockResourceCatalog::from_inventory(profile.inventory());
            if (!modeled.valid()) { return {{}, {}, {}, RuntimeFailure{RuntimeError::resolution_failed, {}, {}}}; }
            catalog = std::move(modeled.catalog);
        }
        auto report = mock::MockResourceResolver(catalog).resolve(profile.inventory(), operation);
        // A rejected report never needs owners or probes. The core retains its
        // bounded diagnostic/error projection and startup interruption policy.
        if (!report.resolution_allowed()) { return {std::move(report), {}, {}, {}}; }
        auto resources = resources_ ? resources_ : std::make_shared<mock::MockResourceFactory>(catalog);
        auto probe = probe_ ? probe_ : std::make_shared<mock::MockResourceProbe>(catalog);
        return {std::move(report), std::move(resources), std::move(probe), {}};
    }
private:
    const std::shared_ptr<const mock::MockResourceCatalog> catalog_;
    const std::shared_ptr<const ResourceFactory> resources_;
    const std::shared_ptr<const ResourceProbe> probe_;
};

RuntimeCoreDependencies compose(LabRuntimeDependencies dependencies) {
    auto workers = std::move(dependencies.workers);
    auto epochs = dependencies.epochs ? std::move(dependencies.epochs) :
        std::make_shared<platform::linux::LinuxRuntimeEpochProvider>();
    auto backend = std::make_shared<LabBackend>(std::move(dependencies));
    return {std::move(backend), std::move(workers), std::move(epochs)};
}
}  // namespace

class LabRuntime::Impl {
public:
    Impl(LabRuntimePolicy policy, LabRuntimeDependencies dependencies) : core(policy, compose(std::move(dependencies))) {}
    RuntimeCore core;
};

LabRuntime::LabRuntime(LabRuntimePolicy policy, LabRuntimeDependencies dependencies)
    : impl_(std::make_unique<Impl>(policy, std::move(dependencies))) {}
LabRuntime::~LabRuntime() = default;
RuntimeStartResult LabRuntime::start(const std::filesystem::path& path, std::stop_token cancellation) {
    return impl_->core.start(path, cancellation);
}
RuntimeStartResult LabRuntime::start_profile(std::shared_ptr<const HardwareProfile> profile, std::stop_token cancellation) {
    return impl_->core.start_profile(std::move(profile), cancellation);
}
void LabRuntime::request_stop() noexcept { impl_->core.request_stop(); }
bool LabRuntime::stop() { return impl_->core.stop(); }
RuntimeLifecycle LabRuntime::lifecycle() const { return impl_->core.lifecycle(); }
RuntimeDiagnostics LabRuntime::diagnostics() const { return impl_->core.diagnostics(); }
std::shared_ptr<const HardwareViewEnvelope> LabRuntime::view() const noexcept { return impl_->core.view(); }
std::shared_ptr<const HardwareViewEnvelope> LabRuntime::view(RegistryVersion expected) const noexcept { return impl_->core.view(expected); }
ProbeEnqueueResult LabRuntime::request_probe(const ResourceKey& key, MonotonicTime deadline) {
    return impl_->core.request_probe(key, deadline);
}

}  // namespace sbk::edge::runtime
