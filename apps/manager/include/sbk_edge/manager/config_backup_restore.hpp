#pragma once

#include <sbk_edge/manager/config_owner.hpp>

namespace sbk::edge::manager {

enum class BackupStatus {
    ready, denied, unavailable, invalid, unsupported, wrong_board, wrong_store,
    integrity_error, network_changed, storage_missing, conflict, capacity
};

inline constexpr std::size_t config_backup_max_bytes = 6U * config::site_bundle_max_bytes + 4096U;

struct ConfigBackup {
    BackupStatus status{BackupStatus::unavailable};
    std::string bytes;
};

class ConfigRestoreTicket;

struct ConfigRestorePreview {
    BackupStatus status{BackupStatus::unavailable};
    std::optional<storage::ConfigVersion> expected;
    bool site_changed{};
    bool storage_changed{};
    bool network_changed{};
    std::shared_ptr<const ConfigRestoreTicket> ticket;
};

// Local Manager adapter. The composition supplies its independently provisioned
// board ID and the same authority and hardware profile as its ConfigOwner.
// Callers authenticate administrators before invoking the adapter and bound any
// retained tickets. Tickets are local to one Manager instance and never serialized.
class ConfigBackupRestore final {
public:
    ConfigBackupRestore(ConfigOwner& owner, std::shared_ptr<const OwnerAuthority> authority,
        std::shared_ptr<const domain::HardwareProfile> hardware, OwnerId provisioned_board);

    [[nodiscard]] ConfigBackup export_confirmed(const AuthContext& auth) const;
    [[nodiscard]] ConfigRestorePreview preview(const AuthContext& auth, std::string_view bytes,
        OwnerId operation, OwnerId trace) const;
    [[nodiscard]] Submission restore(const AuthContext& auth, const ConfigRestoreTicket& ticket,
        std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max()) const;

private:
    [[nodiscard]] bool authorized(const AuthContext& auth, const storage::ConfigVersion* target) const;

    ConfigOwner& owner_;
    const std::shared_ptr<const OwnerAuthority> authority_;
    const std::shared_ptr<const domain::HardwareProfile> hardware_;
    const OwnerId board_;
    const config::SiteConfigLoader loader_{config::NetworkSchemaSupport::v1_and_v2};
};

}  // namespace sbk::edge::manager
