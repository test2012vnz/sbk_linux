#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>

#ifdef SBK_EDGE_ENABLE_LAB_CLI
#include "lab_process.hpp"
#endif

#include <nlohmann/json.hpp>
#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/spdlog.h>

#include <exception>
#include <charconv>
#include <chrono>
#include <optional>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace {
using Json = nlohmann::json;

int emit_stdout(const std::string& payload, int exit_code) {
    sbk::edge::platform::linux::BoundedStdout output;
    if (!output.ready() || !output.write_payload(payload)) { return 8; }
    return output.finish() ? exit_code : 8;
}

Json envelope(std::string_view status) {
    return {{"status", status}, {"validation_scope", "configuration_only"},
            {"resources_verified", false}, {"ready_for_control", false}};
}

int report_error(std::string_view code, std::string_view message, int exit_code) {
    auto output = envelope("error");
    output["errors"] = Json::array({{{"code", code}, {"path", ""}, {"message", message}}});
    return emit_stdout(output.dump(2) + '\n', exit_code);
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
    using sbk::edge::config::HardwareCapacityProfile;
    auto capacity = HardwareCapacityProfile::standard;
#ifdef SBK_EDGE_ENABLE_LAB_CLI
    bool lab = false;
    std::optional<std::chrono::milliseconds> duration;
#endif
    bool has_path = false;
    std::filesystem::path path;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--help") {
            return emit_stdout("Usage: sbk-edge-runtime --validate-hardware --hardware-config FILE [--profile-256-mib]\n"
#ifdef SBK_EDGE_ENABLE_LAB_CLI
                         "       sbk-edge-runtime --run-lab --hardware-config FILE [--profile-256-mib] [--duration-ms N]\n"
                         "Lab duration: 1..86400000 ms after startup; omitted means wait for SIGINT/SIGTERM.\n"
                         "Lab stdout: JSON Lines; exit 0 clean stop, 6 startup, 7 runtime/cleanup, 8 output IO.\n"
#endif
                         "--profile-256-mib limits declared Ethernet ports to two.\n"
                         "Validate declared hardware only; no OS resource resolution or device IO.\n"
                         "Exit: 0 valid, 2 usage, 3 input IO, 4 invalid config, 5 internal error, 8 output IO.\n", 0);
        }
        if (argument == "--version") {
            return emit_stdout(std::string("sbk-edge-runtime ") + SBK_EDGE_VERSION + '\n', 0);
        }
        if (argument == "--validate-hardware" && !validate) {
            validate = true;
#ifdef SBK_EDGE_ENABLE_LAB_CLI
        } else if (argument == "--run-lab" && !lab) {
            lab = true;
        } else if (argument == "--duration-ms" && !duration && index + 1 < argc) {
            const std::string_view text(argv[++index]);
            std::uint32_t milliseconds = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), milliseconds);
            constexpr std::uint32_t max_lab_duration_ms = 86'400'000;
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || milliseconds == 0 ||
                milliseconds > max_lab_duration_ms) {
                return report_error("usage_error", "Lab duration must be an integer from 1 to 86400000 milliseconds.", 2);
            }
            duration = std::chrono::milliseconds(milliseconds);
#endif
        } else if (argument == "--profile-256-mib" && capacity == HardwareCapacityProfile::standard) {
            capacity = HardwareCapacityProfile::low_memory_256_mib;
        } else if (argument == "--hardware-config" && !has_path && index + 1 < argc &&
                   !std::string_view(argv[index + 1]).starts_with("--")) {
            path = argv[++index];
            has_path = true;
        } else {
            return report_error("usage_error", "Use --validate-hardware --hardware-config FILE.", 2);
        }
    }
#ifdef SBK_EDGE_ENABLE_LAB_CLI
    if (lab && !validate && has_path) { return sbk::edge::runtime::run_lab_process(path, duration, capacity); }
    if (lab || duration) { return report_error("usage_error", "Select one mode; duration is only valid with --run-lab.", 2); }
#endif
    if (!validate || !has_path) {
        return report_error("usage_error", "Use --validate-hardware --hardware-config FILE.", 2);
    }

    sbk::edge::config::HardwareConfigLoader loader(capacity);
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
    spdlog::info("Configuration-only hardware validation completed (valid={}).", result.valid());
    const auto exit_code = result.valid() ? 0 : (!result.diagnostics.empty() &&
        result.diagnostics.front().code == sbk::edge::domain::DiagnosticCode::input_io_error ? 3 : 4);
    return emit_stdout(output.dump(2) + '\n', exit_code);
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
