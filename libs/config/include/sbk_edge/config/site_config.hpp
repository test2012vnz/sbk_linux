#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::config {

inline constexpr std::size_t site_document_max_bytes = 4U * 1024U;
inline constexpr std::size_t network_document_max_bytes = 64U * 1024U;
inline constexpr std::size_t site_bundle_max_bytes = site_document_max_bytes + network_document_max_bytes;
inline constexpr int site_config_max_depth = 16;
inline constexpr std::size_t site_config_max_events = 16384;
inline constexpr std::size_t site_config_max_string_bytes = 512;
inline constexpr std::size_t site_config_max_diagnostics = 32;
inline constexpr std::size_t site_config_max_ethernet_ports = 64;

// Borrowed only for the duration of load(). Names never grant schema authority.
struct SiteConfigInput { std::string_view name; std::string_view bytes; };
struct SiteConfig {
    std::optional<std::string> site_id;
    std::string display_name;
    std::optional<std::string> description;
};
enum class EthernetRole { wan, lan, disabled };
enum class Ipv4Mode { dhcp, static_address };
struct StaticIpv4Config {
    std::string address;
    std::uint8_t prefix_length{};
    std::optional<std::string> gateway;
    // Resolver priority is significant; normalization preserves this order.
    std::optional<std::vector<std::string>> dns;
};
struct Ipv4Config {
    Ipv4Mode mode{Ipv4Mode::dhcp};
    std::optional<StaticIpv4Config> static_config;
};
struct EthernetConfig {
    std::string port_id;
    EthernetRole role{EthernetRole::disabled};
    std::optional<Ipv4Config> ipv4;
};
struct NetworkConfig { std::vector<EthernetConfig> ethernet; };
struct SiteConfigDocument {
    std::string name;
    std::string schema_id;
    std::string schema_version;
    std::string bytes;
    bool operator==(const SiteConfigDocument&) const = default;
};

class SiteConfigLoader;
class ValidatedSiteBundle final {
public:
    [[nodiscard]] const SiteConfig& site() const noexcept { return site_; }
    [[nodiscard]] const NetworkConfig& network() const noexcept { return network_; }
    [[nodiscard]] const std::array<SiteConfigDocument, 2>& documents() const noexcept { return documents_; }
    [[nodiscard]] const std::string& hardware_profile_digest() const noexcept { return hardware_profile_digest_; }
private:
    ValidatedSiteBundle(SiteConfig site, NetworkConfig network,
                        std::array<SiteConfigDocument, 2> documents, std::string hardware_profile_digest);
    const SiteConfig site_;
    const NetworkConfig network_;
    const std::array<SiteConfigDocument, 2> documents_;
    const std::string hardware_profile_digest_;
    friend class SiteConfigLoader;
};

enum class SiteConfigOutcome { valid, invalid, unsupported, capacity, internal_error };
enum class SiteConfigDiagnosticCode {
    invalid_bundle, invalid_profile, unsupported_group, unsupported_version,
    input_too_large, input_too_complex, duplicate_key, malformed_json, schema_violation,
    invalid_site_text, invalid_port_binding, invalid_ipv4, invalid_network_topology
};
struct SiteConfigDiagnostic {
    SiteConfigDiagnosticCode code;
    // Allowlisted document/field path, never a caller-supplied key or value.
    std::string location;
    std::string message;
};
struct SiteConfigLoadResult {
    SiteConfigOutcome outcome{SiteConfigOutcome::internal_error};
    std::vector<SiteConfigDiagnostic> diagnostics;
    std::shared_ptr<const ValidatedSiteBundle> bundle;
    [[nodiscard]] bool valid() const noexcept { return outcome == SiteConfigOutcome::valid && bundle != nullptr; }
};
}  // namespace sbk::edge::config
