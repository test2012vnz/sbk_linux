#pragma once

#include <sbk_edge/platform/resource_worker.hpp>

namespace sbk::edge::platform::linux {

struct EthernetPreparation {
    domain::ResolutionReport report;
    std::shared_ptr<const ResourceFactory> resources;
    std::shared_ptr<const ResourceProbe> probe;
};

[[nodiscard]] EthernetPreparation prepare_ethernet_resources(const domain::HardwareInventory&,
                                                             const ResourceOperation&, bool observe_uart = false);

}  // namespace sbk::edge::platform::linux
