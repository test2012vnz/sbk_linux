#pragma once

#include <sbk_edge/ipc/codec.hpp>

namespace sbk::edge::ipc::detail {
// Borrows input only until encoding returns. The allocator is called once,
// after validation and sizing, and before serialization.
using AllocateFrame = std::span<char> (*)(void*, std::size_t);
[[nodiscard]] Result<std::size_t> encode_frame(const Header&, const Payload&, Channel, const FrameLimits&,
                                              void* context, AllocateFrame) noexcept;
}
