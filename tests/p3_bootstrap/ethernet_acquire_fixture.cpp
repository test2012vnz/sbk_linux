#include <sbk_edge/platform/linux/ethernet_resources.hpp>

#include <iostream>
#include <string>

int main() {
    using namespace sbk::edge;
    using namespace std::chrono_literals;
    const platform::SteadyClock clock;
    domain::HardwareInventory inventory;
    inventory.environment = domain::Environment::production;
    inventory.ethernet_ports.push_back({"eth_first", domain::SelectorKind::interface_name, "booteth0", true});
    const auto prepared = platform::linux::prepare_ethernet_resources(inventory, {clock, clock.now() + 1s});
    if (!prepared.report.resolution_allowed() || prepared.report.entries.size() != 1 || !prepared.resources) { return 1; }
    const auto& binding = prepared.report.entries.front().binding;
    if (!binding) { return 1; }
    std::cout << "binding_resolved" << std::endl;
    std::string action;
    if (!std::getline(std::cin, action) || action != "replaced") { return 2; }
    const auto acquired = prepared.resources->create(*binding, {clock, clock.now() + 1s});
    return !acquired.owner && acquired.error && acquired.error->code == domain::ResourceErrorCode::resource_unavailable
        ? 0 : 1;
}
