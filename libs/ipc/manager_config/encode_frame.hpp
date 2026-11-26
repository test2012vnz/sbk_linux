#pragma once
#include <sbk_edge/ipc/manager_config/codec.hpp>

namespace sbk::edge::ipc::manager_config::encoding {
// The allocator is called once, after validation and before writing any bytes.
using AllocateFrame = std::span<char> (*)(void*, std::size_t);
[[nodiscard]] Result<std::size_t> encode_frame(const Message&, MessageKind, Limits,
                                             void* context, AllocateFrame) noexcept;
}
