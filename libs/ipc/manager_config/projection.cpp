#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <charconv>
#include <set>
#include <stdexcept>

namespace sbk::edge::ipc::manager_config {
namespace {
using Json = nlohmann::json;
void check(bool condition) {
    if (!condition) { throw std::invalid_argument("invalid projection"); }
}
bool token(std::string_view s, bool upper) {
    const auto alnum = [upper](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (upper && c >= 'A' && c <= 'Z');
    };
    return !s.empty() && s.size() <= 64 && alnum(s.front()) &&
        std::all_of(s.begin(), s.end(), [&](char c) { return alnum(c) || c == '-' || c == '_'; });
}
bool safe_text(std::string_view text, std::size_t cap) {
    return text.size() <= cap && std::none_of(text.begin(), text.end(), [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 32U || byte == 127U;
    });
}
std::uint32_t ipv4(std::string_view s) {
    std::uint32_t value{};
    for (int i = 0; i < 4; ++i) {
        const auto dot = s.find('.');
        const auto part = s.substr(0, dot);
        unsigned n{};
        check(!part.empty() && part.size() <= 3 && (part.size() == 1 || part.front() != '0') && ((dot == s.npos) == (i == 3)));
        const auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), n);
        check(ec == std::errc{} && end == part.data() + part.size() && n <= 255);
        value = (value << 8U) | n;
        if (i < 3) { s.remove_prefix(dot + 1); }
    }
    const auto first = value >> 24U;
    check(first != 0 && first != 127 && first < 224);
    return value;
}
Json network_json(const Network& network) {
    check(network.ports.size() <= 64);
    std::vector<const Ethernet*> sorted;
    for (const auto& port : network.ports) { sorted.push_back(&port); }
    std::sort(sorted.begin(), sorted.end(), [](auto a, auto b) { return a->port_id < b->port_id; });
    auto ports = Json::array();
    unsigned wan = 0;
    std::string_view previous;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> subnets;
    for (const auto* port : sorted) {
        check(token(port->port_id, false) && port->port_id.front() >= 'a' &&
            port->port_id.front() <= 'z' && port->port_id != previous);
        previous = port->port_id;
        Json entry{{"port_id", port->port_id}};
        switch (port->role) {
        case EthernetRole::disabled:
            check(std::holds_alternative<std::monostate>(port->ipv4));
            entry["role"] = "disabled"; break;
        case EthernetRole::wan:
        case EthernetRole::lan:
            if (port->role == EthernetRole::wan) { check(++wan <= 1); }
            entry["role"] = port->role == EthernetRole::wan ? "wan" : "lan";
            if (std::holds_alternative<Dhcp>(port->ipv4)) {
                entry["ipv4"] = {{"mode", "dhcp"}};
            } else if (const auto* ip = std::get_if<StaticIpv4>(&port->ipv4)) {
                check(ip->prefix >= 1 && ip->prefix <= 30);
                const auto address = ipv4(ip->address);
                const auto mask = UINT32_MAX << (32U - ip->prefix);
                const auto first = address & mask, last = address | ~mask;
                check(address != first && address != last);
                for (const auto& [a, b] : subnets) { check(last < a || first > b); }
                subnets.emplace_back(first, last);
                Json cfg{{"mode", "static"}, {"address", ip->address}, {"prefix_length", ip->prefix}};
                if (ip->gateway) {
                    const auto gateway = ipv4(*ip->gateway);
                    check(port->role == EthernetRole::wan && gateway > first && gateway < last && gateway != address);
                    cfg["gateway"] = *ip->gateway;
                }
                if (ip->dns) {
                    check(ip->dns->size() <= 4);
                    std::set<std::uint32_t> seen;
                    for (const auto& dns : *ip->dns) { check(seen.insert(ipv4(dns)).second); }
                    cfg["dns"] = *ip->dns;
                }
                entry["ipv4"] = std::move(cfg);
            } else { check(false); }
            break;
        default: check(false);
        }
        ports.push_back(std::move(entry));
    }
    return {{"schema_version", 1}, {"ethernet", std::move(ports)}};
}
}
ProjectionKind kind(const Projection& p) noexcept {
    return std::holds_alternative<Site>(p.payload) ? ProjectionKind::site : ProjectionKind::network;
}
Result<ProfileHash> projection_digest(const Projection& p) noexcept {
    try {
        check(std::any_of(p.hardware.begin(), p.hardware.end(), [](auto x) { return x != 0; }));
        std::string hardware;
        constexpr char digits[] = "0123456789abcdef";
        for (auto byte : p.hardware) { hardware.push_back(digits[byte >> 4U]); hardware.push_back(digits[byte & 15U]); }
        Json payload;
        if (const auto* site = std::get_if<Site>(&p.payload)) {
            check(site->display_name.find_first_not_of(' ') != std::string::npos && safe_text(site->display_name, 128));
            if (site->site_id) { check(token(*site->site_id, true)); }
            payload = {{"schema_version", 1}, {"site_id", site->site_id ? Json(*site->site_id) : Json(nullptr)}, {"display_name", site->display_name}};
            if (site->description) {
                check(safe_text(*site->description, 512));
                payload["description"] = *site->description;
            }
        } else { payload = network_json(std::get<Network>(p.payload)); }
        Json root{{"hardware_profile_sha256", hardware}, {"payload", std::move(payload)},
            {"projection_profile", kind(p) == ProjectionKind::site ? "manager.site.v1" : "manager.network.v1"}, {"schema_version", 1}};
        const auto bytes = root.dump(2) + '\n';
        ProfileHash hash{};
        unsigned size{};
        check(EVP_Digest(bytes.data(), bytes.size(), hash.data(), &size, EVP_sha256(), nullptr) == 1 && size == hash.size());
        return {hash, {}};
    } catch (const std::bad_alloc&) { return {{}, CodecError::allocation_failed}; }
      catch (...) { return {{}, CodecError::invalid_message}; }
}
bool matches_inventory(const Projection& p, const ProfileHash& hash, std::span<const std::string> ports) noexcept {
    const auto digest = projection_digest(p);
    if (p.hardware != hash || !digest.successful() || *digest.value != p.digest) { return false; }
    const auto* network = std::get_if<Network>(&p.payload);
    if (!network) { return true; }
    return network->ports.size() == ports.size() && std::all_of(network->ports.begin(), network->ports.end(), [&](const auto& port) {
        return std::count(ports.begin(), ports.end(), port.port_id) == 1;
    });
}
}
