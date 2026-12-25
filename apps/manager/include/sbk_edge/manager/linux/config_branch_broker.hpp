#pragma once

#include <sbk_edge/manager/config_authority.hpp>
#include <atomic>

namespace sbk::edge::update { class RootJobBrokerLease; }
namespace sbk::edge::manager::linux {
// The Root session is supplied by trusted IPC principal mapping. Writers
// require an exact Manager-side broker proof; fallback handles ordinary
// Owner actions and read-only branch queries only.
class ConfigBranchBrokerAuthority final : public OwnerAuthority {
public:
    ConfigBranchBrokerAuthority(AuthContext root, OwnerId actor, std::shared_ptr<const OwnerAuthority> fallback);
    [[nodiscard]] bool attach(std::shared_ptr<const update::RootJobBrokerLease>) noexcept;
    [[nodiscard]] std::optional<Authorization> authorize(const AuthContext&,const AuthorizationScope&) const override;
private:
    class Writer;
    const AuthContext root_;
    const std::string actor_;
    const std::shared_ptr<const OwnerAuthority> fallback_;
    const std::shared_ptr<const AdmissionLease> root_observation_;
    std::atomic<std::shared_ptr<const Writer>> active_;
};
} // namespace sbk::edge::manager::linux
