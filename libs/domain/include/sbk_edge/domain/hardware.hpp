#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sbk::edge::domain {

enum class Environment { production, lab };
enum class SelectorKind { interface_name, mac_address, device_tree_path };

struct BoardDescriptor {
    std::string model;
    std::string revision;
    std::string update_platform_id;
};

struct Rs485Port {
    std::string id;
    std::string device;
    std::string adapter;
    bool required{};
    std::string direction_backend;
    bool rts_active_high{};
};

struct EthernetPort {
    std::string id;
    SelectorKind selector_kind{};
    std::string selector;
    bool required{};
};

struct PeripheralDeclaration {
    std::string kind;
    bool present{};
    bool required{};
    std::string adapter;
    std::string device;
    std::vector<std::string> allowed_modes;
};

struct ResourceLimits {
    std::uint32_t max_configured_devices{};
    std::uint32_t max_tcp_connections{};
    std::uint32_t max_pending_control_requests{};
};

// Declared inventory only. Availability requires the later resource resolver.
struct HardwareInventory {
    std::uint32_t schema_version{};
    std::string profile_id;
    std::uint32_t profile_revision{};
    Environment environment{Environment::production};
    BoardDescriptor board;
    std::vector<Rs485Port> rs485_ports;
    std::vector<EthernetPort> ethernet_ports;
    std::vector<PeripheralDeclaration> peripherals;
    ResourceLimits resource_limits;
};

}  // namespace sbk::edge::domain
