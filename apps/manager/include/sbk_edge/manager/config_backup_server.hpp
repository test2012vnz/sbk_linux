#pragma once

#include <sbk_edge/manager/config_backup_transport.hpp>

namespace sbk::edge::manager {

// Installed around the composition's existing authority. Only the local OP03
// server may register a Web principal. No generic network write is exposed.
class ConfigBackupWebAuthority final : public OwnerAuthority {
public:
    explicit ConfigBackupWebAuthority(std::shared_ptr<const OwnerAuthority> fallback);
    ~ConfigBackupWebAuthority() override;
    [[nodiscard]] std::optional<Authorization> authorize(const AuthContext&, const AuthorizationScope&) const override;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    friend class ConfigBackupServer;
};

class ConfigBackupServer final {
public:
    ConfigBackupServer(backup_ipc::Endpoint endpoint, ConfigOwner& owner,
        std::shared_ptr<ConfigBackupWebAuthority> authority, std::shared_ptr<const domain::HardwareProfile> hardware,
        OwnerId board);
    ~ConfigBackupServer();
    ConfigBackupServer(const ConfigBackupServer&) = delete;
    ConfigBackupServer& operator=(const ConfigBackupServer&) = delete;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::manager
