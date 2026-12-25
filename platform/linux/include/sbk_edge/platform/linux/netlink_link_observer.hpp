#pragma once

#include <sbk_edge/platform/resource_resolver.hpp>

#include <memory>
#include <utility>
#include <vector>

namespace sbk::edge::platform::linux {

struct ObservedLink {
    int index{};
    std::string name;
    std::string mac;
    bool admin_up{};
    // -1 denotes absent carrier metadata. 0 and 1 are kernel values.
    int carrier{-1};
    bool veth{};
};

struct LinkObservation {
    std::vector<ObservedLink> links;
    std::vector<int> deleted;
    bool valid{};
};

// One caller at a time. A lost dump or notification stream invalidates this
// socket for the lifetime of its consumer. Both operations are read-only.
class NetlinkLinkObserver final {
public:
    NetlinkLinkObserver();
    ~NetlinkLinkObserver();
    NetlinkLinkObserver(const NetlinkLinkObserver&) = delete;
    NetlinkLinkObserver& operator=(const NetlinkLinkObserver&) = delete;
    [[nodiscard]] std::pair<std::uint64_t, std::uint64_t> network_namespace() const noexcept;
    // An index of zero requests the namespace inventory.
    [[nodiscard]] LinkObservation read(const ResourceOperation&, int index = 0);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::platform::linux
