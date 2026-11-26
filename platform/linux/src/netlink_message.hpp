#pragma once

#include <linux/netlink.h>

#include <cstdint>
#include <functional>
#include <span>

namespace sbk::edge::platform::linux_net::detail {

enum class Receive { more, complete, invalid };
using OnMessage = std::function<bool(unsigned, std::span<const std::byte>)>;

// Validates one datagram for a dedicated socket and a single outstanding request.
Receive receive(std::span<const std::byte>, std::uint32_t port, std::uint32_t sequence,
                std::uint16_t operation, bool dump, const OnMessage&, bool direct = false);

}  // namespace sbk::edge::platform::linux_net::detail
