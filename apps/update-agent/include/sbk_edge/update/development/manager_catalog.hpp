#pragma once
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <array>
#include <stop_token>

namespace sbk::edge::update::development {
enum class CatalogReadFailure { none, unavailable, forbidden, conflict, expired, invalid, clock, progress, capacity, cancelled, unverified };
[[nodiscard]] std::string_view catalog_failure_name(CatalogReadFailure) noexcept;
// Typed, bounded point-in-time data; not completeness, maintenance or install
// authority. The admission owner must revalidate provenance/CAS and pin data.
struct ManagerConfigCatalog {
    ipc::Uuid manager{}, host_boot{};
    ipc::ClockIdentity clock;
    std::array<ipc::manager_config::ConfigCatalog, 2> owners;
    std::int64_t captured_ns{}, valid_until_ns{};
    std::optional<ipc::manager_config::ArchiveCatalogData> archive;
    std::optional<ipc::manager_config::ConfigCatalog> time_policy;
};
struct CatalogRequirements {
    bool archive{};
    bool time_policy{};
    bool storage_inventory{};
};
struct CatalogReadResult {
    std::optional<ManagerConfigCatalog> catalog;
    CatalogReadFailure failure{CatalogReadFailure::unavailable};
    std::string_view source{};
};
// One updater-owner thread, one capture at a time; no published cache. Uses one
// connection for every required source and never renews the original deadline.
class ManagerCatalogClient final {
public:
    ManagerCatalogClient(ipc::manager_config::ClientOptions, ipc::ProfileHash expected_hardware, bool require_archive = false);
    ManagerCatalogClient(ipc::manager_config::ClientOptions, ipc::ProfileHash expected_hardware, CatalogRequirements);
    ~ManagerCatalogClient();
    ManagerCatalogClient(const ManagerCatalogClient&) = delete;
    ManagerCatalogClient& operator=(const ManagerCatalogClient&) = delete;
    [[nodiscard]] CatalogReadResult capture(std::chrono::steady_clock::time_point deadline, std::stop_token = {}) noexcept;
    void stop() noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
