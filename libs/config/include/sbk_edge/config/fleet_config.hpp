#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::config {

inline constexpr std::size_t max_fleet_document_bytes = 64 * 1024;
inline constexpr std::size_t max_fleet_json_depth = 12;
inline constexpr std::size_t max_fleet_receipt_history = 64;
inline constexpr std::size_t max_fleet_pending_reports = 64;
inline constexpr std::size_t max_fleet_drift_entries = 256;

enum class FleetConfigError : std::uint8_t {
    invalid_state,
    invalid_json,
    size_exceeded,
    depth_exceeded,
    incompatible_board,
    incompatible_schema,
    incompatible_hardware_profile,
    disallowed_section,
    forbidden_identity_or_secret,
    hash_failure
};

enum class DriftKind : std::uint8_t {
    added,
    removed,
    changed
};

enum class FleetJobOutcome : std::uint8_t {
    applied,
    already_in_sync,
    duplicate_idempotent,
    conflict_cas,
    rejected_reordered,
    rejected_expired,
    rejected_incompatible,
    rejected_forbidden_field,
    rejected_invalid_payload,
    rolled_back
};

// Public certificate metadata only; private keys and secrets are never included.
struct FleetCertificateMetadata {
    std::string name;
    std::string fingerprint_sha256;
    std::int64_t not_after_utc_ms{};
    bool valid{};
};

struct FleetReportedState {
    std::string software_version;
    std::string bsp_version;
    std::string board_model;
    std::string hardware_profile_id;
    std::string hardware_profile_sha256;
    std::uint32_t config_schema_version{1};
    std::uint64_t config_revision{1};
    std::string config_sha256;
    std::string active_config_json{"{}"};
    std::vector<FleetCertificateMetadata> certificates;
};

struct FleetTemplate {
    std::string template_id;
    std::uint32_t template_version{1};
    std::uint32_t required_schema_version{1};
    std::vector<std::string> allowed_board_models;
    // Empty means any hardware profile on an allowed board model is permitted.
    std::vector<std::string> allowed_hardware_profiles;
    std::string config_json{"{}"};
};

struct SiteOverride {
    std::string site_id;
    std::uint64_t override_revision{1};
    std::string config_json{"{}"};
};

struct DesiredConfigResult {
    std::optional<FleetConfigError> error;
    std::string offending_path;
    std::string canonical_json;
    std::string sha256;
};

struct DriftEntry {
    // RFC 6901 JSON Pointer path (e.g. "/site/poll_interval_ms"); values are intentionally omitted.
    std::string path;
    DriftKind kind{DriftKind::changed};
};

struct DriftReport {
    std::optional<FleetConfigError> error;
    bool in_sync{};
    std::string reported_sha256;
    std::string desired_sha256;
    std::vector<DriftEntry> entries;
    bool truncated{};
};

struct FleetConfigJob {
    std::string job_id;
    std::uint64_t fleet_generation{};
    std::uint64_t expected_config_revision{};
    // Optional CAS hash check in addition to expected_config_revision.
    std::optional<std::string> expected_config_sha256;
    std::int64_t expires_at_utc_ms{};
    FleetTemplate templ;
    std::optional<SiteOverride> site_override;
};

struct FleetJobReceipt {
    std::string job_id;
    std::uint64_t fleet_generation{};
    FleetJobOutcome outcome{FleetJobOutcome::rejected_invalid_payload};
    std::optional<FleetConfigError> detail_error;
    std::string detail_path;
    std::uint64_t config_revision_before{};
    std::uint64_t config_revision_after{};
    std::string config_sha256_after;
    std::int64_t processed_utc_ms{};
};

[[nodiscard]] std::optional<std::string> compute_canonical_json_sha256(std::string_view json_bytes,
    std::string* canonical_out = nullptr);

[[nodiscard]] DesiredConfigResult compose_desired_config(const FleetReportedState& reported,
    const FleetTemplate& templ, const std::optional<SiteOverride>& site_override = std::nullopt);

[[nodiscard]] DriftReport detect_config_drift(std::string_view reported_json,
    std::string_view desired_json);

class FleetJobCoordinator final {
public:
    using ApplyCallback = std::function<bool(std::string_view canonical_desired_json, std::uint64_t next_revision)>;

    explicit FleetJobCoordinator(FleetReportedState initial_state);

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] const FleetReportedState& reported() const noexcept { return reported_; }
    [[nodiscard]] std::uint64_t high_water_generation() const noexcept { return high_water_generation_; }

    // Records a local ConfigOwner commit so any in-flight backend job targeting the old revision/hash hits CAS conflict.
    [[nodiscard]] bool notify_local_config_change(std::uint64_t new_revision, std::string_view new_config_json);

    // Evaluates and applies a fleet configuration job (separated from system OTA jobs).
    [[nodiscard]] FleetJobReceipt process_job(const FleetConfigJob& job, std::int64_t now_utc_ms,
        bool utc_trusted, const ApplyCallback& apply_hook);

    // Bounded durable-report queue for offline/reconnect idempotent delivery.
    [[nodiscard]] const std::deque<FleetJobReceipt>& pending_reports() const noexcept { return pending_reports_; }
    [[nodiscard]] bool acknowledge_report(std::string_view job_id);

private:
    void record_receipt(const FleetJobReceipt& receipt);

    bool valid_{};
    FleetReportedState reported_;
    std::uint64_t high_water_generation_{};
    std::deque<FleetJobReceipt> receipt_history_;
    std::deque<FleetJobReceipt> pending_reports_;
};

[[nodiscard]] std::string_view to_string(FleetConfigError) noexcept;
[[nodiscard]] std::string_view to_string(DriftKind) noexcept;
[[nodiscard]] std::string_view to_string(FleetJobOutcome) noexcept;

}  // namespace sbk::edge::config
