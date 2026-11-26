#pragma once
#include <sbk_edge/manager/config_authority.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace sbk::edge::manager {
enum class ResetDataClass { factory_preserve, site_reset };
enum class ResetStep { quiesce, purge, verify };
enum class ResetStepOutcome { done, failed };
enum class ResetDisposition { aborted_before_intent, pending, completed };
enum class ResetRunPhase { idle, quiescing, pending, completed, blocked };
enum class ResetReason { none, admission, catalog, defaults, participant, receipt, expired, storage, stopped };
struct FactoryResetStatus {
    ResetRunPhase phase{ResetRunPhase::idle};
    ResetReason reason{ResetReason::none};
    OwnerId operation{};
    OwnerId old_epoch{};
    OwnerId new_epoch{};
    storage::ResetPhase persisted{storage::ResetPhase::prepared};
    std::size_t participants{};
    std::size_t purged{};
};
struct FactoryResetContext {
    AuthContext auth;
    OwnerId operation_id{};
    OwnerId trace_id{};
    const storage::ConfigVersion* expected{}; // Borrowed only during factory_reset().
    std::chrono::steady_clock::time_point deadline{};
};
struct ResetStepRequest {
    OwnerId operation{};
    std::string store_id;
    std::string old_epoch;
    std::string new_epoch;
    std::string participant;
    OwnerId session{};
    ResetStep step{ResetStep::quiesce};
    OwnerId manager_instance{};
    OwnerId attempt{}; // Fresh per attempt, including automatic recovery in the same process.
};
struct ResetStepReceipt : ResetStepRequest {
    std::uint64_t sequence{};
    ResetStepOutcome outcome{ResetStepOutcome::done};
};
class ResetParticipant {
public:
    virtual ~ResetParticipant() = default;
    // Local, bounded, nonblocking and non-reentrant. An empty receipt means pending.
    [[nodiscard]] virtual OwnerId session_epoch() const noexcept = 0;
    [[nodiscard]] virtual std::optional<ResetStepReceipt> step(const ResetStepRequest&) const = 0;
    // A pending/completed attempt keeps the fence until fresh service/config admission.
    virtual void finish_attempt(ResetDisposition) const noexcept = 0;
};
struct ResetParticipantBinding { std::string id; std::shared_ptr<const ResetParticipant> backend; };
struct ResetNamespace { std::string name; std::string owner; ResetDataClass classification; };
struct ResetCatalog {
    std::shared_ptr<const config::ValidatedSiteBundle> defaults;
    std::vector<std::string> bindings;
    std::vector<ResetParticipantBinding> participants; // config_store is internal, with null backend.
    std::vector<ResetNamespace> namespaces; // At most32 logical names, never filesystem paths.
};
struct ResetAdmissionRequest {
    OwnerId manager_instance{};
    OwnerId operation{};
    const storage::ConfigVersion* expected{};
    const storage::ConfigResetRecord* recovery{}; // Non-null only for validated durable pending intent.
};
struct ResetAdmission {
    std::shared_ptr<const AdmissionLease> lease;
    std::shared_ptr<const ResetCatalog> catalog;
    bool readers_support_reset_v1{};
};
class ResetEnvironment {
public:
    virtual ~ResetEnvironment() = default;
    // Trusted composition checks exclusive OTA/maintenance and every rollback/recovery reader.
    [[nodiscard]] virtual std::optional<ResetAdmission> admit(const ResetAdmissionRequest&) const { return {}; }
};
}  // namespace sbk::edge::manager
