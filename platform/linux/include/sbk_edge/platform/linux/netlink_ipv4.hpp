#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace sbk::edge::platform::linux_net {

struct NamespaceId {
    std::uint64_t device{}, inode{};
    bool operator==(const NamespaceId&) const = default;
};

[[nodiscard]] std::optional<NamespaceId> current_namespace();
[[nodiscard]] std::optional<NamespaceId> init_namespace();
[[nodiscard]] std::optional<NamespaceId> namespace_of_fd(int);
// Trusted lab launcher only: pin inherited init-netns FD before starting threads.
// Does not enter namespaces or grant capabilities; the caller supplies the root-verified ID.
[[nodiscard]] bool pin_lab_init_namespace(int descriptor, NamespaceId expected);
[[nodiscard]] bool has_net_admin();

using Ipv4 = std::array<std::uint8_t, 4>;
struct Ipv4Prefix {
    Ipv4 address{};
    std::uint8_t length{};
    bool operator==(const Ipv4Prefix&) const = default;
};

struct LinkIdentity {
    int index{};
    int peer_index{};
    int master_index{};
    std::optional<int> peer_namespace;
    bool ipv6_disabled{};
    std::string name, alias, kind;
    std::array<std::uint8_t, 6> mac{};
    std::optional<std::uint32_t> xfrm_id;
    int xfrm_parent{};
    bool ethernet{};
    std::string parent_device, parent_bus;
    bool operator==(const LinkIdentity&) const = default;
};

struct Link {
    LinkIdentity identity;
    bool up{};
};

struct Address {
    int index{};
    // Empty for foreign protocols, peer addresses or attributes outside the lab model.
    std::optional<Ipv4Prefix> ipv4;
    // Null for a permanent IPv4 address.
    std::optional<std::uint32_t> lifetime;
};

struct Route {
    int index{};
    unsigned table{}, family{}, protocol{}, type{}, scope{}, prefix{};
    std::optional<Ipv4> destination, source, gateway;
    bool indirect{}, other_attributes{};
};

struct NetworkState {
    std::vector<Link> links;
    std::vector<Address> addresses;
    std::vector<Route> routes;
};

using Continue = std::function<bool()>;

// Uses only the calling thread's namespace. Mutations require the pinned namespace.
class NetlinkIpv4 {
public:
    explicit NetlinkIpv4(NamespaceId target) : target_(target) {}
    [[nodiscard]] std::optional<NetworkState> read(const Continue&) const;
    [[nodiscard]] std::optional<int> peer_namespace(int fd, const Continue&) const;
    [[nodiscard]] bool set_up(int index, bool up, const Continue&) const;
    [[nodiscard]] bool address(int index, const Ipv4Prefix&, bool add, const Continue&,
                               std::optional<std::uint32_t> lifetime = {}, bool replace = false) const;
    [[nodiscard]] bool default_route(int index, const Ipv4&, bool add, const Continue&, bool dhcp = false) const;
    [[nodiscard]] bool create_xfrm(const std::string& name, const std::string& alias, int parent,
                                   std::uint32_t id, const Continue&) const;
    [[nodiscard]] bool set_alias(int index, const std::string&, const Continue&) const;
    [[nodiscard]] bool delete_link(int index, const Continue&) const;
    [[nodiscard]] bool protected_route(int index, const Ipv4Prefix&, const Ipv4& source, bool add, const Continue&) const;
    [[nodiscard]] bool uses_default_ipv4_rules(const Continue&) const;
    [[nodiscard]] std::optional<Route> route_to(const Ipv4&, const Ipv4& source, const Continue&) const;

private:
    NamespaceId target_;
};

}  // namespace sbk::edge::platform::linux_net
