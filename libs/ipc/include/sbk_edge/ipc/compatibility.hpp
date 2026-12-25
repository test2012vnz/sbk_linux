#pragma once
#include <sbk_edge/ipc/types.hpp>

#include <span>
#include <string_view>

namespace sbk::edge::ipc {
// Stable IDs already used by the G0.3 native transport. No implicit aliases.
namespace feature_id {
inline constexpr std::string_view snapshot_full = "snapshot.full";
inline constexpr std::string_view service_status_read = "service_status.read";
inline constexpr std::string_view status_subscribe = "status.subscribe";
inline constexpr std::string_view telemetry_evn_read = "telemetry.evn.read";
inline constexpr std::string_view linux_ports_read = "linux.ports.read";
inline constexpr std::string_view production_ports_read = "production.ports.read";
inline constexpr std::string_view production_uart_read = "production.uart.read";
}
struct Feature { std::string_view id; std::uint32_t minimum_minor{}; };
struct NegotiationPolicy {
    HelloRequest offer;
    // Trusted local catalog, independent of the per-peer offer.
    std::span<const Feature> catalog;
    std::string build_id;
};
[[nodiscard]] std::span<const Feature> baseline_features() noexcept;
[[nodiscard]] std::span<const Feature> runtime_read_features() noexcept;
[[nodiscard]] Result<HelloReply> negotiate(const HelloRequest& client, const NegotiationPolicy& server) noexcept;
[[nodiscard]] std::optional<CodecError> validate_selection(const HelloRequest& client,
    const HelloReply& reply, std::span<const Feature> local_catalog) noexcept;
[[nodiscard]] std::optional<CodecError> validate_offer(const HelloRequest& offer) noexcept;
[[nodiscard]] std::optional<CodecError> validate_hello_reply(const HelloReply& reply) noexcept;
[[nodiscard]] std::optional<CodecError> validate_limits(const FrameLimits& frame) noexcept;
}  // namespace sbk::edge::ipc
