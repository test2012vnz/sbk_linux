#pragma once

#include <compare>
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
inline constexpr std::size_t storage_document_max_bytes = 4U * 1024U;
inline constexpr std::size_t site_bundle_max_bytes = site_document_max_bytes + network_document_max_bytes + storage_document_max_bytes;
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
struct Ipv4Cidr {
    // Canonical IPv4 network in network-byte significance, independent of host byte order.
    std::uint32_t network{};
    std::uint8_t prefix_length{};
    auto operator<=>(const Ipv4Cidr&) const = default;
};
enum class NetworkProtocol { tcp, udp, icmp_echo };
enum class LocalFirewallDirection { input, output };
enum class VpnDirection { gateway_input, gateway_output, lan_to_peer, peer_to_lan };
struct LocalFirewallRule {
    std::string port_id;
    LocalFirewallDirection direction{};
    Ipv4Cidr peer;
    NetworkProtocol protocol{};
    std::uint16_t destination_port{};
    auto operator<=>(const LocalFirewallRule&) const = default;
};
struct ForwardFirewallRule {
    std::string lan_port_id, wan_port_id;
    Ipv4Cidr source, destination;
    NetworkProtocol protocol{};
    std::uint16_t destination_port{};
    bool masquerade{};
    auto operator<=>(const ForwardFirewallRule&) const = default;
};
struct VpnAclRule {
    VpnDirection direction{};
    Ipv4Cidr source, destination;
    NetworkProtocol protocol{};
    std::optional<std::uint16_t> destination_port;
    auto operator<=>(const VpnAclRule&) const = default;
};
enum class IpsecProposalProfile { ikev2_aes256gcm_sha256_ecp256 };
struct IpsecConfig {
    bool enabled{};
    std::string tunnel_id, wan_port_id, lan_port_id;
    std::string peer_ipv4, local_identity, remote_identity;
    std::optional<std::string> credential_ref, trust_ref;
    IpsecProposalProfile proposal_profile{};
    auto operator<=>(const IpsecConfig&) const = default;
};
struct NetworkPolicyV2 {
    std::vector<Ipv4Cidr> protected_destinations;
    std::vector<LocalFirewallRule> local;
    std::vector<ForwardFirewallRule> forwarding;
    std::vector<VpnAclRule> vpn_acl;
    std::optional<IpsecConfig> ipsec;
    bool operator==(const NetworkPolicyV2&) const = default;
};
struct NetworkConfig {
    std::vector<EthernetConfig> ethernet;
    // Present for a validated network v2 document, including deny-only policy.
    std::optional<NetworkPolicyV2> policy_v2;
};
enum class StorageVolume { sd_data, emmc_userdata };
struct StorageConfig {
    StorageVolume history{StorageVolume::sd_data};
    StorageVolume outbox{StorageVolume::sd_data};
    StorageVolume journal{StorageVolume::emmc_userdata};
    bool operator==(const StorageConfig&) const = default;
};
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
    [[nodiscard]] const StorageConfig& storage() const noexcept { return storage_; }
    [[nodiscard]] const std::vector<SiteConfigDocument>& documents() const noexcept { return documents_; }
    [[nodiscard]] const std::string& hardware_profile_digest() const noexcept { return hardware_profile_digest_; }
private:
    ValidatedSiteBundle(SiteConfig site, NetworkConfig network, StorageConfig storage,
                        std::vector<SiteConfigDocument> documents, std::string hardware_profile_digest);
    const SiteConfig site_;
    const NetworkConfig network_;
    const StorageConfig storage_;
    const std::vector<SiteConfigDocument> documents_;
    const std::string hardware_profile_digest_;
    friend class SiteConfigLoader;
};

enum class SiteConfigOutcome { valid, invalid, unsupported, capacity, internal_error };
enum class SiteConfigDiagnosticCode {
    invalid_bundle, invalid_profile, unsupported_group, unsupported_version,
    input_too_large, input_too_complex, duplicate_key, malformed_json, schema_violation,
    invalid_site_text, invalid_port_binding, invalid_ipv4, invalid_network_topology,
    invalid_cidr, protected_overlap, invalid_policy_binding, invalid_ipsec, invalid_vpn_acl, conflicting_nat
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
