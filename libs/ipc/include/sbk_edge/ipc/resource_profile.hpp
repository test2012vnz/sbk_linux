#pragma once

#include <cstddef>
#include <cstdint>

namespace sbk::edge::ipc {
enum class ResourceProfile { standard, low_memory_256_mib };

namespace low_memory {
inline constexpr std::uint32_t regular_reply_bytes = 32U * 1024U;
inline constexpr std::size_t runtime_principals = 4;
inline constexpr std::size_t sessions_per_principal = 1;
inline constexpr std::size_t pending_total = 8;
inline constexpr std::size_t runtime_pending_per_principal = 2;
inline constexpr std::size_t manager_pending_per_principal = 1;
}  // namespace low_memory
}  // namespace sbk::edge::ipc
