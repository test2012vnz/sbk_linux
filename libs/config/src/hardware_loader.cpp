#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/platform/file_input.hpp>

#include "hardware_schema.hpp"

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;
using domain::DiagnosticCode;

void add_error(ValidationResult& result, DiagnosticCode code, std::string path,
               std::string message) {
    if (result.diagnostics.size() < max_diagnostics) {
        result.diagnostics.push_back({code, std::move(path), std::move(message)});
    }
}

ValidationResult failure(DiagnosticCode code, std::string message) {
    ValidationResult result;
    add_error(result, code, "", std::move(message));
    return result;
}

class ParseRejection final : public std::runtime_error {
public:
    ParseRejection(DiagnosticCode code, const char* message)
        : std::runtime_error(message), code_(code) {}
    [[nodiscard]] DiagnosticCode code() const noexcept { return code_; }

private:
    DiagnosticCode code_;
};

class SchemaErrors final : public nlohmann::json_schema::basic_error_handler {
public:
    explicit SchemaErrors(ValidationResult& result) : result_(result) {}
    void error(const Json::json_pointer& pointer, const Json& instance,
               const std::string& message) override {
        nlohmann::json_schema::basic_error_handler::error(pointer, instance, message);
        // Do not echo untrusted instance values from upstream error messages.
        add_error(result_, DiagnosticCode::schema_violation, pointer.to_string(),
                  "Value does not satisfy hardware schema v1; check type, required fields and bounds.");
    }

private:
    ValidationResult& result_;
};

bool canonical_path(const std::string& value) {
    const std::filesystem::path path(value);
    if (value.empty() || value.back() == '/' || !path.is_absolute() || path.lexically_normal().generic_string() != value) {
        return false;
    }
    return std::none_of(path.begin(), path.end(), [](const auto& part) {
        return part == "." || part == "..";
    });
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

void validate_semantics(const Json& document, ValidationResult& result) {
    std::unordered_set<std::string> ids;
    std::unordered_set<std::string> devices;
    std::unordered_set<std::string> ethernet_selectors;
    const bool lab = document.value("environment", "production") == "lab";

    const auto check_id = [&](const Json& port, const std::string& path) {
        if (!ids.insert(port.at("id").get<std::string>()).second) {
            add_error(result, DiagnosticCode::duplicate_resource_id, path + "/id",
                      "Port IDs must be unique across resource collections.");
        }
    };
    const auto check_device = [&](const std::string& device, const std::string& path) {
        if (!canonical_path(device)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path,
                      "Use an absolute canonical device path without traversal or redundant separators.");
        } else if (!devices.insert(device).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path,
                      "The same declared device path is assigned more than once.");
        }
    };

    std::size_t index = 0;
    for (const auto& port : document.at("rs485_ports")) {
        const auto path = "/rs485_ports/" + std::to_string(index++);
        check_id(port, path);
        check_device(port.at("device").get<std::string>(), path + "/device");
        const auto adapter = port.at("adapter").get<std::string>();
        const auto backend = port.at("direction").at("backend").get<std::string>();
        if (adapter != "linux_termios" && adapter != "mock_rs485") {
            add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter",
                      "RS485 adapter is not recognized by this validation build.");
        } else if (adapter == "mock_rs485" && !lab) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/adapter",
                      "Mock adapters require an explicit lab environment.");
        }
        if ((adapter == "linux_termios" && backend != "kernel_rs485") ||
            (adapter == "mock_rs485" && backend != "mock")) {
            add_error(result, DiagnosticCode::invalid_adapter_binding, path + "/direction",
                      "RS485 direction backend does not match the adapter.");
        }
    }

    index = 0;
    for (const auto& port : document.at("ethernet_ports")) {
        const auto path = "/ethernet_ports/" + std::to_string(index++);
        check_id(port, path);
        const auto& match = port.at("match");
        const auto item = match.begin();
        auto value = item.value().get<std::string>();
        if (item.key() == "mac_address") {
            value = lowercase(std::move(value));
        } else if (item.key() == "of_path" && !canonical_path(value)) {
            add_error(result, DiagnosticCode::noncanonical_device_path, path + "/match/of_path",
                      "Use an absolute canonical device-tree path.");
        }
        if (!ethernet_selectors.insert(item.key() + ":" + value).second) {
            add_error(result, DiagnosticCode::duplicate_resource_selector, path + "/match",
                      "The same declared Ethernet selector is assigned more than once.");
        }
    }

    for (const auto* name : {"wifi", "bluetooth", "cellular", "rtc", "watchdog"}) {
        const auto& peripheral = document.at(name);
        const auto path = "/" + std::string(name);
        if (!peripheral.at("present").get<bool>() && peripheral.value("required", false)) {
            add_error(result, DiagnosticCode::invalid_capability, path + "/required",
                      "An absent peripheral cannot be required.");
        }
        if (peripheral.contains("device")) {
            check_device(peripheral.at("device").get<std::string>(), path + "/device");
        }
        if (peripheral.contains("adapter")) {
            const std::string expected = std::string(name) == "wifi" ? "linux_wifi" :
                                         std::string(name) == "bluetooth" ? "bluez" :
                                         "modem_manager";
            if (peripheral.at("adapter") != expected) {
                add_error(result, DiagnosticCode::unsupported_adapter, path + "/adapter",
                          "Peripheral adapter is not recognized by this validation build.");
            }
        }
    }
}

domain::HardwareInventory make_inventory(const Json& document) {
    domain::HardwareInventory inventory;
    inventory.schema_version = document.at("schema_version").get<std::uint32_t>();
    inventory.profile_id = document.at("profile_id").get<std::string>();
    inventory.profile_revision = document.at("profile_revision").get<std::uint32_t>();
    inventory.environment = document.value("environment", "production") == "lab"
        ? domain::Environment::lab : domain::Environment::production;
    const auto& board = document.at("board");
    inventory.board = {board.at("model").get<std::string>(),
                       board.at("revision").get<std::string>(),
                       board.at("update_platform_id").get<std::string>()};
    for (const auto& port : document.at("rs485_ports")) {
        inventory.rs485_ports.push_back({
            port.at("id").get<std::string>(), port.at("device").get<std::string>(),
            port.at("adapter").get<std::string>(), port.at("required").get<bool>(),
            port.at("direction").at("backend").get<std::string>(),
            port.at("direction").value("rts_active_high", false)});
    }
    for (const auto& port : document.at("ethernet_ports")) {
        const auto item = port.at("match").begin();
        const auto kind = item.key() == "name" ? domain::SelectorKind::interface_name :
                          item.key() == "mac_address" ? domain::SelectorKind::mac_address :
                          domain::SelectorKind::device_tree_path;
        auto selector = item.value().get<std::string>();
        if (kind == domain::SelectorKind::mac_address) {
            selector = lowercase(std::move(selector));
        }
        inventory.ethernet_ports.push_back({
            port.at("id").get<std::string>(), kind, std::move(selector),
            port.at("required").get<bool>()});
    }
    for (const auto* name : {"wifi", "bluetooth", "cellular", "rtc", "watchdog"}) {
        const auto& peripheral = document.at(name);
        inventory.peripherals.push_back({
            name, peripheral.at("present").get<bool>(), peripheral.value("required", false),
            peripheral.value("adapter", ""), peripheral.value("device", ""),
            peripheral.value("allowed_modes", std::vector<std::string>{})});
    }
    const auto& limits = document.at("resource_limits");
    inventory.resource_limits = {
        limits.at("max_configured_devices").get<std::uint32_t>(),
        limits.at("max_tcp_connections").get<std::uint32_t>(),
        limits.at("max_pending_control_requests").get<std::uint32_t>()};
    return inventory;
}
}  // namespace

struct HardwareConfigLoader::Impl {
    const HardwareCapacityProfile capacity;
    nlohmann::json_schema::json_validator validator;
    explicit Impl(HardwareCapacityProfile profile) : capacity(profile) {
        validator.set_root_schema(Json::parse(detail::hardware_schema));
    }
};

std::optional<domain::Diagnostic> check_hardware_capacity(const domain::HardwareInventory& inventory,
                                                           HardwareCapacityProfile profile) {
    constexpr std::size_t max_low_memory_ethernet_ports = 2;
    const auto count = inventory.ethernet_ports.size();
    if (profile != HardwareCapacityProfile::low_memory_256_mib || count <= max_low_memory_ethernet_ports) {
        return std::nullopt;
    }
    return domain::Diagnostic{DiagnosticCode::hardware_capacity_exceeded, "/ethernet_ports",
        "Profile 256 MiB supports at most " + std::to_string(max_low_memory_ethernet_ports) +
        " Ethernet ports; hardware config declares " + std::to_string(count) + "."};
}

HardwareConfigLoader::HardwareConfigLoader() : HardwareConfigLoader(HardwareCapacityProfile::standard) {}
HardwareConfigLoader::HardwareConfigLoader(HardwareCapacityProfile profile) : impl_(std::make_unique<Impl>(profile)) {}
HardwareConfigLoader::~HardwareConfigLoader() = default;

ValidationResult HardwareConfigLoader::validate_text(std::string_view text) const {
    if (text.size() > max_config_bytes) {
        return failure(DiagnosticCode::input_too_large, "Hardware config exceeds the 1 MiB limit.");
    }
    Json document;
    std::size_t events = 0;
    std::vector<std::unordered_set<std::string>> object_keys;
    const auto callback = [&](int depth, Json::parse_event_t event, Json& parsed) {
        if (depth > max_json_depth || ++events > max_parse_events) {
            throw ParseRejection(DiagnosticCode::input_too_complex,
                                 "Hardware config exceeds the nesting or parse-event limit.");
        }
        if (event == Json::parse_event_t::object_start) {
            object_keys.emplace_back();
        } else if (event == Json::parse_event_t::key) {
            const auto& key = parsed.get_ref<const std::string&>();
            if (key.size() > 128 || object_keys.back().size() >= 128) {
                throw ParseRejection(DiagnosticCode::input_too_complex,
                                     "Object key length or member count exceeds the limit.");
            }
            if (!object_keys.back().insert(key).second) {
                throw ParseRejection(DiagnosticCode::duplicate_json_key,
                                     "Duplicate JSON object member is not allowed.");
            }
        } else if (event == Json::parse_event_t::object_end) {
            object_keys.pop_back();
        } else if (event == Json::parse_event_t::value && parsed.is_string() &&
                   parsed.get_ref<const std::string&>().size() > max_json_string_bytes) {
            // Bound string work before schema regex validation sees untrusted data.
            throw ParseRejection(DiagnosticCode::input_too_complex,
                                 "JSON string exceeds the validation work limit.");
        }
        return true;
    };
    try {
        document = Json::parse(text.begin(), text.end(), callback);
    } catch (const ParseRejection& error) {
        return failure(error.code(), error.what());
    } catch (const Json::exception&) {
        return failure(DiagnosticCode::malformed_json, "Hardware config is not valid UTF-8 JSON.");
    }

    if (document.is_object() && document.contains("schema_version") &&
        document.at("schema_version").is_number_integer() &&
        document.at("schema_version") != 1) {
        return failure(DiagnosticCode::unsupported_schema_version,
                       "This build only accepts hardware schema version 1.");
    }
    ValidationResult result;
    SchemaErrors handler(result);
    impl_->validator.validate(document, handler);
    if (handler) {
        return result;
    }
    validate_semantics(document, result);
    if (result.diagnostics.empty()) {
        auto inventory = make_inventory(document);
        if (auto diagnostic = check_hardware_capacity(inventory, impl_->capacity)) {
            result.diagnostics.push_back(std::move(*diagnostic));
        } else {
            result.inventory = std::move(inventory);
        }
    }
    return result;
}

namespace {
std::optional<std::string> read_input(const std::filesystem::path& path, ValidationResult& error_result) {
    auto loaded = platform::read_regular_file(path, max_config_bytes);
    if (!loaded.successful()) {
        if (loaded.error == platform::FileInputError::too_large) {
            error_result = failure(DiagnosticCode::input_too_large, "Hardware config exceeds the 1 MiB limit.");
        } else {
            error_result = failure(DiagnosticCode::input_io_error, "Hardware config must be an accessible regular file.");
        }
        return std::nullopt;
    }
    return std::move(loaded.bytes);
}
}  // namespace

ValidationResult HardwareConfigLoader::load_file(const std::filesystem::path& path) const {
    ValidationResult error_result;
    const auto text = read_input(path, error_result);
    return text ? validate_text(*text) : std::move(error_result);
}

ProfileLoadResult HardwareConfigLoader::load_profile_text(std::string_view text) const {
    return load_profile_text(text, OpenSslProfileHasher{});
}
ProfileLoadResult HardwareConfigLoader::load_profile_text(std::string_view text, const ProfileHasher& hasher) const {
    if (text.size() > max_config_bytes) { return {nullptr, validate_text(text).diagnostics, std::nullopt}; }
    const std::string buffer(text);
    auto validated = validate_text(buffer);
    if (!validated.valid()) { return {nullptr, std::move(validated.diagnostics), std::nullopt}; }
    try {
        const auto hash = hasher.digest(buffer);
        if (!hash || hash->size() != 64 || !std::all_of(hash->begin(), hash->end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            })) { return {nullptr, {}, ProfileLoadFailure::hash_failed}; }
        return {std::shared_ptr<const domain::HardwareProfile>(new domain::HardwareProfile(*validated.inventory, *hash)), {}, std::nullopt};
    } catch (const std::exception&) {
        // Do not echo provider exceptions or input bytes.
        return {nullptr, {}, ProfileLoadFailure::hash_failed};
    }
}
ProfileLoadResult HardwareConfigLoader::load_profile_file(const std::filesystem::path& path) const {
    return load_profile_file(path, OpenSslProfileHasher{});
}
ProfileLoadResult HardwareConfigLoader::load_profile_file(const std::filesystem::path& path, const ProfileHasher& hasher) const {
    ValidationResult error_result;
    const auto text = read_input(path, error_result);
    return text ? load_profile_text(*text, hasher) : ProfileLoadResult{nullptr, std::move(error_result.diagnostics), std::nullopt};
}
}  // namespace sbk::edge::config
