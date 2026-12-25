#include "linux_ipsec_backend.hpp"
#include "production_ethernet.hpp"

#include "nftables_lab.hpp"

#include <sbk_edge/platform/linux/vici_lab.hpp>
#include <sbk_edge/platform/linux/vici_lab_reply.hpp>
#include <sbk_edge/platform/linux/xfrm_metadata.hpp>
#include <sbk_edge/platform/file_input.hpp>

#include <linux/rtnetlink.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>

#include <algorithm>
#include <charconv>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::net_agent {
namespace {
namespace ln = platform::linux_net;
namespace mc = ipc::manager_config;
using Json = nlohmann::json;
using Command = IpsecCommandResult;
using namespace std::chrono_literals;

constexpr std::string_view interface_name = "sbk-vp02-vpn";
constexpr auto check_interval = 450ms;
constexpr auto command_budget = 400ms;
constexpr auto initiate_wait = 250ms;
constexpr auto child_readback_budget = 1s;
constexpr auto child_readback_interval = 20ms;

enum class FirewallState { unverified, guard, vpn_closed, vpn_open, lan_only };
enum class LanRestriction { rollback, wan_unverified };

std::optional<std::string> public_certificate(const std::filesystem::path& path, bool authority) {
    constexpr std::size_t pem_limit = 4096;
    constexpr int der_limit = 1024;
    const auto file = platform::read_regular_file(path, pem_limit);
    if (!file.successful() || !file.bytes.starts_with("-----BEGIN CERTIFICATE-----")) { return {}; }
    const std::unique_ptr<BIO, decltype(&BIO_free)> bio(
        BIO_new_mem_buf(file.bytes.data(), static_cast<int>(file.bytes.size())), BIO_free);
    if (!bio) { return {}; }
    const std::unique_ptr<X509, decltype(&X509_free)> cert(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), X509_free);
    if (!cert || (X509_check_ca(cert.get()) > 0) != authority) { return {}; }
    const int size = i2d_X509(cert.get(), nullptr);
    if (size <= 0 || size > der_limit) { return {}; }
    std::string result(static_cast<std::size_t>(size), '\0');
    auto* output = reinterpret_cast<unsigned char*>(result.data());
    return i2d_X509(cert.get(), &output) == size ? std::optional{std::move(result)} : std::nullopt;
}

const Json& member(const Json& object, std::string_view key) {
    static const Json absent;
    if (!object.is_object()) { return absent; }
    const auto found = object.find(key);
    return found == object.end() ? absent : *found;
}

std::string_view text(const Json& object, std::string_view key) {
    const auto* value = member(object, key).get_ptr<const std::string*>();
    return value ? std::string_view(*value) : std::string_view{};
}

template<class Integer>
Integer number(const Json& object, std::string_view key, int base = 10) {
    const auto value = text(object, key);
    if (value.empty()) { return 0; }
    Integer parsed{};
    const auto* end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, parsed, base);
    return result.ec == std::errc{} && result.ptr == end ? parsed : 0;
}

config::Ipv4Cidr cidr(const ln::Ipv4& address, std::uint8_t prefix) {
    std::uint32_t value{};
    for (const auto byte : address) { value = (value << 8U) | byte; }
    return {value & (prefix == 0 ? 0U : UINT32_MAX << (32U - prefix)), prefix};
}

ln::Ipv4Prefix prefix(config::Ipv4Cidr value) {
    return {{{static_cast<std::uint8_t>(value.network >> 24U), static_cast<std::uint8_t>(value.network >> 16U),
               static_cast<std::uint8_t>(value.network >> 8U), static_cast<std::uint8_t>(value.network)}}, value.prefix_length};
}

std::string address_text(const ln::Ipv4& address) {
    return std::to_string(address[0]) + '.' + std::to_string(address[1]) + '.' + std::to_string(address[2]) +
        '.' + std::to_string(address[3]);
}

std::string selector_text(const ln::Ipv4Prefix& range) {
    return address_text(range.address) + '/' + std::to_string(range.length);
}

bool matches_strings(const Json& array, std::vector<std::string> expected) {
    if (!array.is_array() || array.size() != expected.size()) { return false; }
    for (const auto& entry : array) {
        if (!entry.is_string()) { return false; }
        const auto item = std::ranges::find(expected, entry.get_ref<const std::string&>());
        if (item == expected.end()) { return false; }
        expected.erase(item);
    }
    return true;
}

struct Tunnel {
    ln::Ipv4 wan{}, peer{}, lan{};
    ln::Ipv4Prefix local_range;
    std::vector<ln::Ipv4Prefix> remote_ranges;
    std::vector<std::string> remote_selectors;
    int wan_index{}, lan_index{};
};

struct BoundPort {
    ln::LinkIdentity identity;
    std::optional<ln::Ipv4Prefix> address;
    bool operator==(const BoundPort&) const = default;
};

struct BoundPolicy {
    CompiledFirewallPolicy rules;
    std::vector<BoundPort> ports;
    bool operator==(const BoundPolicy&) const = default;
};

struct DaemonState {
    bool connection{}, negotiating{};
    std::uint64_t ike_id{};
    std::uint32_t reqid{};
    std::optional<IpsecChild> child;
    Json connection_info, ike, child_info;
};

bool route_matches(const ln::Route& route, int index, const ln::Ipv4Prefix& range, const ln::Ipv4& source) {
    return route.index == index && route.family == AF_INET && route.table == RT_TABLE_MAIN &&
        route.protocol == RTPROT_STATIC && route.type == RTN_UNICAST && route.scope == RT_SCOPE_LINK &&
        route.prefix == range.length && route.destination == range.address && route.source == source &&
        !route.gateway && !route.indirect && !route.other_attributes;
}

bool overlaps(const ln::Ipv4Prefix& lhs, const ln::Ipv4Prefix& rhs) {
    const auto bits = std::min(lhs.length, rhs.length);
    return cidr(lhs.address, bits) == cidr(rhs.address, bits);
}

bool protected_routes_match(const std::vector<ln::Route>& routes, int index, const Tunnel& tunnel) {
    if (std::ranges::count_if(routes, [index](const auto& route) {
            return route.family == AF_INET && route.index == index;
        }) != static_cast<std::ptrdiff_t>(tunnel.remote_ranges.size())) { return false; }
    for (const auto& range : tunnel.remote_ranges) {
        unsigned owned{};
        for (const auto& route : routes) {
            if (route.family != AF_INET || (route.table != RT_TABLE_LOCAL && route.table != RT_TABLE_MAIN)) { continue; }
            if (route.prefix > 32 || (route.prefix != 0 && !route.destination)) { return false; }
            if (!overlaps(range, {route.destination.value_or(ln::Ipv4{}), static_cast<std::uint8_t>(route.prefix)})) {
                continue;
            }
            if (route_matches(route, index, range, tunnel.lan)) { ++owned; }
            else if (route.table == RT_TABLE_LOCAL || route.prefix >= range.length) { return false; }
        }
        if (owned != 1) { return false; }
    }
    return true;
}

bool static_address_matches(const ln::NetworkState& state, int index, const ln::Ipv4Prefix& expected) {
    const auto on_link = [&](const auto& address) { return address.index == index; };
    const auto found = std::ranges::find_if(state.addresses, on_link);
    return found != state.addresses.end() && found->ipv4 == expected && !found->lifetime &&
        std::none_of(std::next(found), state.addresses.end(), on_link);
}

bool static_default_matches(const ln::NetworkState& state, int index, const std::optional<ln::Ipv4>& expected) {
    unsigned count{};
    for (const auto& route : state.routes) {
        if (route.family != AF_INET || route.table != RT_TABLE_MAIN || route.prefix != 0) { continue; }
        if (!expected && route.index != index && !route.indirect) { continue; }
        if (!expected || ++count != 1 || route.index != index || route.gateway != expected ||
            route.protocol != RTPROT_STATIC || route.scope != RT_SCOPE_UNIVERSE || route.type != RTN_UNICAST ||
            route.destination || route.source || route.indirect || route.other_attributes) { return false; }
    }
    return count == (expected ? 1U : 0U);
}

bool verify_metadata(const ln::XfrmMetadata& actual, const DaemonState& daemon, const Tunnel& tunnel) {
    if (!daemon.child) { return actual.sas.empty() && actual.policies.empty(); }
    const auto& path = daemon.child->path;
    const auto sa_matches = [&](bool outbound, std::uint32_t spi) {
        return std::ranges::count_if(actual.sas, [&](const auto& sa) {
            return sa.esp_tunnel && sa.spi == spi && sa.reqid == daemon.reqid &&
                sa.source == (outbound ? tunnel.wan : tunnel.peer) && sa.destination == (outbound ? tunnel.peer : tunnel.wan);
        }) == 1;
    };
    if (actual.sas.size() != 2 || !sa_matches(true, path.outbound_spi) || !sa_matches(false, path.inbound_spi) ||
        actual.policies.size() != tunnel.remote_ranges.size() * 3) { return false; }
    using Direction = ln::XfrmPolicy::Direction;
    for (const auto& remote : tunnel.remote_ranges) {
        for (const auto dir : {Direction::outbound, Direction::inbound, Direction::forward}) {
            const bool out = dir == Direction::outbound;
            if (std::ranges::count_if(actual.policies, [&](const auto& policy) {
                return policy.direction == dir && policy.esp_tunnel && policy.reqid == daemon.reqid &&
                    policy.source == (out ? tunnel.local_range : remote) && policy.destination == (out ? remote : tunnel.local_range) &&
                    policy.tunnel_source == (out ? tunnel.wan : tunnel.peer) && policy.tunnel_destination == (out ? tunnel.peer : tunnel.wan);
            }) != 1) { return false; }
        }
    }
    return true;
}
}  // namespace

struct LinuxIpsecBackend::Impl {
    Impl(const LabNamespace& value, IpsecLabConfig settings, WanLeaseReader reader)
        : scope(value), config(std::move(settings)), routes(scope.target),
          vici(scope.target, config.socket, {config.managed_daemon_pid, config.managed_daemon_pidfd}),
          firewall(scope, config.nft, config.nft_library_directory, interface_name, config.verify_boot_guard),
          alias("sbk-vp02:" + scope.tag),
          name("sbk-" + scope.tag), child_name(name + "-child"), read_wan_lease(std::move(reader)) {
        if (config.interface_id == 0 || config.credential_ref.empty() || config.trust_ref.empty() ||
            !config.certificate.is_absolute() || !config.authority.is_absolute()) { throw std::runtime_error("ipsec_lab_scope"); }
    }

    void publish() noexcept {
        receipt_cutoff.store(dhcp_lab::BootTime{});
        const auto epoch = vici.epoch();
        ++generation;
        stamp.store(epoch <= UINT32_MAX ? ((epoch << 32U) | generation) : 0);
    }

    void disconnect() noexcept {
        vici.disconnect();
        ack.reset();
        publish();
    }

    static auto live(const OperationWindow& w) { return [&w] { return w.live(); }; }

    void fault(std::string_view stage) const noexcept {
        if (config.fault) {
            try { config.fault(stage); }
            catch (...) {}
        }
    }

    bool allow(IpsecLabCheck check) const {
        return !config.allow_check || config.allow_check(check);
    }

    std::unique_ptr<ln::ViciLabReply> call(const char* command, const Json& value, const OperationWindow& w,
                                         const char* event = nullptr) {
        const auto deadline = Clock::now() + command_budget;
        return vici.request(command, value, [&] { return w.live() && Clock::now() < deadline; }, event);
    }

    Command mutate(const char* command, const Json& payload, const OperationWindow& w) {
        const auto reply = call(command, payload, w);
        if (!reply) { return Command::indeterminate; }
        const auto result = text(reply->response, "success");
        if (result == "yes") { return Command::acknowledged; }
        return result == "no" ? Command::rejected : Command::indeterminate;
    }

    std::optional<DaemonState> daemon(const OperationWindow& w) {
        if (!vici.connect(live(w))) { return {}; }
        const auto names = call("get-conns", Json::object(), w);
        if (!names) { return {}; }
        const auto& list = member(names->response, "conns");
        if (!list.is_array() || (!list.empty() && !matches_strings(list, {name}))) { return {}; }
        DaemonState state;
        state.connection = !list.empty();
        if (state.connection) {
            const auto loaded = call("list-conns", Json::object(), w, "list-conn");
            if (!loaded || loaded->events.size() != 1 || loaded->events.front().size() != 1 ||
                !member(loaded->events.front(), name).is_object()) { return {}; }
            state.connection_info = member(loaded->events.front(), name);
        }
        const auto sas = call("list-sas", Json::object(), w, "list-sa");
        if (!sas || sas->events.size() > 1) { return {}; }
        if (sas->events.empty()) { return state; }
        state.ike = member(sas->events.front(), name);
        if (sas->events.front().size() != 1 || !state.ike.is_object()) { return {}; }
        state.ike_id = number<std::uint64_t>(state.ike, "uniqueid");
        if (state.ike_id == 0) { return {}; }
        const auto& children = member(state.ike, "child-sas");
        if (!children.is_object() || children.size() > 1) { return {}; }
        if (children.empty()) {
            state.negotiating = true;
            return state;
        }
        state.child_info = children.begin().value();
        if (text(state.child_info, "name") != child_name) { return {}; }
        const auto in_id = number<std::uint32_t>(state.child_info, "if-id-in", 16);
        const auto out_id = number<std::uint32_t>(state.child_info, "if-id-out", 16);
        const auto child_id = number<std::uint64_t>(state.child_info, "uniqueid");
        state.reqid = number<std::uint32_t>(state.child_info, "reqid");
        if (child_id == 0 || state.reqid == 0 || in_id != config.interface_id || in_id != out_id) { return {}; }
        state.child = IpsecChild{state.ike_id, child_id,
            {in_id, number<std::uint32_t>(state.child_info, "spi-in", 16), number<std::uint32_t>(state.child_info, "spi-out", 16)}};
        return state;
    }

    const ln::Link* xfrm(const ln::NetworkState& state) const {
        const auto found = std::ranges::find_if(state.links, [&](const auto& link) {
            return link.identity.name == interface_name || link.identity.xfrm_id == config.interface_id;
        });
        return found == state.links.end() ? nullptr : &*found;
    }

    bool owns(const ln::Link& link) const {
        return owned_link && link.identity.kind == "xfrm" && link.identity.name == interface_name &&
            link.identity.alias == alias && link.identity.xfrm_id == config.interface_id && link.identity.xfrm_parent == link_parent;
    }

    bool clear_routes(const OperationWindow& w) {
        const auto snapshot = routes.read(live(w));
        if (!snapshot) { return false; }
        if (const auto* link = xfrm(*snapshot)) {
            if (!owns(*link)) { return false; }
            const int index = link->identity.index;
            for (const auto& route : snapshot->routes) {
                if (route.index != index || route.family != AF_INET) { continue; }
                if (std::ranges::none_of(owned_ranges, [&](const auto& range) { return route_matches(route, index, range, route_source); })) {
                    return false;
                }
            }
            if (!routes.delete_link(index, live(w))) { return false; }
        }
        const auto after = routes.read(live(w));
        if (!after || xfrm(*after)) { return false; }
        owned_link = false;
        owned_ranges.clear();
        return true;
    }

    const ln::Link* find_port(const ln::NetworkState& state, const domain::EthernetPort& binding) const {
        if (scope.physical) { return scope.physical->resolve(state, binding); }
        const auto found = std::ranges::find_if(state.links, [&](const auto& item) {
            const auto& id = item.identity;
            return id.name == binding.selector && id.kind == "veth" && id.alias == "sbk-net-agent:" + scope.tag + ":" + id.name;
        });
        return found == state.links.end() ? nullptr : &*found;
    }

    std::optional<BoundPolicy> compile(const NetworkV2Plan& plan, const ln::NetworkState& state, Tunnel& target,
                                      std::optional<dhcp_lab::BootTime>& deadline) const {
        if (scope.physical && !scope.physical->admits(plan.ethernet)) { return {}; }
        std::vector<FirewallPort> ports;
        std::vector<BoundPort> bindings;
        ports.reserve(plan.ethernet.size());
        bindings.reserve(plan.ethernet.size());
        for (const auto& port : plan.ethernet) {
            const auto* link = find_port(state, port.binding);
            if (!link) { return {}; }
            const auto& id = link->identity;
            const auto role = port.desired.role;
            const bool dhcp = std::holds_alternative<mc::Dhcp>(port.desired.ipv4);
            std::optional<ln::Ipv4Prefix> address;
            bool gateway{};
            if (role != mc::EthernetRole::disabled) {
                if (dhcp) {
                    const auto lease = role == mc::EthernetRole::wan ? read_wan_lease(state) : std::nullopt;
                    if (!lease || lease->ifindex != id.index) { return {}; }
                    address = lease->address;
                    deadline = lease->deadline;
                    if (std::ranges::any_of(protected_union, [&](const auto range) {
                            return overlaps(*address, prefix({range.network, range.prefix_length}));
                        })) { return {}; }
                    gateway = true;
                } else {
                    const auto* expected = std::get_if<mc::StaticIpv4>(&port.desired.ipv4);
                    if (!expected || expected->prefix > 32) { return {}; }
                    const auto ip = dhcp_lab::ip(expected->address);
                    if (!ip) { return {}; }
                    address = ln::Ipv4Prefix{*ip, static_cast<std::uint8_t>(expected->prefix)};
                    if (!link->up || !static_address_matches(state, id.index, *address)) { return {}; }
                    if (role == mc::EthernetRole::wan) {
                        const auto next_hop = expected->gateway ? dhcp_lab::ip(*expected->gateway) : std::nullopt;
                        if ((expected->gateway && !next_hop) || !static_default_matches(state, id.index, next_hop)) { return {}; }
                        gateway = next_hop.has_value();
                    }
                }
                if (plan.policy.ipsec && plan.policy.ipsec->enabled) {
                    if (port.binding.id == plan.policy.ipsec->wan_port_id && role == mc::EthernetRole::wan) {
                        target.wan = address->address;
                        target.wan_index = id.index;
                    }
                    if (port.binding.id == plan.policy.ipsec->lan_port_id && role == mc::EthernetRole::lan) {
                        target.lan = address->address;
                        target.lan_index = id.index;
                        target.local_range = prefix(cidr(target.lan, address->length));
                    }
                }
            }
            ports.push_back({port.binding.id, id.name, id.index, role, address, dhcp, gateway});
            bindings.push_back({id, address});
        }
        auto result = compile_firewall_policy(FirewallPolicy::from_network_v2(plan.policy), ports);
        auto* compiled = std::get_if<CompiledFirewallPolicy>(&result);
        if (!compiled) { return {}; }
        compiled->protected_destinations = protected_union;
        if (plan.policy.ipsec && plan.policy.ipsec->enabled) {
            const auto& desired = *plan.policy.ipsec;
            const auto peer = dhcp_lab::ip(desired.peer_ipv4);
            if (!peer || desired.credential_ref != config.credential_ref || desired.trust_ref != config.trust_ref ||
                target.lan_index == 0 || target.wan_index == 0 || *peer == target.wan ||
                plan.policy.protected_destinations.empty()) { return {}; }
            target.peer = *peer;
            for (const auto range : plan.policy.protected_destinations) {
                target.remote_ranges.push_back(prefix(range));
                target.remote_selectors.push_back(selector_text(target.remote_ranges.back()));
            }
            compiled->ike = IkeUnderlay{target.wan_index, {cidr(target.wan, 32).network, 32}, {cidr(*peer, 32).network, 32}};
        }
        return BoundPolicy{std::move(*compiled), std::move(bindings)};
    }

    bool check_bindings(const NetworkV2Plan& plan, const ln::NetworkState& state) {
        Tunnel effective;
        std::optional<dhcp_lab::BootTime> deadline;
        if (compile(plan, state, effective, deadline) != closed_policy) {
            binding_verified = false;
            lease_deadline.reset();
            if (firewall_state != FirewallState::lan_only || deadline) { fault("policy_binding_readback"); }
            return false;
        }
        binding_verified = true;
        lease_deadline = deadline;
        return true;
    }

    CompiledFirewallPolicy restricted_lan(const BoundPolicy& baseline, const ln::NetworkState* state,
                                          LanRestriction reason) const {
        CompiledFirewallPolicy policy;
        policy.protected_destinations = protected_union;
        if (!state) { return policy; }
        for (const auto& zone : baseline.rules.zones) {
            const auto expected = std::ranges::find_if(baseline.ports, [&](const auto& port) {
                return port.identity.index == zone.ifindex;
            });
            if (expected == baseline.ports.end()) { continue; }
            const auto current = std::ranges::find_if(state->links, [&](const auto& link) {
                return link.identity == expected->identity;
            });
            if (current == state->links.end() || !current->up) { continue; }
            if (reason == LanRestriction::wan_unverified && zone.ifindex == baseline.rules.dhcp_wan_ifindex &&
                (!scope.physical || scope.physical->ready(*state))) {
                policy.zones.push_back(zone);
                policy.dhcp_wan_ifindex = zone.ifindex;
            }
            if (zone.zone != FirewallZone::lan || !expected->address ||
                !static_address_matches(*state, zone.ifindex, *expected->address)) { continue; }
            policy.zones.push_back(zone);
            for (const auto& rule : baseline.rules.local) {
                if (rule.ifindex == zone.ifindex &&
                    (reason != LanRestriction::rollback || rule.direction == FirewallDirection::input)) {
                    policy.local.push_back(rule);
                }
            }
        }
        return policy;
    }

    bool restrict_lan(const BoundPolicy& baseline, LanRestriction reason, const OperationWindow& w) {
        const auto snapshot = routes.read(live(w));
        auto policy = restricted_lan(baseline, snapshot ? &*snapshot : nullptr, reason);
        if (reason == LanRestriction::rollback && policy.zones.empty() && firewall_state != FirewallState::lan_only) {
            fault("rollback_lan_unverified");
        }
        if (firewall_state == FirewallState::lan_only && reduced_policy == policy &&
            firewall.refresh({}, w) == FirewallCheck::ok) { return true; }

        firewall_state = FirewallState::unverified;
        open_path.reset();
        reduced_policy.reset();
        publish();
        if (firewall.close(w) == FirewallCheck::ok && firewall.install(policy, {}, w, false)) {
            reduced_policy = std::move(policy);
            firewall_state = FirewallState::lan_only;
            return true;
        }
        (void)firewall.close(w);
        fault("lan_restriction");
        return false;
    }

    bool verify_routes(const ln::NetworkState& state, const Tunnel& desired, const OperationWindow& w) const {
        const auto* link = xfrm(state);
        if (!link || !owns(*link) || !link->up || link->identity.xfrm_parent != desired.wan_index) { return false; }
        if (!protected_routes_match(state.routes, link->identity.index, desired)) {
            fault("protected_route_inventory");
            return false;
        }
        if (!routes.uses_default_ipv4_rules(live(w))) {
            fault("ipv4_routing_rules");
            return false;
        }
        const auto underlay = routes.route_to(desired.peer, desired.wan, live(w));
        if (!underlay || underlay->index != desired.wan_index) { fault("ike_underlay_route"); return false; }
        // With only the default rules, both local and forwarded lookups use the same
        // local/main tables. Verify the full prefix before and after the underlay
        // lookup without depending on data-plane XFRM before the CHILD is installed.
        const auto after = routes.read(live(w));
        const auto* checked = after ? xfrm(*after) : nullptr;
        const bool stable = checked && checked->identity == link->identity && checked->up &&
            protected_routes_match(after->routes, link->identity.index, desired) && routes.uses_default_ipv4_rules(live(w));
        if (!stable) { fault("protected_route_changed"); }
        return stable;
    }

    bool setup(const Tunnel& desired, const OperationWindow& w) {
        const auto state = routes.read(live(w));
        if (!state || owned_link || xfrm(*state)) { return false; }
        link_parent = desired.wan_index;
        owned_link = true;
        if (!routes.create_xfrm(std::string(interface_name), alias, link_parent, config.interface_id, live(w))) { return false; }
        const auto created = routes.read(live(w));
        const auto* link = created ? xfrm(*created) : nullptr;
        if (!link || link->identity.kind != "xfrm" || link->identity.name != interface_name ||
            link->identity.xfrm_id != config.interface_id || link->identity.xfrm_parent != link_parent) {
            fault("xfrm_link_readback");
            return false;
        }
        if (link->identity.alias != alias && (!link->identity.alias.empty() ||
            !routes.set_alias(link->identity.index, alias, live(w)))) { fault("xfrm_link_alias"); return false; }
        const auto marked = routes.read(live(w));
        const auto* resolved = marked ? xfrm(*marked) : nullptr;
        if (!resolved || !owns(*resolved) || resolved->identity.index != link->identity.index ||
            !routes.set_up(link->identity.index, true, live(w))) { fault("xfrm_link_up"); return false; }
        route_source = desired.lan;
        for (const auto& range : desired.remote_ranges) {
            owned_ranges.push_back(range);
            if (!routes.protected_route(link->identity.index, range, desired.lan, true, live(w))) {
                fault("xfrm_route_write");
                return false;
            }
        }
        const auto after = routes.read(live(w));
        const bool verified = after && verify_routes(*after, desired, w);
        if (!verified) { fault("xfrm_route_readback"); }
        return verified;
    }

    std::optional<Json> definition(const config::IpsecConfig& ipsec, const Tunnel& target) const {
        auto local = public_certificate(config.certificate, false);
        auto ca = public_certificate(config.authority, true);
        if (!local || !ca) { return {}; }
        const auto id = std::to_string(config.interface_id);
        const Json child{{"mode", "tunnel"}, {"if_id_in", id}, {"if_id_out", id}, {"start_action", "none"},
            {"esp_proposals", Json::array({"aes256gcm16"})}, {"local_ts", Json::array({selector_text(target.local_range)})},
            {"remote_ts", target.remote_selectors}};
        return Json{{name, {{"version", "2"}, {"mobike", "no"}, {"local_addrs", Json::array({address_text(target.wan)})},
            {"remote_addrs", Json::array({ipsec.peer_ipv4})}, {"proposals", Json::array({"aes256gcm16-prfsha256-ecp256"})},
            {"local-1", {{"auth", "pubkey"}, {"id", ipsec.local_identity}, {"certs", Json::array({std::move(*local)})}}},
            {"remote-1", {{"auth", "pubkey"}, {"id", ipsec.remote_identity}, {"cacerts", Json::array({std::move(*ca)})}}},
            {"children", {{child_name, child}}}}}};
    }

    bool connection_matches(const DaemonState& state, const config::IpsecConfig& ipsec, const Tunnel& desired) const {
        const auto& info = state.connection_info;
        const auto& children = member(info, "children");
        const auto& child = member(children, child_name);
        return state.connection && text(info, "version") == "IKEv2" &&
            matches_strings(member(info, "local_addrs"), {address_text(desired.wan)}) &&
            matches_strings(member(info, "remote_addrs"), {ipsec.peer_ipv4}) &&
            text(member(info, "local-1"), "id") == ipsec.local_identity && text(member(info, "remote-1"), "id") == ipsec.remote_identity &&
            children.size() == 1 && text(child, "mode") == "TUNNEL" &&
            matches_strings(member(child, "local-ts"), {selector_text(desired.local_range)}) &&
            matches_strings(member(child, "remote-ts"), desired.remote_selectors);
    }

    bool child_matches(const DaemonState& state, const config::IpsecConfig& ipsec, const Tunnel& desired) const {
        return state.child && text(state.ike, "state") == "ESTABLISHED" && text(state.ike, "version") == "2" &&
            text(state.ike, "local-host") == address_text(desired.wan) && text(state.ike, "remote-host") == ipsec.peer_ipv4 &&
            text(state.ike, "local-id") == ipsec.local_identity && text(state.ike, "remote-id") == ipsec.remote_identity &&
            text(state.child_info, "state") == "INSTALLED" && text(state.child_info, "mode") == "TUNNEL" &&
            text(state.child_info, "protocol") == "ESP" && text(state.child_info, "encr-alg") == "AES_GCM_16" &&
            text(state.child_info, "encr-keysize") == "256" && state.child->path.inbound_spi != 0 && state.child->path.outbound_spi != 0 &&
            matches_strings(member(state.child_info, "local-ts"), {selector_text(desired.local_range)}) &&
            matches_strings(member(state.child_info, "remote-ts"), desired.remote_selectors);
    }

    LabNamespace scope;
    IpsecLabConfig config;
    ln::NetlinkIpv4 routes;
    ln::ViciLab vici;
    NftablesLab firewall;
    std::string alias, name, child_name;
    WanLeaseReader read_wan_lease;
    std::atomic<std::uint64_t> stamp{};
    std::atomic<dhcp_lab::BootTime> receipt_cutoff{};
    std::uint32_t generation{};
    std::optional<mc::DeliveryKey> ack;
    std::uint64_t ack_epoch{}, ack_peer{}, last_ike{}, uncertain_peer{};
    std::optional<NetworkV2Plan> installed;
    std::optional<Tunnel> tunnel;
    std::optional<BoundPolicy> closed_policy, rollback_baseline;
    std::optional<CompiledFirewallPolicy> reduced_policy;
    std::optional<dhcp_lab::BootTime> lease_deadline;
    std::optional<IpsecPath> open_path;
    std::vector<FirewallCidr> protected_union;
    std::vector<ln::Ipv4Prefix> owned_ranges;
    ln::Ipv4 route_source{};
    int link_parent{};
    Clock::time_point due{Clock::time_point::max()};
    FirewallState firewall_state{FirewallState::unverified};
    bool owned_link{}, guarding{}, committed{}, binding_verified{}, recovering_lan{};
};

LinuxIpsecBackend::LinuxIpsecBackend(const LabNamespace& scope, IpsecLabConfig settings, WanLeaseReader reader)
    : impl_(std::make_unique<Impl>(scope, std::move(settings), std::move(reader))),
      lifecycle_(*this, impl_->config.managed_daemon_pid != 0) {}
LinuxIpsecBackend::~LinuxIpsecBackend() = default;

IpsecObservationStamp LinuxIpsecBackend::current_stamp() const noexcept {
    const auto value = impl_->stamp.load();
    return {value >> 32U, static_cast<std::uint32_t>(value)};
}

Clock::time_point LinuxIpsecBackend::report_deadline(IpsecObservationStamp reported) const noexcept {
    if (reported != current_stamp()) { return {}; }
    const auto cutoff = impl_->receipt_cutoff.load();
    // Sample steady first so the translated deadline cannot move later if the
    // caller is delayed between reading the two clocks.
    const auto steady = Clock::now();
    const auto now = dhcp_lab::now();
    if (!now || *now >= cutoff || reported != current_stamp()) { return {}; }
    if (cutoff == dhcp_lab::BootTime::max()) { return Clock::time_point::max(); }
    return steady + std::chrono::duration_cast<Clock::duration>(cutoff - *now);
}

void LinuxIpsecBackend::cancel_wait() noexcept { impl_->disconnect(); }

bool LinuxIpsecBackend::close_guard(const NetworkV2Plan& plan, const OperationWindow& w) {
    auto& b = *impl_;
    if (b.committed && b.closed_policy) { b.rollback_baseline = std::move(b.closed_policy); }
    b.committed = false;
    b.binding_verified = false;
    b.recovering_lan = false;
    b.due = Clock::time_point::max();
    b.installed.reset();
    b.closed_policy.reset();
    b.reduced_policy.reset();
    b.lease_deadline.reset();
    b.tunnel.reset();
    b.open_path.reset();
    b.firewall_state = FirewallState::unverified;
    b.publish();
    b.guarding = true;
    if (!b.firewall.preflight(w)) {
        if (!b.firewall.has_rules()) {
            auto adopted = b.firewall.adopt_closed_guard(w);
            if (!adopted) { b.fault("guard_preflight"); return false; }
            b.protected_union = std::move(*adopted);
        } else if (b.firewall.close(w) != FirewallCheck::ok || !b.firewall.preflight(w)) {
            b.fault("guard_preflight");
            return false;
        }
    }
    if (b.scope.physical && !plan.ethernet.empty()) {
        const auto state = b.routes.read(b.live(w));
        if (!b.scope.physical->admits(plan.ethernet) || !state || !b.scope.physical->ready(*state)) {
            (void)b.firewall.close(w);
            b.fault("physical_wan_binding");
            return false;
        }
    }
    auto protected_ranges = protected_prefix_union(b.protected_union, plan.policy.protected_destinations);
    if (!protected_ranges) {
        (void)b.firewall.close(w);
        b.fault("guard_prefix_limit");
        return false;
    }
    CompiledFirewallPolicy guard;
    guard.protected_destinations = std::move(*protected_ranges);
    for (const auto& port : plan.ethernet) {
        if (port.desired.role != mc::EthernetRole::wan || !std::holds_alternative<mc::Dhcp>(port.desired.ipv4)) { continue; }
        const auto state = b.routes.read(b.live(w));
        if (state) {
            const auto* link = b.find_port(*state, port.binding);
            if (link) {
                guard.dhcp_wan_ifindex = link->identity.index;
                guard.zones.push_back({port.binding.id, link->identity.name, link->identity.index, FirewallZone::wan});
            }
        }
        if (!guard.dhcp_wan_ifindex) { (void)b.firewall.close(w); b.fault("dhcp_guard_binding"); return false; }
        break;
    }
    if (!b.firewall.stage(guard, w)) { b.fault("guard_stage"); return false; }
    if (!b.firewall.verify(w, false)) { b.fault("guard_verify"); return false; }
    if (b.config.hand_over_boot_guard && !b.config.hand_over_boot_guard(w)) {
        b.fault("boot_guard_handoff");
        return false;
    }
    b.protected_union = std::move(guard.protected_destinations);
    b.firewall_state = FirewallState::guard;
    return true;
}

std::optional<IpsecObservation> LinuxIpsecBackend::observe(const NetworkV2Plan& plan, const OperationWindow& w) {
    auto& b = *impl_;
    const auto net = b.routes.read(b.live(w));
    const bool installed = b.installed && b.closed_policy && b.installed->key == plan.key;
    // An unavailable VICI or XFRM snapshot does not invalidate a verified WAN lease.
    b.binding_verified = false;
    b.lease_deadline.reset();
    if (installed && net) { b.check_bindings(plan, *net); }
    const bool connected = b.allow(IpsecLabCheck::vici_connection);
    if (!connected) { b.vici.disconnect(); }
    const auto control = connected && net && b.allow(IpsecLabCheck::vici_readback) ? b.daemon(w) : std::nullopt;
    const auto metadata = control ? ln::read_xfrm_metadata(b.scope.target, b.config.interface_id, b.live(w)) : std::nullopt;
    b.publish();
    if (!control || !metadata || !net || !w.live()) {
        b.fault(!net ? "netlink_readback" : !control ? "vici_readback" : "xfrm_readback");
        return {};
    }
    const auto* link = b.xfrm(*net);
    // Unknown kernel SA state is fenced. It may be visible on a later fresh snapshot.
    const bool owner = (!link || b.owns(*link)) &&
        ((metadata->sas.empty() && metadata->policies.empty()) || (link && control->child));
    b.last_ike = control->ike_id;
    IpsecObservation state;
    state.stamp = current_stamp();
    state.ownership_verified = owner;
    const bool vpn_closed = b.firewall_state == FirewallState::guard || b.firewall_state == FirewallState::vpn_closed ||
        b.firewall_state == FirewallState::lan_only;
    state.guard_closed = vpn_closed && b.firewall.verify(w, b.firewall_state != FirewallState::guard);
    if (!owner) { b.fault("ownership_readback"); }
    state.connection_present = control->connection;
    state.negotiating = control->negotiating;
    state.child = control->child;
    if (!metadata->sas.empty() || !metadata->policies.empty()) { state.kernel_path = IpsecPath{}; }
    const auto peer = b.vici.peer_epoch();
    if (peer != 0 && peer == b.ack_peer && b.ack_epoch == state.stamp.socket_epoch && b.ack == plan.key) {
        state.loaded = b.ack;
    }
    if (!b.binding_verified) { return state; }
    const auto latest = b.routes.read(b.live(w));
    if (!latest || !b.check_bindings(plan, *latest)) {
        b.binding_verified = false;
        b.lease_deadline.reset();
        return state;
    }
    if (!b.tunnel) {
        state.policy_and_routes_verified = !b.xfrm(*latest) && b.firewall_state == FirewallState::vpn_closed && state.guard_closed;
        if (state.policy_and_routes_verified) { b.receipt_cutoff.store(b.firewall.report_cutoff()); }
        return state;
    }
    const auto& ipsec = *plan.policy.ipsec;
    const bool has_policy = b.verify_routes(*latest, *b.tunnel, w) && b.connection_matches(*control, ipsec, *b.tunnel);
    if (!has_policy) { b.fault("connection_or_route_readback"); }
    state.peer_and_selectors_verified = b.child_matches(*control, ipsec, *b.tunnel);
    if (control->child && verify_metadata(*metadata, *control, *b.tunnel)) {
        state.kernel_path = control->child->path;
        if (state.peer_and_selectors_verified) { b.uncertain_peer = 0; }
    }
    // The receipt reuses this observation. Losing the CHILD after initiate
    // must also invalidate proof of an enabled Linux tunnel at that boundary.
    state.policy_and_routes_verified = has_policy && state.peer_and_selectors_verified && state.child &&
        state.kernel_path == state.child->path && (state.guard_closed ||
            (b.firewall_state == FirewallState::vpn_open && b.firewall.verify(w)));
    if (state.policy_and_routes_verified && owner && b.committed && b.ack == plan.key &&
        peer != 0 && peer == b.ack_peer && b.vici.peer_epoch() == peer &&
        b.ack_epoch != state.stamp.socket_epoch) {
        b.ack_epoch = state.stamp.socket_epoch;
        state.loaded = b.ack;
    }
    if (state.policy_and_routes_verified) { b.receipt_cutoff.store(b.firewall.report_cutoff()); }
    return state;
}

Command LinuxIpsecBackend::reconcile(const IpsecObservation& seen, const OperationWindow& w) {
    auto& b = *impl_;
    if (!w.live() || !seen.guard_closed || !seen.ownership_verified || seen.stamp != current_stamp() ||
        seen.stamp.socket_epoch != b.vici.epoch()) { return Command::indeterminate; }
    if (seen.connection_present && b.mutate("unload-conn", {{"name", b.name}}, w) != Command::acknowledged) {
        b.fault("unload_connection");
        return Command::indeterminate;
    }
    const auto peer = b.vici.peer_epoch();
    if (peer == 0 || (b.last_ike == 0 && b.uncertain_peer == peer)) {
        b.fault("uncertain_initiate_needs_supervisor");
        return Command::indeterminate;
    }
    if (b.last_ike != 0) {
        const auto stopped = b.mutate("terminate", {{"ike-id", std::to_string(b.last_ike)}, {"force", "yes"},
                                                    {"timeout", "250"}}, w);
        // charon can force local deletion after a timed-out peer exchange and
        // still respond success=no. Only a complete reply allows readback here.
        if (stopped == Command::indeterminate) { b.fault("terminate_connection"); return stopped; }
    }
    const auto clean = b.daemon(w);
    const auto metadata = ln::read_xfrm_metadata(b.scope.target, b.config.interface_id, b.live(w));
    if (!clean || b.vici.epoch() != seen.stamp.socket_epoch || clean->connection || clean->ike_id != 0 ||
        !metadata || !metadata->sas.empty() || !metadata->policies.empty() || !b.clear_routes(w)) {
        b.fault("reconcile_readback");
        return Command::indeterminate;
    }
    b.uncertain_peer = 0;
    b.ack.reset();
    b.publish();
    return Command::acknowledged;
}

Command LinuxIpsecBackend::configure(const NetworkV2Plan& plan, std::uint64_t epoch, const OperationWindow& w) {
    auto& b = *impl_;
    const auto net = b.routes.read(b.live(w));
    if (!net || epoch != b.vici.epoch() || b.firewall_state != FirewallState::guard) { return Command::indeterminate; }
    Tunnel goal;
    auto policy = b.compile(plan, *net, goal, b.lease_deadline);
    if (!policy) { b.fault("policy_compile"); return Command::rejected; }
    if (policy->rules.ike) {
        const auto definition = b.definition(*plan.policy.ipsec, goal);
        if (!definition) { b.fault("certificate_provisioning"); return Command::rejected; }
        if (!b.setup(goal, w)) { b.fault("xfrm_setup"); return Command::indeterminate; }
        const auto status = b.mutate("load-conn", *definition, w);
        if (status != Command::acknowledged) { b.fault("load_connection"); return status; }
        b.ack = plan.key;
        b.ack_epoch = epoch;
        b.ack_peer = b.vici.peer_epoch();
        b.tunnel = std::move(goal);
    }
    b.firewall_state = FirewallState::unverified;
    if (!b.firewall.install(policy->rules, b.lease_deadline, w)) { b.fault("install_firewall"); return Command::indeterminate; }
    b.firewall_state = FirewallState::vpn_closed;
    b.closed_policy = std::move(*policy);
    b.installed = plan;
    b.publish();
    return Command::acknowledged;
}

Command LinuxIpsecBackend::initiate(std::uint64_t epoch, const OperationWindow& w) {
    auto& b = *impl_;
    if (!b.ack || epoch != b.ack_epoch || epoch != b.vici.epoch() || !w.live()) { return Command::indeterminate; }
    const bool dhcp = b.closed_policy && b.closed_policy->rules.dhcp_wan_ifindex;
    if (dhcp) {
        const auto net = b.routes.read(b.live(w));
        const auto lease = net ? b.read_wan_lease(*net) : std::nullopt;
        if (!lease || !b.tunnel || lease->ifindex != b.tunnel->wan_index || lease->address.address != b.tunnel->wan ||
            !b.verify_routes(*net, *b.tunnel, w)) { return Command::indeterminate; }
    }
    b.uncertain_peer = b.vici.peer_epoch();
    if (b.uncertain_peer == 0) { return Command::indeterminate; }
    const auto timeout = std::to_string(initiate_wait.count());
    const auto initiated = b.call("initiate", {{"ike", b.name}, {"child", b.child_name}, {"timeout", timeout}}, w);
    if (!initiated) { b.fault("initiate"); return Command::indeterminate; }
    const auto success = text(initiated->response, "success");
    const auto error = text(initiated->response, "errmsg");
    if (success == "no" && error == "establishing CHILD_SA '" + b.child_name + "' failed") {
        // The blocking controller returned FAILED, not its timeout status.
        // A subsequent apply still must reconcile an empty kernel and VICI inventory.
        b.uncertain_peer = 0;
        b.fault("initiate_rejected");
        return Command::rejected;
    }
    if (success != "yes" && !(success == "no" && error == "CHILD_SA '" + b.child_name + "' not established after " + timeout + "ms")) {
        b.fault("initiate");
        return Command::indeterminate;
    }
    // Charon can publish its CHILD and the kernel can install XFRM in different
    // snapshots. Keep the candidate closed and wait for both to agree.
    auto readback = w;
    readback.deadline = std::min(w.deadline, Clock::now() + child_readback_budget);
    while (readback.live() && b.vici.epoch() == epoch) {
        const auto seen = observe(*b.installed, readback);
        if (seen && seen->stamp.socket_epoch == epoch && seen->guard_closed && seen->ownership_verified &&
            seen->loaded == b.installed->key && seen->policy_and_routes_verified && readback.live()) { return Command::acknowledged; }
        std::this_thread::sleep_until(std::min(readback.deadline, Clock::now() + child_readback_interval));
    }
    b.fault("child_readback_timeout");
    return Command::indeterminate;
}

void LinuxIpsecBackend::commit(const mc::Version& version) noexcept {
    auto& b = *impl_;
    if (!b.installed || b.installed->key.version != version) { return; }
    b.rollback_baseline.reset();
    b.committed = true;
    b.due = Clock::now();
}

std::optional<bool> LinuxIpsecBackend::observe_committed(const mc::Version& version, const OperationWindow& window) {
    auto& backend = *impl_;
    if (!backend.committed || !backend.installed || backend.installed->key.version != version ||
        !backend.closed_policy || backend.recovering_lan) { return {}; }
    const auto observed = observe(*backend.installed, window);
    if (!observed || !window.live() || !observed->ownership_verified || !observed->policy_and_routes_verified) {
        return {};
    }
    if (!backend.tunnel) {
        if (observed->guard_closed && backend.firewall_state == FirewallState::vpn_closed) { return false; }
        return {};
    }
    if (backend.firewall_state != FirewallState::vpn_open || observed->loaded != backend.installed->key ||
        !observed->peer_and_selectors_verified || !observed->child || observed->kernel_path != observed->child->path ||
        backend.open_path != observed->child->path) { return {}; }
    return true;
}

Clock::time_point LinuxIpsecBackend::maintenance_deadline() const noexcept { return impl_->due; }

dhcp_lab::BootTime LinuxIpsecBackend::report_cutoff() const noexcept { return impl_->firewall.report_cutoff(); }

bool LinuxIpsecBackend::withdraw_wan(const OperationWindow& w) {
    auto& b = *impl_;
    if (!b.closed_policy || !b.closed_policy->rules.dhcp_wan_ifindex) { return true; }
    b.binding_verified = false;
    b.lease_deadline.reset();
    b.publish();
    return b.restrict_lan(*b.closed_policy, LanRestriction::wan_unverified, w);
}

void LinuxIpsecBackend::restore_lan(const OperationWindow& w) {
    auto& b = *impl_;
    if (!b.rollback_baseline) { b.fault("rollback_lan_unverified"); return; }
    b.recovering_lan = true;
    b.due = Clock::now() + check_interval;
    (void)b.restrict_lan(*b.rollback_baseline, LanRestriction::rollback, w);
}

void LinuxIpsecBackend::maintain(const OperationWindow& w) {
    auto& b = *impl_;
    if (b.recovering_lan && b.rollback_baseline) {
        b.due = Clock::now() + check_interval;
        (void)b.restrict_lan(*b.rollback_baseline, LanRestriction::rollback, w);
        return;
    }
    if (!b.committed || !b.installed || !b.closed_policy) { return; }
    b.due = Clock::now() + check_interval;
    const auto observed = observe(*b.installed, w);
    if (!b.binding_verified) {
        (void)b.restrict_lan(*b.closed_policy, LanRestriction::wan_unverified, w);
        return;
    }
    std::optional<IpsecPath> verified;
    if (observed && observed->ownership_verified && observed->policy_and_routes_verified && observed->peer_and_selectors_verified &&
        observed->loaded == b.installed->key && observed->child && observed->kernel_path == observed->child->path) {
        verified = observed->child->path;
    }
    const bool same_policy = verified ? b.firewall_state == FirewallState::vpn_open && verified == b.open_path :
        b.firewall_state == FirewallState::vpn_closed;
    if (same_policy && b.firewall.refresh(b.lease_deadline, w) == FirewallCheck::ok) { return; }
    // A close flushes marks, but the kernel can still hold the previous VPN rules.
    b.firewall_state = FirewallState::unverified;
    b.open_path.reset();
    if (b.firewall.close(w) != FirewallCheck::ok) { b.publish(); return; }
    b.reduced_policy.reset();
    auto policy = b.closed_policy->rules;
    if (verified && b.tunnel) {
        const auto net = b.routes.read(b.live(w));
        const auto* link = net ? b.xfrm(*net) : nullptr;
        if (link && b.owns(*link) && b.verify_routes(*net, *b.tunnel, w)) {
            policy.vpn = VpnFirewallPolicy{{{}, link->identity.name, link->identity.index, FirewallZone::disabled},
                b.tunnel->lan_index, b.installed->policy.vpn_acl};
        } else { verified.reset(); }
    }
    const bool installed = b.firewall.install(policy, b.lease_deadline, w, false, [&] {
            return !policy.vpn || b.allow(IpsecLabCheck::vpn_rules_replaced);
        });
    if (installed && (!policy.vpn || b.allow(IpsecLabCheck::vpn_rules_activated))) {
        b.firewall_state = policy.vpn ? FirewallState::vpn_open : FirewallState::vpn_closed;
        b.open_path = verified;
    } else {
        b.fault("maintenance_firewall_install");
        (void)b.firewall.close(w);
    }
    b.publish();
}

bool LinuxIpsecBackend::shutdown(const OperationWindow& w) {
    auto& b = *impl_;
    if (!b.guarding) { return true; }
    NetworkV2Plan plan;
    if (!close_guard(plan, w)) { cancel_wait(); return false; }
    const auto observed = observe(plan, w);
    const bool clean = observed && reconcile(*observed, w) == Command::acknowledged;
    cancel_wait();
    // Guard stays in the lab namespace until the supervisor destroys it.
    return clean;
}

}  // namespace sbk::edge::net_agent
