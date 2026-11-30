#pragma once
#include <sbk_edge/ipc/types.hpp>

#include <string_view>
#include <span>

namespace sbk::edge::ipc {
enum class Channel { rpc_request, rpc_reply, status_feed };
// Decode validates representation, presence, enums, topology/status semantics
// and bounds. Admission/correlation/freshness require assess_received as well.
[[nodiscard]] Result<Message> decode(std::string_view frame, Channel channel, const FrameLimits& effective_limits = {}) noexcept;
[[nodiscard]] Result<std::string> encode(const Message& message, Channel channel, const FrameLimits& effective_limits = {}) noexcept;
// Transport reserves byte credit before allocating its exact output array.
[[nodiscard]] Result<std::size_t> encoded_size(const Message&, Channel, const FrameLimits& = {}) noexcept;
[[nodiscard]] Result<std::size_t> encode_into(const Message&, Channel, std::span<char>, const FrameLimits& = {}) noexcept;
[[nodiscard]] std::optional<CodecError> validate_message(const Message& message, Channel channel) noexcept;
[[nodiscard]] const char* error_reason(const ErrorPayload& error) noexcept;
enum class Query { hello, snapshot, service_status, telemetry_snapshot };
[[nodiscard]] bool telemetry_fresh_at(const TelemetrySnapshot&, domain::MonotonicTime now) noexcept;
struct PendingQuery {
    Uuid request_id{}, client_instance{};
    std::int64_t deadline_ns{};
    Query operation{Query::hello};
};
struct ReceiveContext {
    Uuid host_boot{};
    ClockIdentity clock;
    bool allow_host_boot_only{false};
    std::int64_t now_ns{};
    std::uint32_t rpc_minor{};
    std::optional<Uuid> server_instance;
    std::optional<ViewIdentity> expected_view;
    std::optional<PendingQuery> pending;
};
struct ReceiveAssessment {
    bool diagnostic_error{false};
    std::optional<std::int64_t> snapshot_effective_age_ns;
};
// Caller must establish transport authentication/role, a live ClockGuard, and
// the negotiated feature/feed session. This pure check performs no OS I/O.
[[nodiscard]] Result<ReceiveAssessment> assess_received(const Message& message,
    Channel channel, const ReceiveContext& context) noexcept;
}  // namespace sbk::edge::ipc
