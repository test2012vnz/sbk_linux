#pragma once
#include <sbk_edge/ipc/query.hpp>
#include <zmq.hpp>
#include <optional>
#include <span>
namespace sbk::edge::ipc::manager_config::support {
inline constexpr std::size_t credential_secret_frame_max_bytes = 128U * 1024U;
// The budget must outlive every message created from it. The callback releases
// its credit only when libzmq drops the final reference to the frame backing.
[[nodiscard]] std::optional<zmq::message_t> make_credential_secret_message(
    sbk::edge::ipc::ByteBudget& budget, std::span<const std::byte> payload) noexcept;
}
