#pragma once

#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

namespace sbk::edge::platform::linux_net {

struct XfrmSa {
    Ipv4 source{}, destination{};
    std::uint32_t spi{}, reqid{};
    bool esp_tunnel{};
};

struct XfrmPolicy {
    Ipv4Prefix source, destination;
    Ipv4 tunnel_source{}, tunnel_destination{};
    std::uint32_t reqid{};
    enum class Direction { inbound, outbound, forward, invalid } direction{Direction::invalid};
    bool esp_tunnel{};
};

struct XfrmMetadata {
    std::vector<XfrmSa> sas;
    std::vector<XfrmPolicy> policies;
};

// Reads metadata only for the requested interface ID. ESP keys remain in the
// receive buffer, which is erased after decoding and never returned or logged.
[[nodiscard]] std::optional<XfrmMetadata> read_xfrm_metadata(NamespaceId, std::uint32_t if_id, const Continue&);

}  // namespace sbk::edge::platform::linux_net
