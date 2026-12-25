#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>
#include <sbk_edge/domain/hardware.hpp>
#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <netinet/ether.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace sbk::edge::net_agent::production {
namespace ln = platform::linux_net;

inline const ln::Link* exact_ethernet_link(const ln::NetworkState& state, const domain::EthernetPort& port) {
    const ln::Link* match{};
    ether_addr mac{};
    if (port.selector_kind == domain::SelectorKind::mac_address && !::ether_aton_r(port.selector.c_str(), &mac)) { return nullptr; }
    for (const auto& link : state.links) {
        const auto& id = link.identity;
        if (!id.ethernet || id.index <= 0 || id.master_index || id.name == "lo") { continue; }
        const bool same = (port.selector_kind == domain::SelectorKind::interface_name && id.name == port.selector) ||
            (port.selector_kind == domain::SelectorKind::mac_address && std::ranges::equal(id.mac, mac.ether_addr_octet));
        if (same && match) { return nullptr; }
        if (same) { match = &link; }
    }
    return match;
}

class PhysicalEthernet final {
public:
    PhysicalEthernet(const nlohmann::json& document, const std::vector<domain::EthernetPort>& ports,
                     const nlohmann::json& roles = nullptr) {
        if (!document.is_array() || document.size() != bindings_.size() || ports.size() != bindings_.size()) { reject(); }
        for (std::size_t index = 0; index < bindings_.size(); ++index) {
            const auto& port = ports[index];
            const auto it = std::ranges::find_if(document, [&](const auto& row) { return row.at("id") == port.id; });
            if (!port.required || it == document.end() || !it->is_object() || it->size() != 6 ||
                !it->at("ifindex").is_number_integer()) { reject(); }
            const auto raw_index = it->at("ifindex").get<std::uint64_t>();
            if (!raw_index || raw_index > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) { reject(); }
            auto& binding = bindings_[index];
            binding.port = port;
            binding.index = static_cast<int>(raw_index);
            binding.name = it->at("name").get<std::string>();
            binding.bus = it->at("bus").get<std::string>();
            binding.device = it->at("device").get<std::string>();
            const auto mac = it->at("mac").get<std::string>();
            ether_addr bytes{};
            if (!token(binding.name, 15) || !token(binding.device, 128) ||
                (binding.bus != "platform" && binding.bus != "pci") || mac.size() != 17 ||
                !::ether_aton_r(mac.c_str(), &bytes) || (bytes.ether_addr_octet[0] & 1)) { reject(); }
            std::ranges::copy(bytes.ether_addr_octet, binding.mac.begin());
            if (binding.mac == decltype(binding.mac){} || format_mac(binding.mac).data() != mac ||
                (port.selector_kind == domain::SelectorKind::interface_name ? port.selector != binding.name :
                    port.selector_kind != domain::SelectorKind::mac_address || port.selector != mac)) { reject(); }
        }
        const auto& [first, second] = bindings_;
        if (first.index == second.index || first.name == second.name || first.mac == second.mac ||
            (first.bus == second.bus && first.device == second.device)) { reject(); }
        if (!roles.is_null()) {
            if (!roles.is_object() || roles.size() != 2) { reject(); }
            wan_ = roles.at("wan").get<std::string>();
            lan_ = roles.at("lan").get<std::string>();
            if (!((wan_ == first.port.id && lan_ == second.port.id) ||
                  (wan_ == second.port.id && lan_ == first.port.id))) { reject(); }
        }
    }

    [[nodiscard]] bool writable() const noexcept { return !wan_.empty(); }

    [[nodiscard]] bool admits(const NetworkPlan& plan) const {
        namespace mc = ipc::manager_config;
        return writable() && plan.size() == bindings_.size() &&
            std::ranges::count_if(plan, [&](const auto& entry) {
                return entry.binding.id == wan_ && entry.desired.role == mc::EthernetRole::wan;
            }) == 1 && std::ranges::count_if(plan, [&](const auto& entry) {
                return entry.binding.id == lan_ && entry.desired.role == mc::EthernetRole::lan;
            }) == 1;
    }

    [[nodiscard]] const ln::Link* resolve(const ln::NetworkState& state, const domain::EthernetPort& port) const {
        const auto expected = std::ranges::find_if(bindings_, [&](const auto& binding) {
            return binding.port.id == port.id && binding.port.selector_kind == port.selector_kind &&
                binding.port.selector == port.selector && port.required;
        });
        return expected != bindings_.end() && ready(state) ? exact_ethernet_link(state, port) : nullptr;
    }

    [[nodiscard]] bool ready(const ln::NetworkState& state) const {
        return writable() && verified(state) && std::ranges::all_of(bindings_, [&](const auto& binding) {
            return exact_ethernet_link(state, binding.port)->identity.ipv6_disabled;
        });
    }

    [[nodiscard]] bool verified(const ln::NetworkState& state) const {
        return std::ranges::all_of(bindings_, [&](const auto& binding) {
            const auto* link = exact_ethernet_link(state, binding.port);
            if (!link) { return false; }
            const auto& id = link->identity;
            return id.index == binding.index && id.name == binding.name && id.mac == binding.mac &&
                id.parent_bus == binding.bus && id.parent_device == binding.device && id.kind.empty() &&
                (!id.peer_index || id.peer_index == id.index) && !id.peer_namespace &&
                std::ranges::count_if(state.links, [&](const auto& other) {
                    return other.identity.ethernet && other.identity.mac == binding.mac;
                }) == 1;
        });
    }

private:
    struct Binding {
        domain::EthernetPort port;
        int index{};
        std::string name, bus, device;
        std::array<std::uint8_t, 6> mac{};
    };

    static bool token(std::string_view value, std::size_t limit) {
        return !value.empty() && value.size() <= limit && value != "." && value != ".." &&
            value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:_.-") == value.npos;
    }

    static std::array<char, 18> format_mac(const std::array<std::uint8_t, 6>& mac) {
        std::array<char, 18> text{};
        std::snprintf(text.data(), text.size(), "%02x:%02x:%02x:%02x:%02x:%02x", static_cast<unsigned>(mac[0]),
            static_cast<unsigned>(mac[1]), static_cast<unsigned>(mac[2]), static_cast<unsigned>(mac[3]),
            static_cast<unsigned>(mac[4]), static_cast<unsigned>(mac[5]));
        return text;
    }

    [[noreturn]] static void reject() { throw std::runtime_error("physical Ethernet handoff"); }
    std::array<Binding, 2> bindings_;
    std::string wan_, lan_;
};
} // namespace sbk::edge::net_agent::production
