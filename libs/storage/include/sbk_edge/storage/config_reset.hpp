#pragma once
#include <sbk_edge/storage/file_config_store.hpp>

namespace sbk::edge::storage {
inline constexpr std::size_t reset_record_bytes = 16U * 1024U;
inline constexpr std::size_t reset_inventory_limit = 8;
enum class ResetPhase { prepared, epoch_fenced, purging, factory_bound, cleaning, completed };
enum class ResetOutcome { pending, completed, not_started, conflict, invalid, unsupported, capacity,
                          cancelled, indeterminate, recovery_required, io_failed };
struct ResetParticipantProgress {
    std::string id;
    bool purged{};
    std::string session;
    std::uint64_t sequence{};
    bool operator==(const ResetParticipantProgress&) const = default;
};
struct ConfigResetRecord {
    std::string operation_id;
    std::string request_digest;
    ChangeContext context;
    ConfigVersion expected;
    ConfigVersion target;
    std::string manifest_digest;
    std::string hardware_digest;
    std::string defaults_digest;
    std::string catalog_digest;
    std::string binding_digest;
    std::vector<std::string> bindings;
    std::vector<ResetParticipantProgress> participants;
    ResetPhase phase{ResetPhase::prepared};
    bool operator==(const ConfigResetRecord&) const = default;
};
struct ConfigResetState {
    std::optional<ConfigResetRecord> completed;
    std::optional<ConfigResetRecord> pending;
    bool operator==(const ConfigResetState&) const = default;
};
// Trusted serial owner supplies the defaults/catalog and holds maintenance.
struct ConfigResetPlan {
    ConfigVersion expected;
    std::string operation_id;
    ChangeContext context;
    std::string new_epoch;
    FileConfigCandidate defaults;
    std::string catalog_digest;
    std::vector<std::string> bindings;
    std::vector<std::string> participants;
};
struct ConfigResetReceipt {
    std::string participant;
    std::string session;
    std::uint64_t sequence{};
};
struct ConfigResetResult {
    ResetOutcome outcome{ResetOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const ConfigResetState> state;
    std::shared_ptr<const FileConfigSnapshot> snapshot;
};
}  // namespace sbk::edge::storage
