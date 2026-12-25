#include <sbk_edge/config/polling_config.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/northbound/evn_telemetry.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <set>
#include <stdexcept>
#include <tuple>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;
void require(bool value) { if (!value) { throw std::invalid_argument("invalid_polling_document"); } }
Json parse(std::string_view bytes, std::size_t byte_limit = polling_document_max_bytes) {
    require(bytes.size() <= byte_limit);
    std::vector<std::set<std::string>> keys;
    try { return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 16);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { require(keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    }); } catch (const Json::exception&) { throw std::invalid_argument("invalid_polling_document"); }
}
void fields(const Json& value, std::initializer_list<std::string_view> names) {
    require(value.is_object() && value.size() == names.size());
    for (const auto name : names) { require(value.contains(name)); }
}
std::uint64_t number(const Json& value, std::uint64_t minimum, std::uint64_t maximum) {
    require(value.is_number_unsigned() || (value.is_number_integer() && value.get<std::int64_t>() >= 0));
    const auto result = value.get<std::uint64_t>();
    require(result >= minimum && result <= maximum);
    return result;
}
std::string token(const Json& value) {
    require(value.is_string());
    auto result = value.get<std::string>();
    require(!result.empty() && result.size() <= 64 && std::ranges::all_of(result, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    }));
    return result;
}
void ipv4(const Json& value) {
    require(value.is_string());
    const auto text = value.get<std::string>();
    std::string_view remaining(text);
    for (unsigned index = 0; index < 4; ++index) {
        const auto dot = remaining.find('.');
        const auto part = remaining.substr(0, dot);
        unsigned octet{};
        const auto converted = std::from_chars(part.data(), part.data() + part.size(), octet);
        require(!part.empty() && part.size() <= 3 && (part.size() == 1 || part.front() != '0') &&
            converted.ec == std::errc{} && converted.ptr == part.data() + part.size() && octet <= 255 &&
            ((dot == remaining.npos) == (index == 3)));
        if (index == 0) { require(octet > 0 && octet < 224); }
        if (dot != remaining.npos) { remaining.remove_prefix(dot + 1); }
    }
}
}

PollingProfileCatalog::PollingProfileCatalog(const std::filesystem::path& path) {
    const auto bytes = platform::read_regular_file(path, polling_document_max_bytes);
    require(bytes.successful());
    const auto catalog = parse(bytes.bytes);
    fields(catalog, {"schema_version", "profiles"});
    require(number(catalog.at("schema_version"), 1, 1) == 1);
    require(catalog.at("profiles").is_array() && !catalog.at("profiles").empty() && catalog.at("profiles").size() <= 32);
    std::set<std::pair<std::string, std::uint32_t>> seen;
    for (const auto& item : catalog.at("profiles")) {
        fields(item, {"id", "revision", "path"});
        const auto id = token(item.at("id"));
        const auto revision = static_cast<std::uint32_t>(number(item.at("revision"), 1, UINT32_MAX));
        require(seen.emplace(id, revision).second);
        require(item.at("path").is_string());
        const auto text = item.at("path").get<std::string>();
        require(text.size() <= 512 && text.find('\0') == text.npos);
        const auto file = std::filesystem::path(text);
        require(file.is_absolute());
        auto loaded = profiles::load_modbus_read_profile_file(file);
        require(loaded.profile && loaded.profile->id() == id && loaded.profile->revision() == revision);
        profiles_.push_back({file, std::shared_ptr<const profiles::ModbusReadProfile>{std::move(loaded.profile)}});
    }
}
const PollingProfile& PollingProfileCatalog::find(std::string_view id, std::uint32_t revision) const {
    const auto found = std::ranges::find_if(profiles_, [&](const auto& value) {
        return value.profile->id() == id && value.profile->revision() == revision;
    });
    if (found == profiles_.end()) { throw std::invalid_argument("unknown_polling_profile"); }
    return *found;
}
std::size_t polling_device_limit(const domain::HardwareProfile& hardware, PollingFormat format) {
    if (format == PollingFormat::v1) { return polling_v1_max_devices; }
    require(hardware.inventory().environment == domain::Environment::lab);
    return std::min({polling_v2_lab_max_devices, northbound::max_evn_sources,
        static_cast<std::size_t>(hardware.inventory().resource_limits.max_configured_devices)});
}
namespace {
std::string validate_polling_json(Json document, const domain::HardwareProfile& hardware,
    const PollingProfileCatalog& catalog, PollingFormat format) {
    fields(document, {"schema_version", "poll_interval_ms", "max_age_ms", "max_skew_ms", "tcp_endpoints", "devices"});
    const auto schema = format == PollingFormat::v2_lab ? 2U : 1U;
    require(number(document.at("schema_version"), schema, schema) == schema);
    (void)number(document.at("poll_interval_ms"), 100, 1000);
    const auto age = number(document.at("max_age_ms"), 100, 5000);
    const auto skew = number(document.at("max_skew_ms"), 0, age);
    require(document.at("tcp_endpoints").is_array() && document.at("tcp_endpoints").size() <= 16);
    std::set<std::string> endpoint_ids;
    std::set<std::pair<std::string, std::uint16_t>> addresses;
    for (const auto& item : document.at("tcp_endpoints")) {
        fields(item, {"id", "address", "port"});
        require(endpoint_ids.insert(token(item.at("id"))).second);
        ipv4(item.at("address"));
        const auto port = static_cast<std::uint16_t>(number(item.at("port"), 1, UINT16_MAX));
        require(addresses.emplace(item.at("address").get<std::string>(), port).second);
    }
    require(document.at("devices").is_array() && !document.at("devices").empty() &&
        document.at("devices").size() <= polling_device_limit(hardware, format));
    std::set<std::uint32_t> ids;
    std::set<std::tuple<std::string, std::string, std::uint8_t>> stations;
    std::vector<northbound::EvnPowerSource> sources;
    domain::RuntimeEpoch epoch{};
    epoch.bytes[0] = 1;
    for (const auto& item : document.at("devices")) {
        fields(item, {"id", "role", "profile", "transport", "endpoint", "unit", "power_point", "inverted"});
        const auto id = static_cast<std::uint32_t>(number(item.at("id"), 1, UINT32_MAX));
        require(ids.insert(id).second);
        fields(item.at("profile"), {"id", "revision"});
        const auto& profile = *catalog.find(token(item.at("profile").at("id")),
            static_cast<std::uint32_t>(number(item.at("profile").at("revision"), 1, UINT32_MAX))).profile;
        const auto transport = token(item.at("transport"));
        require(transport == "rtu" || transport == "tcp");
        require(profile.transport() == (transport == "rtu" ? profiles::ReadTransport::rtu : profiles::ReadTransport::tcp));
        const auto endpoint = token(item.at("endpoint"));
        if (transport == "rtu") {
            require(std::ranges::any_of(hardware.inventory().rs485_ports, [&](const auto& port) { return port.id == endpoint; }));
        } else { require(endpoint_ids.contains(endpoint)); }
        const auto unit = static_cast<std::uint8_t>(number(item.at("unit"), 1, 247));
        require(stations.emplace(transport, endpoint, unit).second);
        const auto* point = domain::find_point_definition(token(item.at("power_point")));
        require(point != nullptr);
        require(std::ranges::any_of(profile.blocks(), [&](const auto& block) {
            return std::ranges::any_of(block.points, [&](const auto& value) { return value.key == domain::PointKey{point->id}; });
        }));
        const auto role = token(item.at("role"));
        require(role == "pcc" || role == "pv" || role == "pcs");
        require(item.at("inverted").is_boolean());
        sources.push_back({{epoch, id, 1, 1}, role == "pcc" ? northbound::EvnSourceRole::pcc :
            role == "pv" ? northbound::EvnSourceRole::pv : northbound::EvnSourceRole::pcs,
            {point->id}, item.at("inverted").get<bool>(), nullptr});
    }
    const auto now = std::chrono::steady_clock::now();
    require(northbound::project_evn_telemetry({{epoch, 1}, 1, now, std::chrono::milliseconds{age}, std::chrono::milliseconds{skew}}, sources).value.has_value());
    auto& devices = document.at("devices").get_ref<Json::array_t&>();
    std::ranges::sort(devices, [](const auto& a, const auto& b) { return a.at("id").template get<std::uint32_t>() < b.at("id").template get<std::uint32_t>(); });
    auto& endpoints = document.at("tcp_endpoints").get_ref<Json::array_t&>();
    std::ranges::sort(endpoints, [](const auto& a, const auto& b) { return a.at("id").template get<std::string>() < b.at("id").template get<std::string>(); });
    auto result = document.dump();
    require(result.size() <= polling_document_max_bytes);
    return result;
}
}
std::string validate_polling_document(std::string_view bytes, const domain::HardwareProfile& hardware,
    const PollingProfileCatalog& catalog, PollingFormat format) {
    return validate_polling_json(parse(bytes), hardware, catalog, format);
}
std::string validate_stored_polling_v2(std::string_view bytes, const domain::HardwareProfile& hardware,
    const PollingProfileCatalog& catalog) {
    return validate_polling_json(parse(bytes, polling_generation_max_bytes), hardware, catalog, PollingFormat::v2_lab);
}
std::string resolve_polling_document(std::string_view bytes, const domain::HardwareProfile& hardware,
    const PollingProfileCatalog& catalog, std::span<const PollingPortBinding> bindings, std::uint64_t revision,
    PollingFormat format) {
    require(revision != 0 && bindings.size() <= hardware.inventory().rs485_ports.size());
    auto document = parse(validate_polling_document(bytes, hardware, catalog, format));
    auto serial = Json::array();
    std::set<std::string> ids;
    for (const auto& binding : bindings) {
        require(ids.insert(binding.port_id).second && binding.path.is_absolute() &&
            std::ranges::any_of(hardware.inventory().rs485_ports, [&](const auto& port) { return port.id == binding.port_id; }));
        serial.push_back({{"port_id", binding.port_id}, {"path", binding.path.string()}});
    }
    for (const auto& port : hardware.inventory().rs485_ports) { require(!port.required || ids.contains(port.id)); }
    for (const auto& device : document.at("devices")) {
        require(device.at("transport") != "rtu" || ids.contains(device.at("endpoint").get<std::string>()));
    }
    document["rs485"] = std::move(serial);
    document["site_revision"] = revision;
    return document.dump();
}
}  // namespace sbk::edge::config
