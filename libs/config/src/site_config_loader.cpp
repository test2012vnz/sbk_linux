#include <sbk_edge/config/site_config_loader.hpp>

#include "site_config_schemas.hpp"

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <new>
#include <numeric>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;
using Code = SiteConfigDiagnosticCode;
using Outcome = SiteConfigOutcome;

const char* message(Code code) {
    switch (code) {
    case Code::invalid_bundle: return "Supply exactly site.json and network.json once each.";
    case Code::invalid_profile: return "A validated hardware profile is required.";
    case Code::unsupported_group: return "This build supports only site.json and network.json.";
    case Code::unsupported_version: return "This build supports only schema version 1.";
    case Code::input_too_large: return "Input or normalized output exceeds the document byte budget.";
    case Code::input_too_complex: return "JSON exceeds the depth, event or decoded string budget.";
    case Code::duplicate_key: return "Duplicate JSON object members are not allowed.";
    case Code::malformed_json: return "Input must be a single valid UTF-8 JSON document.";
    case Code::schema_violation: return "Check the schema types, required fields, exact keys and bounds.";
    case Code::invalid_site_text: return "Site text violates the ID, UTF-8 byte or control-character policy.";
    case Code::invalid_port_binding: return "List every hardware Ethernet port ID exactly once.";
    case Code::invalid_ipv4: return "IPv4 host, prefix, gateway or DNS violates the supported address policy.";
    case Code::invalid_network_topology: return "Multiple WAN ports or overlapping static networks are unsupported.";
    }
    return "Invalid configuration.";
}
void add(SiteConfigLoadResult& result, Code code, std::string location) {
    if (result.diagnostics.size() < site_config_max_diagnostics) {
        result.diagnostics.push_back({code, std::move(location), message(code)});
    }
}
SiteConfigLoadResult failure(Outcome outcome, Code code, std::string location) {
    SiteConfigLoadResult result{outcome, {}, nullptr};
    add(result, code, std::move(location));
    return result;
}
struct ParseRejection { Code code; };

Json parse(std::string_view bytes, std::size_t& events) {
    if (bytes.find('\0') != bytes.npos) { throw ParseRejection{Code::malformed_json}; }
    std::vector<std::unordered_set<std::string>> keys;
    const auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > site_config_max_depth || ++events > site_config_max_events) {
            throw ParseRejection{Code::input_too_complex};
        }
        if (event == Json::parse_event_t::object_start) {
            keys.emplace_back();
        } else if (event == Json::parse_event_t::key) {
            const auto& key = value.get_ref<const std::string&>();
            if (key.size() > site_config_max_string_bytes) { throw ParseRejection{Code::input_too_complex}; }
            if (!keys.back().insert(key).second) { throw ParseRejection{Code::duplicate_key}; }
        } else if (event == Json::parse_event_t::object_end) {
            keys.pop_back();
        } else if (event == Json::parse_event_t::value && value.is_string() &&
                   value.get_ref<const std::string&>().size() > site_config_max_string_bytes) {
            throw ParseRejection{Code::input_too_complex};
        }
        return true;
    };
    return Json::parse(bytes.begin(), bytes.end(), callback);
}

class SchemaErrors final : public nlohmann::json_schema::error_handler {
public:
    SchemaErrors(SiteConfigLoadResult& result, std::string location)
        : result_(result), location_(std::move(location)) {}
    void error(const Json::json_pointer&, const Json&, const std::string&) override {
        // Upstream pointers/messages can contain unknown keys and values.
        // Deliberately retain only an allowlisted document name.
        add(result_, Code::schema_violation, location_);
    }
private:
    SiteConfigLoadResult& result_;
    std::string location_;
};

bool ascii_alphanumeric(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}
bool site_text(const std::string& text, std::size_t limit, bool nonblank) {
    if (text.size() > limit || std::any_of(text.begin(), text.end(), [](unsigned char ch) {
        return ch < 32 || ch == 127;
    })) { return false; }
    return !nonblank || std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch != ' '; });
}
std::optional<SiteConfig> site_config(Json& document, SiteConfigLoadResult& result) {
    SiteConfig site;
    if (!document.at("site_id").is_null()) {
        site.site_id = document.at("site_id").get<std::string>();
        const auto& id = *site.site_id;
        if (id.empty() || id.size() > 64 || !ascii_alphanumeric(static_cast<unsigned char>(id.front())) ||
            !std::all_of(id.begin(), id.end(), [](unsigned char ch) {
                return ascii_alphanumeric(ch) || ch == '_' || ch == '-';
            })) {
            add(result, Code::invalid_site_text, "site.json/site_id");
            return std::nullopt;
        }
    }
    site.display_name = document.at("display_name").get<std::string>();
    if (!site_text(site.display_name, 128, true)) {
        add(result, Code::invalid_site_text, "site.json/display_name");
        return std::nullopt;
    }
    if (document.contains("description")) {
        auto description = document.at("description").get<std::string>();
        if (!site_text(description, 512, false)) {
            add(result, Code::invalid_site_text, "site.json/description");
            return std::nullopt;
        }
        if (description.empty()) { document.erase("description"); }
        else { site.description = std::move(description); }
    }
    return site;
}

std::optional<std::uint32_t> ipv4(std::string_view text) {
    std::uint32_t address = 0;
    std::size_t start = 0;
    for (unsigned octet = 0; octet < 4; ++octet) {
        const auto dot = text.find('.', start);
        if ((octet == 3) != (dot == std::string_view::npos)) { return std::nullopt; }
        const auto end = dot == std::string_view::npos ? text.size() : dot;
        const auto size = end - start;
        if (size == 0 || size > 3 || (size > 1 && text[start] == '0')) { return std::nullopt; }
        std::uint32_t value = 0;
        for (auto index = start; index < end; ++index) {
            if (text[index] < '0' || text[index] > '9') { return std::nullopt; }
            value = value * 10U + static_cast<std::uint32_t>(text[index] - '0');
        }
        if (value > 255) { return std::nullopt; }
        address = (address << 8U) | value;
        start = end + 1;
    }
    const auto first = address >> 24U;
    if (first == 0 || first == 127 || first >= 224) { return std::nullopt; }
    return address;
}
bool subnet_host(std::uint32_t address, std::uint32_t mask) {
    const auto host = address & ~mask;
    return host != 0 && host != ~mask;
}
struct Subnet { std::uint32_t first; std::uint32_t last; };

std::optional<NetworkConfig> network_config(Json& document, const domain::HardwareProfile& profile,
                                           SiteConfigLoadResult& result) {
    auto& entries = document.at("ethernet");
    const auto& ports = profile.inventory().ethernet_ports;
    if (entries.size() != ports.size()) {
        add(result, Code::invalid_port_binding, "network.json/ethernet");
        return std::nullopt;
    }
    NetworkConfig network;
    network.ethernet.reserve(entries.size());
    std::unordered_set<std::string_view> seen;
    seen.reserve(entries.size());
    std::vector<Subnet> subnets;
    bool has_wan = false;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];
        const auto location = "network.json/ethernet/" + std::to_string(index);
        const auto& id = entry.at("port_id").get_ref<const std::string&>();
        if (!seen.insert(id).second || std::none_of(ports.begin(), ports.end(), [&](const auto& port) {
                return port.id == id;
            })) {
            add(result, Code::invalid_port_binding, location + "/port_id");
            return std::nullopt;
        }
        const auto role = entry.at("role").get<std::string>();
        EthernetConfig port{id, EthernetRole::disabled, std::nullopt};
        if (role == "disabled") { network.ethernet.push_back(std::move(port)); continue; }
        port.role = role == "wan" ? EthernetRole::wan : EthernetRole::lan;
        if (port.role == EthernetRole::wan) {
            if (has_wan) {
                add(result, Code::invalid_network_topology, location + "/role");
                return std::nullopt;
            }
            has_wan = true;
        }
        const auto& ip = entry.at("ipv4");
        port.ipv4 = Ipv4Config{};
        if (ip.at("mode") == "static") {
            const auto address = ipv4(ip.at("address").get_ref<const std::string&>());
            if (!ip.at("prefix_length").is_number_integer() || ip.at("prefix_length") < 1 || ip.at("prefix_length") > 30) {
                add(result, Code::schema_violation, location + "/ipv4/prefix_length");
                return std::nullopt;
            }
            const auto prefix = ip.at("prefix_length").get<unsigned>();
            const std::uint32_t mask = UINT32_MAX << (32U - prefix);
            if (!address || !subnet_host(*address, mask)) {
                add(result, Code::invalid_ipv4, location + "/ipv4/address");
                return std::nullopt;
            }
            StaticIpv4Config config{ip.at("address").get<std::string>(), static_cast<std::uint8_t>(prefix), {}, {}};
            if (ip.contains("gateway")) {
                config.gateway = ip.at("gateway").get<std::string>();
                const auto gateway = ipv4(*config.gateway);
                if (port.role != EthernetRole::wan || !gateway || !subnet_host(*gateway, mask) ||
                    *gateway == *address || (*gateway & mask) != (*address & mask)) {
                    add(result, Code::invalid_ipv4, location + "/ipv4/gateway");
                    return std::nullopt;
                }
            }
            if (ip.contains("dns")) {
                config.dns.emplace();
                for (const auto& resolver : ip.at("dns")) {
                    const auto& text = resolver.get_ref<const std::string&>();
                    if (!ipv4(text)) {
                        add(result, Code::invalid_ipv4, location + "/ipv4/dns");
                        return std::nullopt;
                    }
                    config.dns->push_back(text);
                }
            }
            const Subnet subnet{*address & mask, *address | ~mask};
            if (std::any_of(subnets.begin(), subnets.end(), [&](const auto& prior) {
                    return subnet.first <= prior.last && prior.first <= subnet.last;
                })) {
                add(result, Code::invalid_network_topology, location + "/ipv4");
                return std::nullopt;
            }
            subnets.push_back(subnet);
            port.ipv4->mode = Ipv4Mode::static_address;
            port.ipv4->static_config = std::move(config);
        }
        network.ethernet.push_back(std::move(port));
    }
    seen.clear();
    std::vector<std::size_t> order(entries.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](auto a, auto b) { return network.ethernet[a].port_id < network.ethernet[b].port_id; });
    Json sorted = Json::array();
    sorted.get_ref<Json::array_t&>().reserve(order.size());
    std::vector<EthernetConfig> typed;
    typed.reserve(order.size());
    for (const auto index : order) {
        sorted.push_back(std::move(entries[index]));
        typed.push_back(std::move(network.ethernet[index]));
    }
    entries = std::move(sorted);
    network.ethernet = std::move(typed);
    return network;
}
}  // namespace

struct SiteConfigLoader::Impl {
    nlohmann::json_schema::json_validator site_validator;
    nlohmann::json_schema::json_validator network_validator;
    Impl() {
        site_validator.set_root_schema(Json::parse(detail::site_schema));
        network_validator.set_root_schema(Json::parse(detail::network_schema));
    }
};
ValidatedSiteBundle::ValidatedSiteBundle(SiteConfig site, NetworkConfig network,
    std::array<SiteConfigDocument, 2> documents, std::string hardware_profile_digest)
    : site_(std::move(site)), network_(std::move(network)), documents_(std::move(documents)),
      hardware_profile_digest_(std::move(hardware_profile_digest)) {}
SiteConfigLoader::SiteConfigLoader() : impl_(std::make_unique<Impl>()) {}
SiteConfigLoader::~SiteConfigLoader() = default;

SiteConfigLoadResult SiteConfigLoader::load(std::span<const SiteConfigInput> documents,
    std::shared_ptr<const domain::HardwareProfile> hardware_profile) const {
    try {
        if (!hardware_profile) { return failure(Outcome::invalid, Code::invalid_profile, "<bundle>"); }
        // Reject unbounded caller lists before scanning them; no input names are copied.
        if (documents.size() > 8) { return failure(Outcome::capacity, Code::input_too_complex, "<bundle>"); }
        std::optional<std::string_view> site_bytes;
        std::optional<std::string_view> network_bytes;
        for (const auto& input : documents) {
            if (input.name != "site.json" && input.name != "network.json") {
                return failure(Outcome::unsupported, Code::unsupported_group, "<bundle>");
            }
            auto& target = input.name == "site.json" ? site_bytes : network_bytes;
            if (target) { return failure(Outcome::invalid, Code::invalid_bundle, "<bundle>"); }
            target = input.bytes;
            const auto limit = input.name == "site.json" ? site_document_max_bytes : network_document_max_bytes;
            if (input.bytes.size() > limit) {
                return failure(Outcome::capacity, Code::input_too_large, std::string(input.name));
            }
        }
        if (!site_bytes || !network_bytes) { return failure(Outcome::invalid, Code::invalid_bundle, "<bundle>"); }
        std::size_t events = 0;
        Json site_document;
        Json network_document;
        std::string_view parsing_name = "site.json";
        try {
            site_document = parse(*site_bytes, events);
            parsing_name = "network.json";
            network_document = parse(*network_bytes, events);
        } catch (const ParseRejection& rejection) {
            const auto outcome = rejection.code == Code::input_too_complex ? Outcome::capacity : Outcome::invalid;
            return failure(outcome, rejection.code, std::string(parsing_name));
        } catch (const Json::exception&) {
            return failure(Outcome::invalid, Code::malformed_json, std::string(parsing_name));
        }
        for (const auto& item : {std::pair{"site.json", &site_document}, std::pair{"network.json", &network_document}}) {
            const auto& document = *item.second;
            if (document.is_object() && document.contains("schema_version")) {
                if (!document.at("schema_version").is_number_integer()) {
                    return failure(Outcome::invalid, Code::schema_violation, item.first);
                }
                if (document.at("schema_version") != 1) {
                    return failure(Outcome::unsupported, Code::unsupported_version, item.first);
                }
            }
        }
        SiteConfigLoadResult result{Outcome::invalid, {}, nullptr};
        SchemaErrors site_errors(result, "site.json");
        SchemaErrors network_errors(result, "network.json");
        // Schemas are embedded and have only local refs. No remote resolver/default insertion.
        impl_->site_validator.validate(site_document, site_errors);
        impl_->network_validator.validate(network_document, network_errors);
        if (!result.diagnostics.empty()) { return result; }
        auto site = site_config(site_document, result);
        if (!site) { return result; }
        auto network = network_config(network_document, *hardware_profile, result);
        if (!network) { return result; }
        std::array<SiteConfigDocument, 2> normalized{{
            {"network.json", "sbk.config.network", "1", network_document.dump(2) + '\n'},
            {"site.json", "sbk.config.site", "1", site_document.dump(2) + '\n'}
        }};
        if (normalized[0].bytes.size() > network_document_max_bytes || normalized[1].bytes.size() > site_document_max_bytes ||
            normalized[0].bytes.size() + normalized[1].bytes.size() > site_bundle_max_bytes) {
            return failure(Outcome::capacity, Code::input_too_large, "<bundle>");
        }
        result.bundle = std::shared_ptr<const ValidatedSiteBundle>(new ValidatedSiteBundle(
            std::move(*site), std::move(*network), std::move(normalized), hardware_profile->sha256()));
        result.outcome = Outcome::valid;
        return result;
    } catch (const std::bad_alloc&) {
        return {Outcome::internal_error, {}, nullptr};
    } catch (const std::exception&) {
        // Do not relay library exceptions or misclassify internal failures as no-change.
        return {Outcome::internal_error, {}, nullptr};
    }
}
}  // namespace sbk::edge::config
