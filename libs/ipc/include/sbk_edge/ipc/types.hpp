#pragma once

#include <sbk_edge/domain/resource_status.hpp>
#include <sbk_edge/northbound/evn_telemetry.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace sbk::edge::ipc {
namespace limits {
inline constexpr std::size_t request_bytes = 4096;
inline constexpr std::size_t reply_bytes = 262144;
inline constexpr std::size_t resources = 133;
inline constexpr std::size_t features = 32;
inline constexpr std::size_t text_id = 64;
inline constexpr int recursion = 16;
inline constexpr std::size_t fields = 4096;
inline constexpr std::size_t unknown_fields = 64;
inline constexpr std::int64_t age_guard_ns = 7'000'000;
inline constexpr std::int64_t capture_budget_ns = 5'000'000;
inline constexpr std::int64_t bracket_ns = 1'000'000;
inline constexpr std::int64_t discontinuity_ns = 5'000'000;
inline constexpr std::int64_t max_ttl_ns = 5'000'000'000;
inline constexpr std::int64_t snapshot_max_age_ns = 1'000'000'000;
inline constexpr std::int64_t min_resource_max_age_ns = 1'000'000;
inline constexpr char status_prefix[] = "sbk.runtime.status.v1"; // sizeof includes required NUL.
inline constexpr char feed_profile[] = "runtime.status.base.v1";
}  // namespace limits

enum class CodecError {
    invalid_message, malformed_wire, resource_limit, unsupported_version, unsupported_feature,
    clock_mismatch, clock_unavailable, clock_discontinuity, deadline_expired,
    correlation_mismatch, server_changed, view_changed, allocation_failed
};
template<class T> struct Result {
    std::optional<T> value;
    std::optional<CodecError> error;
    [[nodiscard]] bool successful() const noexcept { return value.has_value() && !error; }
};
using Uuid = std::array<std::uint8_t, 16>;
using ProfileHash = std::array<std::uint8_t, 32>;
enum class MessageKind { request = 1, reply = 2, status_event = 3 };
enum class ClockMode { time_namespace = 1, host_boot_only = 2 };
struct ClockIdentity {
    ClockMode mode{ClockMode::time_namespace};
    std::optional<std::uint64_t> namespace_device, namespace_inode;
    bool operator==(const ClockIdentity&) const = default;
};
struct Header {
    std::uint32_t major{1}, minor{0};
    MessageKind kind{MessageKind::request};
    std::optional<Uuid> request_id, client_instance, expected_server, server_instance;
    Uuid host_boot{};
    ClockIdentity clock;
    std::int64_t sampled_ns{};
    std::optional<std::int64_t> deadline_ns;
    std::optional<std::uint64_t> sequence;
    bool operator==(const Header&) const = default;
};
struct FrameLimits {
    std::uint32_t request_bytes{limits::request_bytes}, reply_bytes{limits::reply_bytes}, status_bytes{limits::reply_bytes};
    bool operator==(const FrameLimits&) const = default;
};
struct HelloRequest {
    std::uint32_t min_minor{}, max_minor{};
    std::vector<std::string> supported_features, required_features;
    FrameLimits frame_limits{};
    bool operator==(const HelloRequest&) const = default;
};
struct HelloReply {
    std::uint32_t selected_minor{};
    std::vector<std::string> selected_features;
    std::uint32_t feed_major{1}, feed_minor{0};
    std::string feed_profile{limits::feed_profile};
    FrameLimits frame_limits;
    std::string build_id;
    bool operator==(const HelloReply&) const = default;
};
struct ViewIdentity {
    Uuid epoch{};
    std::uint64_t generation{};
    ProfileHash profile_hash{};
    bool operator==(const ViewIdentity&) const = default;
};
struct GetSnapshot {
    std::optional<ViewIdentity> expected_view;
    bool operator==(const GetSnapshot&) const = default;
};
struct GetServiceStatus { bool operator==(const GetServiceStatus&) const = default; };
struct GetTelemetrySnapshot { bool operator==(const GetTelemetrySnapshot&) const = default; };
using TelemetrySnapshot = northbound::EvnProjection;
struct LabState {
    bool simulated{true}, resources_verified{false}, ready_for_control{false};
    bool operator==(const LabState&) const = default;
};
struct ResourceRecord {
    domain::ResourceKey key;
    bool required{};
    domain::ResolutionOutcome resolution{domain::ResolutionOutcome::unresolved};
    std::optional<domain::ResourceErrorCode> resolution_reason;
    domain::Availability availability{domain::Availability::unknown};
    domain::ResourceHealth health{domain::ResourceHealth::not_started};
    std::optional<domain::ResourceErrorCode> status_reason;
    std::int64_t observation_age_ns{};
    std::optional<std::int64_t> last_progress_age_ns;
    std::optional<domain::LinkState> simulated_link;
    std::optional<bool> admin_up{};
    std::optional<domain::LinkState> observed_carrier{};
    std::optional<bool> node_present{};
    bool operator==(const ResourceRecord&) const = default;
};
struct Snapshot {
    ViewIdentity view;
    std::string profile_id;
    std::uint32_t profile_revision{}, profile_schema_version{};
    std::uint64_t status_revision{};
    domain::RuntimeLifecycle lifecycle{domain::RuntimeLifecycle::created};
    std::int64_t snapshot_age_ns{};
    std::int64_t snapshot_max_age_ns{limits::snapshot_max_age_ns};
    std::int64_t resource_max_age_ns{};
    std::vector<ResourceRecord> resources;
    LabState provenance;
    bool linux_observer{};
    bool production_ports{};
    bool operator==(const Snapshot&) const = default;
};
enum class FailureCode {
    invalid_state = 1, invalid_policy = 2, profile_failed = 3, lab_required = 4,
    epoch_failed = 5, resolution_failed = 6, registry_failed = 7, initialization_failed = 8,
    startup_timeout = 9, worker_failed = 10, heartbeat_expired = 11, publish_failed = 12,
    cancelled = 13, shutdown_timeout = 14, internal_error = 15, invalid_dependencies = 16
};
struct RuntimeFailure {
    FailureCode code{FailureCode::internal_error};
    std::optional<domain::ResourceKey> resource;
    std::optional<domain::ResourceErrorCode> detail;
    bool operator==(const RuntimeFailure&) const = default;
};
struct ServiceStatus {
    domain::RuntimeLifecycle lifecycle{domain::RuntimeLifecycle::created};
    bool startup_finished{}, cleanup_complete{};
    std::optional<RuntimeFailure> failure, cleanup_failure;
    LabState provenance;
    bool operator==(const ServiceStatus&) const = default;
};
enum class ErrorCode {
    unspecified = 0, bad_request = 1, unsupported_operation = 2, unsupported_version = 3,
    unsupported_feature = 4, clock_domain_mismatch = 5, deadline_expired = 6,
    server_changed = 7, view_changed = 8, view_unavailable = 9, busy = 10,
    resource_limit = 11, forbidden = 12, shutting_down = 13, internal = 14
};
struct ErrorPayload {
    ErrorCode code{ErrorCode::unspecified};
    // Unknown future error is retained only as an opaque failure number. Never
    // expose the peer's free text or reinterpret this as successful payload.
    std::uint32_t opaque_code{};
    bool operator==(const ErrorPayload&) const = default;
};
struct ViewUnavailable {
    ErrorCode reason{ErrorCode::view_unavailable};
    bool operator==(const ViewUnavailable&) const = default;
};
using Payload = std::variant<std::monostate, HelloRequest, HelloReply, GetSnapshot, Snapshot,
    GetServiceStatus, ServiceStatus, ViewUnavailable, ErrorPayload, GetTelemetrySnapshot, TelemetrySnapshot>;
struct Message {
    Header header;
    Payload payload;
    bool operator==(const Message&) const = default;
};
}  // namespace sbk::edge::ipc
