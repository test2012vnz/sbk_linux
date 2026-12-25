#include <sbk_edge/config/io_hardware_loader.hpp>
#include <sbk_edge/platform/file_input.hpp>

#include "hardware_v2_schema.hpp"

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <unordered_set>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;
using domain::DiagnosticCode;

void add_error(IoHardwareLoadResult& result, DiagnosticCode code, std::string path, std::string message) {
    if (result.diagnostics.size() < max_diagnostics) {
        result.diagnostics.push_back({code, std::move(path), std::move(message)});
    }
}

bool canonical_path(const std::string& value) {
    const std::filesystem::path path(value);
    if (value.empty() || value.back() == '/' || !path.is_absolute() ||
        path.lexically_normal().generic_string() != value) {
        return false;
    }
    return std::none_of(path.begin(), path.end(), [](const auto& part) { return part == "." || part == ".."; });
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](char ch) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    });
    return value;
}

class SchemaErrors final : public nlohmann::json_schema::basic_error_handler {
public:
    explicit SchemaErrors(IoHardwareLoadResult& result) : result_(result) {}
    void error(const Json::json_pointer& pointer, const Json& instance, const std::string& message) override {
        nlohmann::json_schema::basic_error_handler::error(pointer, instance, message);
        add_error(result_, DiagnosticCode::schema_violation, pointer.to_string(),
                  "Value does not satisfy hardware schema v2; check type, required fields and bounds.");
    }

private:
    IoHardwareLoadResult& result_;
};

void validate_v2_semantics(const Json& doc, IoHardwareLoadResult& result) {
    std::unordered_set<std::string> ids;
    std::unordered_set<std::string> devices;
    std::unordered_set<std::string> gpio_lines;
    std::unordered_set<std::string> analog_channels;
    std::unordered_set<std::string> net_or_can_ifaces;
    std::unordered_set<std::string> ethernet_selectors;
    const bool lab = doc.value("environment", "production") == "lab";

    const auto check_id = [&](const Json& item, const std::string& path) {
        if (!ids.insert(item.at("id").get<std::string>()).second) {
            add_error(result, DiagnosticCode::duplicate_resource_id, path + "/id",
                      "Port IDs must be unique across RS485, Ethernet, DI, DO, AI and CAN collections.");
        }
    };
    const auto check_device_unique = [&](const std::string& dev, const std::string& path) {
        if (!canonical_path(dev)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path,
                      "Use an absolute canonical device path.");
        } else if (!devices.insert(dev).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path,
                      "The same declared device path is assigned more than once.");
        }
    };

    std::size_t idx = 0;
    for (const auto& port : doc.at("rs485_ports")) {
        const auto path = "/rs485_ports/" + std::to_string(idx++);
        check_id(port, path);
        check_device_unique(port.at("device").get<std::string>(), path + "/device");
        const auto adapter = port.at("adapter").get<std::string>();
        const auto backend = port.at("direction").at("backend").get<std::string>();
        if (adapter != "linux_termios" && adapter != "mock_rs485") {
            add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter", "Unsupported RS485 adapter.");
        } else if (adapter == "mock_rs485" && !lab) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/adapter", "Mock adapter requires lab environment.");
        }
        if ((adapter == "linux_termios" && backend != "kernel_rs485") ||
            (adapter == "mock_rs485" && backend != "mock")) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/direction", "RS485 direction backend mismatch.");
        }
    }

    idx = 0;
    for (const auto& port : doc.at("ethernet_ports")) {
        const auto path = "/ethernet_ports/" + std::to_string(idx++);
        check_id(port, path);
        const auto& match = port.at("match");
        const auto item = match.begin();
        auto val = item.value().get<std::string>();
        if (item.key() == "mac_address") { val = lowercase(std::move(val)); }
        else if (item.key() == "of_path" && !canonical_path(val)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path + "/match/of_path", "Noncanonical of_path.");
        } else if (item.key() == "name") {
            net_or_can_ifaces.insert(val);
        }
        if (!ethernet_selectors.insert(item.key() + ":" + val).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path + "/match", "Duplicate Ethernet selector.");
        }
    }

    for (const auto* name : {"wifi", "bluetooth", "cellular", "rtc", "watchdog"}) {
        const auto& p = doc.at(name);
        const auto path = "/" + std::string(name);
        if (!p.at("present").get<bool>() && p.value("required", false)) {
            add_error(result, DiagnosticCode::invalid_capability, path + "/required", "Absent peripheral cannot be required.");
        }
        if (p.contains("device")) { check_device_unique(p.at("device").get<std::string>(), path + "/device"); }
    }

    idx = 0;
    for (const auto& di : doc.at("digital_inputs")) {
        const auto path = "/digital_inputs/" + std::to_string(idx++);
        check_id(di, path);
        const auto dev = di.at("device").get<std::string>();
        const auto line = di.at("line").get<std::uint32_t>();
        if (!canonical_path(dev)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path + "/device", "Noncanonical GPIO chip path.");
        } else if (!gpio_lines.insert(dev + ":" + std::to_string(line)).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path + "/line",
                      "The same GPIO device and line is assigned more than once across DI/DO.");
        }
        const auto adapter = di.at("adapter").get<std::string>();
        if (adapter != "linux_gpiod" && adapter != "mock_di") {
            add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter", "Unsupported DI adapter.");
        } else if (adapter == "mock_di" && !lab) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/adapter", "Mock DI adapter requires lab environment.");
        }
    }

    idx = 0;
    for (const auto& dout : doc.at("digital_outputs")) {
        const auto path = "/digital_outputs/" + std::to_string(idx++);
        check_id(dout, path);
        const auto dev = dout.at("device").get<std::string>();
        const auto line = dout.at("line").get<std::uint32_t>();
        if (!canonical_path(dev)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path + "/device", "Noncanonical GPIO chip path.");
        } else if (!gpio_lines.insert(dev + ":" + std::to_string(line)).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path + "/line",
                      "The same GPIO device and line is assigned more than once across DI/DO.");
        }
        const auto adapter = dout.at("adapter").get<std::string>();
        if (adapter != "linux_gpiod" && adapter != "mock_do") {
            add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter", "Unsupported DO adapter.");
        } else if (adapter == "mock_do" && !lab) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/adapter", "Mock DO adapter requires lab environment.");
        }
    }

    idx = 0;
    for (const auto& ai : doc.at("analog_inputs")) {
        const auto path = "/analog_inputs/" + std::to_string(idx++);
        check_id(ai, path);
        const auto dev = ai.at("device").get<std::string>();
        const auto channel = ai.at("channel").get<std::uint32_t>();
        if (!canonical_path(dev)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path + "/device", "Noncanonical IIO device path.");
        } else if (!analog_channels.insert(dev + ":" + std::to_string(channel)).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path + "/channel",
                      "The same analog device and channel is assigned more than once.");
        }
        const auto adapter = ai.at("adapter").get<std::string>();
        if (adapter != "linux_iio" && adapter != "mock_ai") {
            add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter", "Unsupported AI adapter.");
        } else if (adapter == "mock_ai" && !lab) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/adapter", "Mock AI adapter requires lab environment.");
        }
        const double min_v = ai.at("min_value").get<double>();
        const double max_v = ai.at("max_value").get<double>();
        if (!std::isfinite(min_v) || !std::isfinite(max_v) || min_v >= max_v) {
            add_error(result, DiagnosticCode::invalid_capability, path,
                      "Analog input min_value must be strictly less than max_value.");
        }
    }

    idx = 0;
    for (const auto& can : doc.at("can_ports")) {
        const auto path = "/can_ports/" + std::to_string(idx++);
        check_id(can, path);
        const auto iface = can.at("interface").get<std::string>();
        if (!net_or_can_ifaces.insert(iface).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path + "/interface",
                      "The same interface name is assigned more than once.");
        }
        const auto adapter = can.at("adapter").get<std::string>();
        if (adapter != "linux_socketcan" && adapter != "mock_can") {
            add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter", "Unsupported CAN adapter.");
        } else if (adapter == "mock_can" && !lab) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/adapter", "Mock CAN adapter requires lab environment.");
        }
    }
}

domain::ExtendedHardwareInventory build_v2_inventory(const Json& doc) {
    domain::ExtendedHardwareInventory ext;
    auto& inv = ext.base;
    inv.schema_version = doc.at("schema_version").get<std::uint32_t>();
    inv.profile_id = doc.at("profile_id").get<std::string>();
    inv.profile_revision = doc.at("profile_revision").get<std::uint32_t>();
    inv.environment = doc.value("environment", "production") == "lab"
        ? domain::Environment::lab : domain::Environment::production;
    const auto& board = doc.at("board");
    inv.board = {board.at("model").get<std::string>(), board.at("revision").get<std::string>(),
                 board.at("update_platform_id").get<std::string>()};

    for (const auto& port : doc.at("rs485_ports")) {
        inv.rs485_ports.push_back({port.at("id").get<std::string>(), port.at("device").get<std::string>(),
            port.at("adapter").get<std::string>(), port.at("required").get<bool>(),
            port.at("direction").at("backend").get<std::string>(),
            port.at("direction").value("rts_active_high", false)});
    }
    for (const auto& port : doc.at("ethernet_ports")) {
        const auto item = port.at("match").begin();
        const auto kind = item.key() == "name" ? domain::SelectorKind::interface_name
                        : item.key() == "mac_address" ? domain::SelectorKind::mac_address
                                                      : domain::SelectorKind::device_tree_path;
        auto sel = item.value().get<std::string>();
        if (kind == domain::SelectorKind::mac_address) { sel = lowercase(std::move(sel)); }
        inv.ethernet_ports.push_back({port.at("id").get<std::string>(), kind, std::move(sel), port.at("required").get<bool>()});
    }
    for (const auto* name : {"wifi", "bluetooth", "cellular", "rtc", "watchdog"}) {
        const auto& p = doc.at(name);
        inv.peripherals.push_back({name, p.at("present").get<bool>(), p.value("required", false),
            p.value("adapter", ""), p.value("device", ""), p.value("allowed_modes", std::vector<std::string>{})});
    }
    const auto& limits = doc.at("resource_limits");
    inv.resource_limits = {limits.at("max_configured_devices").get<std::uint32_t>(),
        limits.at("max_tcp_connections").get<std::uint32_t>(),
        limits.at("max_pending_control_requests").get<std::uint32_t>()};

    for (const auto& di : doc.at("digital_inputs")) {
        ext.digital_inputs.push_back({di.at("id").get<std::string>(), di.at("device").get<std::string>(),
            di.at("line").get<std::uint32_t>(), di.at("adapter").get<std::string>(),
            di.at("active_high").get<bool>(), di.at("debounce_ms").get<std::uint32_t>(),
            di.at("required").get<bool>()});
    }
    for (const auto& dout : doc.at("digital_outputs")) {
        ext.digital_outputs.push_back({dout.at("id").get<std::string>(), dout.at("device").get<std::string>(),
            dout.at("line").get<std::uint32_t>(), dout.at("adapter").get<std::string>(),
            dout.at("active_high").get<bool>(), dout.at("boot_state").get<bool>(),
            dout.at("safe_state").get<bool>(), dout.at("timeout_ms").get<std::uint32_t>(),
            dout.at("required").get<bool>()});
    }
    for (const auto& ai : doc.at("analog_inputs")) {
        ext.analog_inputs.push_back({ai.at("id").get<std::string>(), ai.at("device").get<std::string>(),
            ai.at("channel").get<std::uint32_t>(), ai.at("adapter").get<std::string>(),
            ai.at("unit").get<std::string>(), ai.at("min_value").get<double>(),
            ai.at("max_value").get<double>(), ai.at("required").get<bool>()});
    }
    for (const auto& can : doc.at("can_ports")) {
        ext.can_ports.push_back({can.at("id").get<std::string>(), can.at("interface").get<std::string>(),
            can.at("adapter").get<std::string>(), can.at("bitrate").get<std::uint32_t>(),
            can.at("protocol_profile").get<std::string>(), can.at("required").get<bool>()});
    }
    return ext;
}

}  // namespace

struct IoHardwareConfigLoader::Impl {
    const HardwareCapacityProfile capacity;
    HardwareConfigLoader v1_loader;
    nlohmann::json_schema::json_validator v2_validator;

    explicit Impl(HardwareCapacityProfile profile) : capacity(profile), v1_loader(profile) {
        v2_validator.set_root_schema(Json::parse(detail::hardware_v2_schema));
    }
};

IoHardwareConfigLoader::IoHardwareConfigLoader(HardwareCapacityProfile profile)
    : impl_(std::make_unique<Impl>(profile)) {}
IoHardwareConfigLoader::~IoHardwareConfigLoader() = default;

IoHardwareLoadResult IoHardwareConfigLoader::validate_text(std::string_view text) const {
    IoHardwareLoadResult result;
    if (text.size() > max_config_bytes) {
        add_error(result, DiagnosticCode::input_too_large, "", "Hardware config exceeds 1 MiB limit.");
        return result;
    }

    Json doc;
    bool duplicate_key = false;
    std::vector<std::unordered_set<std::string>> seen;
    try {
        doc = Json::parse(text, [&](int depth, Json::parse_event_t event, Json& val) {
            if (depth > static_cast<int>(max_json_depth)) { return false; }
            if (event == Json::parse_event_t::object_start) { seen.emplace_back(); }
            else if (event == Json::parse_event_t::key) {
                if (!seen.empty() && !seen.back().insert(val.get<std::string>()).second) {
                    duplicate_key = true;
                    return false;
                }
            } else if (event == Json::parse_event_t::object_end && !seen.empty()) { seen.pop_back(); }
            return true;
        });
    } catch (const Json::exception&) {
        add_error(result, DiagnosticCode::malformed_json, "", "Hardware config is not valid JSON.");
        return result;
    }
    if (duplicate_key) {
        add_error(result, DiagnosticCode::duplicate_json_key, "", "Hardware config contains duplicate JSON keys.");
        return result;
    }
    if (!doc.is_object()) {
        add_error(result, DiagnosticCode::malformed_json, "", "Hardware config must be a JSON object.");
        return result;
    }

    const auto version = doc.contains("schema_version") && doc.at("schema_version").is_number_unsigned()
        ? doc.at("schema_version").get<std::uint64_t>()
        : 0U;
    if (version == 1U) {
        auto v1 = impl_->v1_loader.validate_text(text);
        result.diagnostics = std::move(v1.diagnostics);
        if (v1.valid()) {
            domain::ExtendedHardwareInventory ext;
            ext.base = std::move(*v1.inventory);
            result.inventory = std::move(ext);
        }
        return result;
    }
    if (version != 2U) {
        add_error(result, DiagnosticCode::unsupported_schema_version, "/schema_version",
                  "Supported hardware schema versions are 1 and 2.");
        return result;
    }

    SchemaErrors handler(result);
    impl_->v2_validator.validate(doc, handler);
    if (!result.diagnostics.empty()) { return result; }

    validate_v2_semantics(doc, result);
    if (!result.diagnostics.empty()) { return result; }

    auto ext = build_v2_inventory(doc);
    if (auto cap_err = check_hardware_capacity(ext.base, impl_->capacity)) {
        result.diagnostics.push_back(std::move(*cap_err));
        return result;
    }
    result.inventory = std::move(ext);
    return result;
}

IoHardwareLoadResult IoHardwareConfigLoader::validate_file(const std::filesystem::path& path) const {
    const auto raw = platform::read_regular_file(path, max_config_bytes);
    if (!raw.successful()) {
        IoHardwareLoadResult result;
        add_error(result, DiagnosticCode::input_io_error, "", "Unable to read hardware config file.");
        return result;
    }
    return validate_text(raw.bytes);
}

std::string format_io_capabilities_json(const domain::ExtendedHardwareInventory& inventory,
    const domain::IoResolutionReport& resolution) {
    Json di = Json::array();
    Json dout = Json::array();
    Json ai = Json::array();
    Json can = Json::array();

    for (const auto& entry : resolution.entries) {
        Json row{{"id", entry.id}, {"adapter", entry.adapter}, {"required", entry.required},
            {"simulated", entry.simulated}, {"status", domain::to_string(entry.status)},
            {"reason", entry.reason}};
        switch (entry.kind) {
            case domain::IoPortKind::digital_input: di.push_back(std::move(row)); break;
            case domain::IoPortKind::digital_output: dout.push_back(std::move(row)); break;
            case domain::IoPortKind::analog_input: ai.push_back(std::move(row)); break;
            case domain::IoPortKind::can_port:
                row["protocol_profile"] = entry.protocol_profile;
                row["protocol_ready"] = entry.protocol_ready;
                can.push_back(std::move(row));
                break;
        }
    }

    Json doc{
        {"schema_version", inventory.base.schema_version},
        {"profile_id", inventory.base.profile_id},
        {"profile_revision", inventory.base.profile_revision},
        {"startup_blocked", resolution.startup_blocked},
        {"digital_inputs", std::move(di)},
        {"digital_outputs", std::move(dout)},
        {"analog_inputs", std::move(ai)},
        {"can_ports", std::move(can)}
    };
    return doc.dump();
}

}  // namespace sbk::edge::config
