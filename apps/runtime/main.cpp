#include <sbk_edge/config/hardware_loader.hpp>

#include <nlohmann/json.hpp>
#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/spdlog.h>

#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace {
using Json = nlohmann::json;

Json envelope(std::string_view status) {
    return {{"status", status}, {"validation_scope", "configuration_only"},
            {"resources_verified", false}, {"ready_for_control", false}};
}

int report_error(std::string_view code, std::string_view message, int exit_code) {
    auto output = envelope("error");
    output["errors"] = Json::array({{{"code", code}, {"path", ""}, {"message", message}}});
    std::cout << output.dump(2) << '\n';
    return exit_code;
}

Json inventory_json(const sbk::edge::domain::HardwareInventory& inventory) {
    Json output{
        {"schema_version", inventory.schema_version}, {"profile_id", inventory.profile_id},
        {"profile_revision", inventory.profile_revision},
        {"environment", inventory.environment == sbk::edge::domain::Environment::lab ? "lab" : "production"},
        {"board", {{"model", inventory.board.model}, {"revision", inventory.board.revision},
                   {"update_platform_id", inventory.board.update_platform_id}}},
        {"rs485_ports", Json::array()}, {"ethernet_ports", Json::array()},
        {"declared_peripherals", Json::array()},
        {"resource_limits", {
            {"max_configured_devices", inventory.resource_limits.max_configured_devices},
            {"max_tcp_connections", inventory.resource_limits.max_tcp_connections},
            {"max_pending_control_requests", inventory.resource_limits.max_pending_control_requests}}}
    };
    for (const auto& port : inventory.rs485_ports) {
        output["rs485_ports"].push_back({
            {"id", port.id}, {"device", port.device}, {"adapter", port.adapter},
            {"required", port.required}, {"direction", {
                {"backend", port.direction_backend}, {"rts_active_high", port.rts_active_high}}}});
    }
    for (const auto& port : inventory.ethernet_ports) {
        const auto* key = port.selector_kind == sbk::edge::domain::SelectorKind::interface_name ? "name" :
                          port.selector_kind == sbk::edge::domain::SelectorKind::mac_address ? "mac_address" :
                          "of_path";
        output["ethernet_ports"].push_back({
            {"id", port.id}, {"match", {{key, port.selector}}}, {"required", port.required}});
    }
    for (const auto& peripheral : inventory.peripherals) {
        Json declaration{{"kind", peripheral.kind}, {"present", peripheral.present},
                         {"required", peripheral.required}};
        if (!peripheral.adapter.empty()) { declaration["adapter"] = peripheral.adapter; }
        if (!peripheral.device.empty()) { declaration["device"] = peripheral.device; }
        if (!peripheral.allowed_modes.empty()) { declaration["allowed_modes"] = peripheral.allowed_modes; }
        output["declared_peripherals"].push_back(std::move(declaration));
    }
    return output;
}

int run(int argc, char** argv) {
    bool validate = false;
    bool has_path = false;
    std::filesystem::path path;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--help") {
            std::cout << "Usage: sbk-edge-runtime --validate-hardware --hardware-config FILE\n"
                         "Validate declared hardware only; no OS resource resolution or device IO.\n"
                         "Exit: 0 valid, 2 usage, 3 input IO, 4 invalid config, 5 internal error.\n";
            return 0;
        }
        if (argument == "--version") {
            std::cout << "sbk-edge-runtime " << SBK_EDGE_VERSION << '\n';
            return 0;
        }
        if (argument == "--validate-hardware" && !validate) {
            validate = true;
        } else if (argument == "--hardware-config" && !has_path && index + 1 < argc &&
                   !std::string_view(argv[index + 1]).starts_with("--")) {
            path = argv[++index];
            has_path = true;
        } else {
            return report_error("usage_error", "Use --validate-hardware --hardware-config FILE.", 2);
        }
    }
    if (!validate || !has_path) {
        return report_error("usage_error", "Use --validate-hardware --hardware-config FILE.", 2);
    }

    sbk::edge::config::HardwareConfigLoader loader;
    const auto result = loader.load_file(path);
    auto output = envelope(result.valid() ? "valid" : "invalid");
    output["errors"] = Json::array();
    for (const auto& diagnostic : result.diagnostics) {
        output["errors"].push_back({
            {"code", sbk::edge::domain::diagnostic_code_name(diagnostic.code)},
            {"path", diagnostic.path}, {"message", diagnostic.message}});
    }
    if (result.valid()) {
        output["inventory"] = inventory_json(*result.inventory);
        output["port_counts"] = {
            {"rs485", result.inventory->rs485_ports.size()},
            {"ethernet", result.inventory->ethernet_ports.size()}};
    }
    std::cout << output.dump(2) << '\n';
    spdlog::info("Configuration-only hardware validation completed (valid={}).", result.valid());
    if (result.valid()) { return 0; }
    return !result.diagnostics.empty() &&
        result.diagnostics.front().code == sbk::edge::domain::DiagnosticCode::input_io_error ? 3 : 4;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        spdlog::set_default_logger(spdlog::stderr_logger_mt("sbk-edge-runtime"));
        spdlog::set_pattern("[%l] %v");
        return run(argc, argv);
    } catch (const std::exception&) {
        // Never include exception text containing source/input values in diagnostic output.
        return report_error("internal_error", "Hardware validation could not complete.", 5);
    }
}
