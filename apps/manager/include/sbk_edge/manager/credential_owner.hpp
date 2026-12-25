#pragma once

#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/manager/factory_reset.hpp>
#include <sbk_edge/vpn/credential_store.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::manager {

struct IssuerPolicySnapshot {
    std::string policy_id;
    vpn::CredentialRevision revision{};
    std::vector<std::string> issuer_trust_anchors;
};

// Read-only issuer trust anchor source; CredentialStore never owns factory/site anchors.
class IssuerPolicyProvider {
public:
    virtual ~IssuerPolicyProvider() = default;
    [[nodiscard]] virtual std::optional<IssuerPolicySnapshot> current_policy() const = 0;
};

// Read-only trusted UTC source (nullopt when time service is untrusted/unavailable).
class UtcTimeProvider {
public:
    virtual ~UtcTimeProvider() = default;
    [[nodiscard]] virtual std::optional<std::chrono::sys_seconds> trusted_utc() const = 0;
};

struct CredentialOwnerOptions {
    std::unique_ptr<vpn::CredentialStore> store;
    std::shared_ptr<const IssuerPolicyProvider> issuer_policy;
    std::shared_ptr<const UtcTimeProvider> utc_time;
    bool require_crl{true};
    OwnerId reset_session_epoch{};
};

struct CredentialOwnerStatus {
    vpn::CredentialStoreStatus last_status{vpn::CredentialStoreStatus::ok};
    std::optional<vpn::CredentialStoreSnapshot> snapshot;
    bool quiesced{};
    bool pending_startup_trial{};
    std::uint64_t delivery_count{};
};

// Single serial owner in Manager for persistent site VPN credentials.
// Exposes:
//  - ipc::manager_config::CredentialBundleSource for zeroized binary bundle delivery
//  - manager::ResetParticipant ("credential_owner" / namespace "vpn.credentials")
//  - lifecycle operations (migrate, stage, begin_trial, commit_trial, abort_trial,
//    rollback_to_previous, revoke, OTA reader compatibility admission).
class CredentialOwner final : public std::enable_shared_from_this<CredentialOwner> {
public:
    static constexpr std::string_view reset_participant_id = "credential_owner";
    static constexpr std::string_view reset_namespace_name = "vpn.credentials";

    [[nodiscard]] static std::shared_ptr<CredentialOwner> create(CredentialOwnerOptions options);
    ~CredentialOwner();

    CredentialOwner(const CredentialOwner&) = delete;
    CredentialOwner& operator=(const CredentialOwner&) = delete;

    [[nodiscard]] CredentialOwnerStatus status() const;
    [[nodiscard]] vpn::BindingDigest current_binding_digest() const;

    // Lifecycle mutations (all CAS-checked against expected revision).
    [[nodiscard]] vpn::CredentialStoreResult migrate_to_v2(vpn::CredentialRevision expected);
    [[nodiscard]] vpn::CredentialStoreResult stage_candidate(
        vpn::CredentialRevision expected,
        std::string_view credential_ref,
        std::string_view trust_ref,
        std::string_view local_identity,
        const vpn::CredentialMaterialView& material,
        const vpn::RemoteTrustMaterialView& remote_trust);
    [[nodiscard]] vpn::CredentialStoreResult begin_trial(
        vpn::CredentialRevision expected,
        std::string_view operation_id,
        std::uint64_t config_revision);
    [[nodiscard]] vpn::CredentialStoreResult commit_trial(
        vpn::CredentialRevision expected,
        std::string_view operation_id);
    [[nodiscard]] vpn::CredentialStoreResult abort_trial(
        vpn::CredentialRevision expected,
        std::string_view operation_id,
        bool discard_staged = false);
    [[nodiscard]] vpn::CredentialStoreResult rollback_to_previous(vpn::CredentialRevision expected);
    [[nodiscard]] vpn::CredentialStoreResult revoke_generation(
        vpn::CredentialRevision expected,
        vpn::CredentialRevision target_generation);

    // OTA admission: both candidate and rollback slot readers must understand the active store format.
    [[nodiscard]] bool check_ota_reader_admission(
        unsigned candidate_reader_format,
        unsigned rollback_reader_format) const noexcept;

    // Integration handles (hold weak/shared ownership of CredentialOwner safely).
    [[nodiscard]] std::shared_ptr<ipc::manager_config::CredentialBundleSource> bundle_source();
    [[nodiscard]] std::shared_ptr<const ResetParticipant> reset_participant();

    // Test/recovery helper: lift reset fence after fresh service admission.
    void reopen_after_reset_admission(OwnerId new_session_epoch) noexcept;

private:
    struct Impl;
    explicit CredentialOwner(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

}  // namespace sbk::edge::manager
