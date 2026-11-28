#pragma once
#include <sbk_edge/ipc/manager_config/types.hpp>
#include <span>
#include <string_view>

namespace sbk::edge::ipc::manager_config {
[[nodiscard]] Result<Message> decode(std::string_view, MessageKind, Limits = {}) noexcept;
[[nodiscard]] Result<std::size_t> encoded_size(const Message&, MessageKind, Limits = {}) noexcept;
[[nodiscard]] Result<std::size_t> encode_into(const Message&, MessageKind, std::span<char>, Limits = {}) noexcept;
[[nodiscard]] Result<ProfileHash> projection_digest(const Projection&) noexcept;
[[nodiscard]] ProjectionKind kind(const Projection&) noexcept;
[[nodiscard]] const Network* ethernet(const Projection&) noexcept;
[[nodiscard]] std::string_view required_reply_feature(const Payload&) noexcept;
[[nodiscard]] bool matches_inventory(const Projection&, const ProfileHash&, std::span<const std::string>) noexcept;
[[nodiscard]] std::optional<HelloReply> negotiate(const HelloRequest&, std::string_view build,
    std::optional<Uuid> owner = {});
[[nodiscard]] bool correlates(const Message& request, const Message& reply) noexcept;
}
