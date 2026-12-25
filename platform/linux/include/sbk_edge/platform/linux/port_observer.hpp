#pragma once

#include <sbk_edge/platform/linux/netlink_link_observer.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::platform::linux {

class ObservedNode {
public:
    [[nodiscard]] bool same_live_node(const ObservedNode&) const;
private:
    friend class PortObserver;
    class Descriptor;
    ObservedNode();
    std::shared_ptr<Descriptor> descriptor_;
};

struct NodeObservation {
    std::optional<ObservedNode> node;
    bool not_found{};
};

// The P3 launcher attests its isolated network and devpts namespace.
// The observer restricts selectors to veth and PTY metadata.
class PortObserver final {
public:
    PortObserver(std::string_view network_namespace, std::string_view devpts_mount);
    ~PortObserver();
    PortObserver(const PortObserver&) = delete;
    PortObserver& operator=(const PortObserver&) = delete;
    [[nodiscard]] LinkObservation links();
    [[nodiscard]] NodeObservation node(std::string_view path) const;
    [[nodiscard]] static bool valid_node_path(std::string_view path);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::platform::linux
