#include <sbk_edge/runtime/production_runtime.hpp>
#include <sbk_edge/platform/linux/ethernet_resources.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>

namespace sbk::edge::runtime {
namespace {
class ProductionBackend final : public RuntimeBackend {
public:
    explicit ProductionBackend(bool observe_uart) : observe_uart_(observe_uart) {}
    RuntimePreparation prepare(const domain::HardwareProfile& profile,
                               const platform::ResourceOperation& operation) const override {
        if (profile.inventory().environment != domain::Environment::production) {
            return {{}, {}, {}, RuntimeFailure{RuntimeError::profile_failed, {}, {}}};
        }
        auto prepared = platform::linux::prepare_ethernet_resources(profile.inventory(), operation, observe_uart_);
        return {std::move(prepared.report), std::move(prepared.resources), std::move(prepared.probe), {}};
    }
private:
    const bool observe_uart_;
};
}

RuntimeCoreDependencies production_runtime_dependencies(bool observe_uart) {
    return {std::make_shared<ProductionBackend>(observe_uart), {},
        std::make_shared<platform::linux::LinuxRuntimeEpochProvider>(platform::linux::EntropyWaitMode::retry_until_deadline),
        domain::Environment::production};
}
}  // namespace sbk::edge::runtime
