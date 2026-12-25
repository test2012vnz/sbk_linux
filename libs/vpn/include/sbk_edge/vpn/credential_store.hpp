#pragma once

#include <sbk_edge/platform/durable_files.hpp>
#include <sbk_edge/vpn/credential_validation.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::vpn {

using CredentialRevision = std::uint64_t;
using BindingDigest = std::array<unsigned char, 32>;

enum class CredentialStoreStatus {
    ok,
    not_initialized,
    conflict,
    staged_exists,
    nothing_staged,
    invalid_reference,
    rejected_material,
    capacity,
    recovery_required,
    io_error,
    indeterminate,
    cleanup_pending,
    migration_required,
    trial_exists,
    no_trial,
    no_active,
    no_previous,
    revoked_generation,
    policy_mismatch,
};

struct CredentialStoreResult {
    CredentialStoreStatus status{CredentialStoreStatus::ok};
    std::optional<CredentialValidationError> validation_error{};
    [[nodiscard]] bool ok() const noexcept { return status == CredentialStoreStatus::ok; }
};

struct StagedCredential {
    CredentialRevision generation{};
    std::string credential_ref;
    std::string trust_ref;
    std::string local_identity;
    ValidatedCredential validation{};
};

// Extended v2 slot metadata (staged / active / previous).
struct CredentialSlotRecord {
    CredentialRevision generation{};
    std::string credential_ref;
    std::string trust_ref;
    std::string local_identity;
    std::string issuer_policy_id;
    CredentialRevision issuer_policy_revision{};
    ValidatedCredential validation{};
    std::chrono::sys_seconds trust_valid_until_utc{};
    std::size_t intermediate_count{};
    std::size_t remote_ca_count{};
    std::size_t remote_crl_count{};
    BindingDigest binding_digest{};
};

struct TrialIntent {
    CredentialRevision generation{};
    std::string operation_id;
    std::uint64_t config_revision{};
    BindingDigest binding_digest{};
};

struct RevocationTombstone {
    CredentialRevision generation{};
    std::array<unsigned char, 32> leaf_sha256{};
    CredentialRevision revoked_at_revision{};
};

struct CredentialStoreSnapshot {
    CredentialRevision revision{};  // Zero denotes an empty, uninitialized root.
    std::optional<StagedCredential> staged;
    unsigned format_version{1};
    std::optional<CredentialSlotRecord> staged_v2;
    std::optional<CredentialSlotRecord> active;
    std::optional<CredentialSlotRecord> previous;
    std::optional<TrialIntent> trial;
    std::vector<RevocationTombstone> revocations;
    BindingDigest binding_digest{};
};

// Fixed-capacity, move-only storage for a private key read into caller memory.
// It is cleared in full even when the read has returned an error.
class CredentialKeyBuffer {
public:
    CredentialKeyBuffer();
    CredentialKeyBuffer(const CredentialKeyBuffer&) = delete;
    CredentialKeyBuffer& operator=(const CredentialKeyBuffer&) = delete;
    CredentialKeyBuffer(CredentialKeyBuffer&&) noexcept = default;
    CredentialKeyBuffer& operator=(CredentialKeyBuffer&&) noexcept = default;
    [[nodiscard]] std::span<char> buffer() noexcept;
    [[nodiscard]] std::span<const char> buffer() const noexcept;

private:
    struct ClearKey {
        void operator()(char* data) const noexcept;
    };
    std::unique_ptr<char[], ClearKey> bytes_;
};

// A read-only generation snapshot. The private key is read directly into a
// fixed-capacity buffer that is cleared when this move-only value is destroyed.
struct StoredCredentialMaterial {
    StoredCredentialMaterial() = default;
    StoredCredentialMaterial(const StoredCredentialMaterial&) = delete;
    StoredCredentialMaterial& operator=(const StoredCredentialMaterial&) = delete;
    StoredCredentialMaterial(StoredCredentialMaterial&&) noexcept = default;
    StoredCredentialMaterial& operator=(StoredCredentialMaterial&&) noexcept = default;

    StagedCredential credential;
    std::string leaf_certificate;
    CredentialKeyBuffer private_key;
    std::size_t private_key_size{};
    std::array<std::string, CredentialLimits::ca_count_per_group> intermediates{};
    std::size_t intermediate_count{};
    std::array<std::string, CredentialLimits::ca_count_per_group> remote_cas{};
    std::size_t remote_ca_count{};
    std::array<std::string, CredentialLimits::ca_count_per_group> remote_crls{};
    std::size_t remote_crl_count{};
    BindingDigest binding_digest{};

    [[nodiscard]] std::span<const char> private_key_view() const noexcept {
        const auto bytes = private_key.buffer();
        return {bytes.data(), private_key_size};
    }
    [[nodiscard]] std::span<const std::string> intermediate_certificates() const noexcept {
        return std::span{intermediates}.first(intermediate_count);
    }
    [[nodiscard]] std::span<const std::string> remote_ca_certificates() const noexcept {
        return std::span{remote_cas}.first(remote_ca_count);
    }
    [[nodiscard]] std::span<const std::string> remote_crl_objects() const noexcept {
        return std::span{remote_crls}.first(remote_crl_count);
    }
};

struct CredentialMaterialRead {
    CredentialStoreStatus status{CredentialStoreStatus::recovery_required};
    std::optional<StoredCredentialMaterial> material;
    [[nodiscard]] bool ok() const noexcept { return status == CredentialStoreStatus::ok && material.has_value(); }
};

class CredentialStore;
struct CredentialStoreOpen {
    std::unique_ptr<CredentialStore> store;
    CredentialStoreStatus status;
};

// Single serial owner. The DurableFiles lease is held until destruction.
// Opening re-verifies the durable state and reconciles unreferenced writes.
class CredentialStore {
public:
    static constexpr std::size_t max_revocations = 16;

    [[nodiscard]] static CredentialStoreOpen open(std::unique_ptr<platform::DurableFiles> files);
    ~CredentialStore();

    // Borrowed until the next mutation or destruction. Null while fenced.
    [[nodiscard]] const CredentialStoreSnapshot* inspect() const noexcept;
    [[nodiscard]] bool supports_reader_format(unsigned max_supported_format) const noexcept;

    // --- Format v1 API (preserved for backwards compatibility) ---
    [[nodiscard]] CredentialStoreResult initialize(CredentialRevision expected);
    [[nodiscard]] CredentialStoreResult stage(CredentialRevision expected,
        std::string_view credential_ref, std::string_view trust_ref,
        const CredentialMaterialView& material, const CredentialValidationPolicy& policy);
    [[nodiscard]] CredentialMaterialRead read_staged(CredentialRevision generation,
        std::string_view credential_ref, std::string_view trust_ref);
    [[nodiscard]] CredentialStoreResult discard(CredentialRevision expected);

    // --- Format v2 lifecycle API (VP03.4) ---
    [[nodiscard]] CredentialStoreResult migrate_to_v2(CredentialRevision expected);
    [[nodiscard]] CredentialStoreResult stage_v2(CredentialRevision expected,
        std::string_view credential_ref, std::string_view trust_ref,
        std::string_view issuer_policy_id, CredentialRevision issuer_policy_revision,
        const CredentialMaterialView& material, const RemoteTrustMaterialView& remote_trust,
        const CredentialValidationPolicy& policy);
    [[nodiscard]] CredentialStoreResult begin_trial(CredentialRevision expected,
        std::string_view operation_id, std::uint64_t config_revision,
        std::string_view current_issuer_policy_id, CredentialRevision current_issuer_policy_revision,
        const CredentialValidationPolicy& current_policy, bool require_crl);
    [[nodiscard]] CredentialStoreResult commit_trial(CredentialRevision expected,
        std::string_view operation_id);
    [[nodiscard]] CredentialStoreResult abort_trial(CredentialRevision expected,
        std::string_view operation_id, bool discard_staged = false);
    [[nodiscard]] CredentialStoreResult rollback_to_previous(CredentialRevision expected,
        const CredentialValidationPolicy& current_policy, bool require_crl);
    [[nodiscard]] CredentialStoreResult revoke_generation(CredentialRevision expected,
        CredentialRevision target_generation);
    [[nodiscard]] CredentialMaterialRead read_material(CredentialRevision generation,
        std::string_view credential_ref, std::string_view trust_ref);
    [[nodiscard]] CredentialStoreResult purge_all_site_credentials(CredentialRevision expected);

private:
    struct Impl;
    explicit CredentialStore(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::vpn
