#pragma once

#include <sbk_edge/config/polling_config.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/storage/file_config_store.hpp>
#include <sbk_edge/manager/factory_reset.hpp>
#include <sbk_edge/manager/config_owner.hpp>

#include <future>

namespace sbk::edge::manager {
// Manager-owned devices.json group. Disk work runs on its bounded serial worker.
class PollingConfigOwner final : public ipc::manager_config::Handler, public ResetParticipant {
public:
    PollingConfigOwner(std::unique_ptr<storage::FileConfigStore>,
        std::shared_ptr<const domain::HardwareProfile>, std::shared_ptr<const config::PollingProfileCatalog>,
        std::optional<std::string> factory_document = {}, bool maintenance_fenced = false,
        config::PollingFormat = config::PollingFormat::v1);
    ~PollingConfigOwner() override;
    [[nodiscard]] std::future<storage::StoreResult> save(std::string, std::optional<storage::ConfigVersion> expected);
    [[nodiscard]] std::future<OwnerResult> inspect_storage(std::chrono::steady_clock::time_point deadline,
        std::optional<storage::ConfigVersion> expected = {}, bool storage_inventory = false);
    [[nodiscard]] std::shared_ptr<const storage::FileConfigSnapshot> current() const noexcept;
    [[nodiscard]] ipc::manager_config::ApplyPhase phase() const noexcept;
    std::optional<ipc::manager_config::Payload> handle(const ipc::manager_config::RequestContext&,
        const ipc::manager_config::Payload&) override;
    void tick(std::int64_t) override;
    void closed() noexcept override;
    [[nodiscard]] OwnerId session_epoch() const noexcept override;
    [[nodiscard]] std::optional<ResetStepReceipt> step(const ResetStepRequest&) const override;
    void finish_attempt(ResetDisposition) const noexcept override;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::manager
