#pragma once

#include <sbk_edge/config/polling_config.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/runtime/device_polling.hpp>

namespace sbk::edge::runtime {
class PollingApply final {
public:
    struct Report {
        std::uint64_t desired_revision{}, active_revision{}, applied{}, failures{}, recoveries{};
        bool restart_required{}, worker_failed{};
        bool manager_connected{}, config_current{}, polling_running{};
        ipc::Uuid config_epoch{}, config_generation{};
    };
    PollingApply(std::shared_ptr<const domain::HardwareProfile>, domain::RuntimeEpoch,
        std::shared_ptr<const config::PollingProfileCatalog>, std::vector<config::PollingPortBinding>,
        ipc::manager_config::ClientOptions);
    ~PollingApply();
    void tick(EvnTelemetrySlot&);
    void stop(EvnTelemetrySlot&) noexcept;
    [[nodiscard]] Report report() const noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::runtime
