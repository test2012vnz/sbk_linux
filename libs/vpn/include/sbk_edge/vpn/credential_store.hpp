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

namespace sbk::edge::vpn {

using CredentialRevision = std::uint64_t;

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

struct CredentialStoreSnapshot {
    CredentialRevision revision{};  // Zero denotes an empty, uninitialized root.
    std::optional<StagedCredential> staged;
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

    [[nodiscard]] std::span<const char> private_key_view() const noexcept {
        const auto bytes = private_key.buffer();
        return {bytes.data(), private_key_size};
    }
    [[nodiscard]] std::span<const std::string> intermediate_certificates() const noexcept {
        return std::span{intermediates}.first(intermediate_count);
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
    [[nodiscard]] static CredentialStoreOpen open(std::unique_ptr<platform::DurableFiles> files);
    ~CredentialStore();

    // Borrowed until the next mutation or destruction. Null while fenced.
    [[nodiscard]] const CredentialStoreSnapshot* inspect() const noexcept;
    [[nodiscard]] CredentialStoreResult initialize(CredentialRevision expected);
    [[nodiscard]] CredentialStoreResult stage(CredentialRevision expected,
        std::string_view credential_ref, std::string_view trust_ref,
        const CredentialMaterialView& material, const CredentialValidationPolicy& policy);
    [[nodiscard]] CredentialMaterialRead read_staged(CredentialRevision generation,
        std::string_view credential_ref, std::string_view trust_ref);
    [[nodiscard]] CredentialStoreResult discard(CredentialRevision expected);

private:
    struct Impl;
    explicit CredentialStore(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::vpn
