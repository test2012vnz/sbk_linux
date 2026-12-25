#include <sbk_edge/net_agent/linux_network_backend.hpp>
#include "production_ethernet.hpp"

#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
#include "linux_ipsec_backend.hpp"
#endif
#include <sbk_edge/platform/linux/durable_files.hpp>

#include "dhcp_lab_client.hpp"
#include "nftables_lab.hpp"

#include <arpa/inet.h>
#include <netinet/ether.h>
#include <fcntl.h>
#include <linux/rtnetlink.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <map>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::net_agent {
namespace {
namespace ln = platform::linux_net;
namespace mc = ipc::manager_config;
namespace dh = dhcp_lab;
using namespace std::chrono_literals;

struct State {
    bool up{};
    std::optional<ln::Ipv4Prefix> address;
    std::optional<ln::Ipv4> gateway;
    std::optional<dh::BootTime> expires{};
    bool operator==(const State&) const = default;
};

struct Binding {
    ln::LinkIdentity link;
    std::optional<ln::LinkIdentity> peer;
    bool operator==(const Binding&) const = default;
};

struct Owned {
    Binding binding;
    State state;
    bool initial_up{};
    std::optional<State> unverified{};
};

std::optional<ln::Ipv4> ipv4(const std::string& value) {
    ln::Ipv4 bytes{};
    if (::inet_pton(AF_INET, value.c_str(), bytes.data()) != 1) { return {}; }
    return bytes;
}

std::optional<State> desired_state(const PortState& desired) {
    if (desired.role == mc::EthernetRole::disabled && std::holds_alternative<std::monostate>(desired.ipv4)) {
        return State{};
    }
    const auto* config = std::get_if<mc::StaticIpv4>(&desired.ipv4);
    if (!config || config->dns || config->prefix < 1 || config->prefix > 30 ||
        (desired.role != mc::EthernetRole::wan && desired.role != mc::EthernetRole::lan) ||
        (config->gateway && desired.role != mc::EthernetRole::wan)) { return {}; }
    const auto address = ipv4(config->address);
    const auto gateway = config->gateway ? ipv4(*config->gateway) : std::nullopt;
    if (!address || (config->gateway && !gateway)) { return {}; }
    return State{true, ln::Ipv4Prefix{*address, static_cast<std::uint8_t>(config->prefix)}, gateway, {}};
}

const ln::Link* find_link(const ln::NetworkState& state, int index) {
    const auto found = std::find_if(state.links.begin(), state.links.end(),
        [index](const auto& link) { return link.identity.index == index; });
    return found == state.links.end() ? nullptr : &*found;
}

bool pinned(const ln::NetworkState& state, const Binding& binding) {
    const auto* link = find_link(state, binding.link.index);
    if (!link || link->identity != binding.link) { return false; }
    if (!binding.peer) { return true; }
    const auto* peer = find_link(state, binding.peer->index);
    return peer && peer->identity == *binding.peer;
}

bool is_default(const ln::Route& route) {
    return route.family == AF_INET && route.table == RT_TABLE_MAIN && route.prefix == 0;
}

bool owned_default(const ln::Route& route, int index, const State& state) {
    return state.gateway && is_default(route) && route.index == index &&
        route.protocol == (state.expires ? RTPROT_DHCP : RTPROT_STATIC) && route.type == RTN_UNICAST &&
        route.scope == RT_SCOPE_UNIVERSE &&
        !route.destination && !route.source && route.gateway == state.gateway && !route.indirect && !route.other_attributes;
}

ln::Ipv4 host_mask(unsigned prefix) {
    ln::Ipv4 mask{};
    for (std::size_t byte = 0; byte < mask.size(); ++byte) {
        const auto bits = std::clamp(static_cast<int>(prefix) - static_cast<int>(8 * byte), 0, 8);
        mask[byte] = static_cast<std::uint8_t>((1U << (8 - bits)) - 1);
    }
    return mask;
}

bool address_route(const ln::Route& route, const State& state) {
    if (!state.address || route.family != AF_INET || route.protocol != RTPROT_KERNEL || route.indirect ||
        route.other_attributes || route.gateway || route.source != state.address->address) { return false; }
    const auto& address = *state.address;
    const auto mask = host_mask(address.length);
    ln::Ipv4 network{}, broadcast{};
    for (std::size_t byte = 0; byte < address.address.size(); ++byte) {
        network[byte] = static_cast<std::uint8_t>(address.address[byte] & ~mask[byte]);
        broadcast[byte] = static_cast<std::uint8_t>(network[byte] | mask[byte]);
    }
    if (route.table == RT_TABLE_MAIN && route.type == RTN_UNICAST && route.scope == RT_SCOPE_LINK) {
        return route.prefix == address.length && route.destination == network;
    }
    if (route.table != RT_TABLE_LOCAL || route.prefix != 32) { return false; }
    if (route.type == RTN_LOCAL && route.scope == RT_SCOPE_HOST) { return route.destination == address.address; }
    return address.length < 31 && route.type == RTN_BROADCAST && route.scope == RT_SCOPE_LINK &&
        (route.destination == network || route.destination == broadcast);
}

enum class Match { exact, rollback, cleanup };

bool matches(const ln::NetworkState& observed, const Binding& binding, const State& state, Match mode = Match::exact) {
    if (!pinned(observed, binding)) { return false; }
    const auto index = binding.link.index;
    if (find_link(observed, index)->up != state.up) { return false; }
    unsigned address_count{}, route_count{}, connected_count{}, local_count{};
    const auto wanted_lifetime = state.expires ? dh::remaining(*state.expires) : 0U;
    if (mode == Match::exact && state.expires && wanted_lifetime == 0) { return false; }
    for (const auto& address : observed.addresses) {
        if (address.index != index) { continue; }
        if (++address_count != 1 || !state.address || address.ipv4 != state.address) { return false; }
        if (state.expires.has_value() != address.lifetime.has_value()) { return false; }
        if (address.lifetime && (*address.lifetime > wanted_lifetime + 1U ||
            (mode != Match::cleanup && (*address.lifetime + 1U < wanted_lifetime ||
                (mode == Match::exact && *address.lifetime == 0))))) { return false; }
    }
    for (const auto& route : observed.routes) {
        // These encodings may contain an output interface outside the plain RTA_OIF.
        if (route.indirect) { return false; }
        if (route.index != index) { continue; }
        if (owned_default(route, index, state)) {
            if (++route_count != 1) { return false; }
        } else {
            if (!address_route(route, state)) { return false; }
            if (route.table == RT_TABLE_MAIN) { ++connected_count; }
            if (route.type == RTN_LOCAL) { ++local_count; }
        }
    }
    if (mode == Match::cleanup) {
        // Deletion may already have happened independently. All remaining
        // resources must still match the recorded owner and link.
        return connected_count == address_count && local_count == address_count;
    }
    if (mode == Match::rollback && state.expires && wanted_lifetime <= 1U && address_count == 0 &&
        connected_count == 0 && local_count == 0) { return route_count <= (state.gateway ? 1U : 0U); }
    const auto expected_address = state.address ? 1U : 0U;
    return address_count == expected_address && connected_count == expected_address && local_count == expected_address &&
        route_count == (state.gateway ? 1U : 0U);
}

bool overlaps_route(const ln::Route& route, const ln::Ipv4Prefix& address) {
    if (route.family != AF_INET || route.prefix == 0 || (route.table != RT_TABLE_MAIN && route.table != RT_TABLE_LOCAL)) {
        return false;
    }
    const auto mask = host_mask(std::min<unsigned>(route.prefix, address.length));
    const auto destination = route.destination.value_or(ln::Ipv4{});
    for (std::size_t byte = 0; byte < mask.size(); ++byte) {
        if (((destination[byte] ^ address.address[byte]) & ~mask[byte]) != 0) { return false; }
    }
    return true;
}

bool valid_namespace(const LabNamespace& scope) {
    const auto init = ln::init_namespace();
    return init && *init != scope.target && scope.supervisor != scope.target &&
        ln::current_namespace() == scope.target && ln::has_net_admin() &&
        scope.tag.size() == 32 && std::all_of(scope.tag.begin(), scope.tag.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}

bool marked(const ln::LinkIdentity& link, const std::string& tag) {
    return link.index > 0 && link.peer_index > 0 && link.kind == "veth" &&
        link.master_index == 0 && link.ipv6_disabled &&
        link.mac != decltype(link.mac){} && link.alias == "sbk-net-agent:" + tag + ":" + link.name;
}

std::optional<Binding> resolve(const ln::NetworkState& snapshot, const std::string& name, const std::string& tag,
                               std::optional<int> known_namespace, int upstream_index) {
    const auto link = std::find_if(snapshot.links.begin(), snapshot.links.end(),
        [&](const auto& item) { return item.identity.name == name; });
    if (link == snapshot.links.end() || !marked(link->identity, tag)) { return {}; }
    if (link->identity.peer_namespace) {
        if (known_namespace != link->identity.peer_namespace || upstream_index != link->identity.peer_index) { return {}; }
        return Binding{link->identity, {}};
    }
    const auto* peer = find_link(snapshot, link->identity.peer_index);
    if (!peer || peer->identity.peer_namespace || !marked(peer->identity, tag) ||
        peer->identity.peer_index != link->identity.index) { return {}; }
    return Binding{link->identity, peer->identity};
}

std::optional<Binding> resolve_virtio(const ln::NetworkState& snapshot, const std::string& mac, const std::string& tag) {
    ether_addr address{};
    if (!::ether_aton_r(mac.c_str(), &address)) { return {}; }
    const auto link = std::find_if(snapshot.links.begin(), snapshot.links.end(), [&](const auto& item) {
        return std::ranges::equal(item.identity.mac, address.ether_addr_octet);
    });
    if (link == snapshot.links.end()) { return {}; }
    const auto& id = link->identity;
    if (!id.ethernet || id.parent_bus != "virtio" || !id.parent_device.starts_with("virtio") ||
        id.master_index || id.peer_namespace || (id.peer_index && id.peer_index != id.index) ||
        !id.ipv6_disabled || id.alias != "sbk-net-agent:" + tag + ":" + id.name) { return {}; }
    return Binding{id, {}};
}

std::string resolver_contents(const std::vector<ln::Ipv4>& addresses) {
    std::string result;
    for (const auto& address : addresses) {
        std::array<char, INET_ADDRSTRLEN> text{};
        if (!::inet_ntop(AF_INET, address.data(), text.data(), text.size())) { throw std::runtime_error("dns address"); }
        result += "nameserver ";
        result += text.data();
        result += '\n';
    }
    return result;
}

struct ResolverState {
    std::optional<std::string> bytes;
    bool operator==(const ResolverState&) const = default;
};

ResolverState lease_resolver(const dh::Parameters& parameters) {
    if (parameters.dns.empty()) { return {}; }
    return {resolver_contents(parameters.dns)};
}

std::optional<std::vector<ln::Ipv4>> parse_resolver(const ResolverState& state) {
    std::vector<ln::Ipv4> result;
    if (!state.bytes) { return result; }
    std::string_view rest = *state.bytes;
    constexpr std::string_view nameserver = "nameserver ";
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        if (end == std::string_view::npos || !rest.starts_with(nameserver) || end <= nameserver.size() ||
            result.size() == 4) { return {}; }
        const auto server = dh::ip(rest.substr(nameserver.size(), end - nameserver.size()));
        if (!server) { return {}; }
        result.push_back(*server);
        rest.remove_prefix(end + 1);
    }
    return result;
}

std::int64_t monotonic_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
}  // namespace

struct LinuxNetworkBackend::Impl {
    Impl(LabNamespace value, LinuxLabHooks callbacks, std::optional<DhcpLabConfig> config,
         const std::optional<FirewallLabConfig>& firewall_config, std::optional<IpsecLabConfig> ipsec_config)
        : scope(std::move(value)), hooks(std::move(callbacks)), netlink(scope.target), dhcp(std::move(config)) {
        if (!valid_namespace(scope)) { throw std::runtime_error("netns_scope"); }
        const bool direct = scope.link_mode == LabLinkMode::qemu_virtio;
        if (scope.physical && (direct || !scope.physical->writable() || !dhcp || !ipsec_config)) {
            throw std::runtime_error("physical_wan_scope");
        }
        if (direct && (ipsec_config || firewall_config)) { throw std::runtime_error("virtio_lab_policy"); }
        if (ipsec_config) {
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
            if (firewall_config) { throw std::runtime_error("ipsec_firewall_owner_conflict"); }
            ipsec = std::make_unique<LinuxIpsecBackend>(scope, std::move(*ipsec_config),
                [this](const ln::NetworkState& state) { return verified_wan(state); });
#else
            throw std::runtime_error("ipsec_lab_disabled");
#endif
        }
        if (firewall_config) { firewall = std::make_unique<NftablesLab>(scope, *firewall_config); }
        if (dhcp) {
            if (!dhcp->client.is_absolute() || !dhcp->hook.is_absolute()) {
                throw std::runtime_error("dhcp_scope");
            }
            if (direct || scope.physical) {
                if (dhcp->upstream_namespace_fd != -1 || dhcp->upstream_link_index != 0) {
                    throw std::runtime_error("unexpected_dhcp_peer");
                }
            } else {
                const auto id = ln::namespace_of_fd(dhcp->upstream_namespace_fd);
                if (!id || id == scope.target || id == scope.supervisor || id == ln::init_namespace() ||
                    dhcp->upstream_link_index <= 0) { throw std::runtime_error("dhcp_scope"); }
            }
            auto opened = platform::linux::open_durable_files(dhcp->resolver_directory);
            if (!opened.ok()) { throw std::runtime_error("dhcp_resolver_scope"); }
            resolver = std::move(opened.files);
            if (!direct && !scope.physical) {
                upstream = ::fcntl(dhcp->upstream_namespace_fd, F_DUPFD_CLOEXEC, 0);
                if (upstream < 0) { throw std::runtime_error("dhcp_peer_descriptor"); }
            }
        }
    }

    ~Impl() { if (upstream >= 0) { ::close(upstream); } }

    struct Change final : NetworkChange {
        Change(Impl& backend, Owned& owned, State goal, bool acquire, bool manage_dns, bool wan, ResolverState dns)
            : backend(backend), owned(owned), baseline(owned.state), goal(goal), wanted_dns(std::move(dns)),
              acquire(acquire), manage_dns(manage_dns), wan(wan) {}

        ~Change() override {
            if (backend.active == this) {
                if (created_client && !committed) { backend.reset_client(); }
                backend.active = nullptr;
                backend.report_until.store(dh::BootTime::max());
            }
        }

        bool write(const OperationWindow& window) override {
            const auto live = [&] { return window.live(); };
            if (manage_dns) {
                backend.active = this;
                old_dns = backend.owned_resolver;
                if (acquire && !select_lease(window, live)) { return false; }
            }
            if (!apply_goal(goal, window)) { return false; }
            if (manage_dns && old_dns != wanted_dns) {
                dns_attempted = true;
                backend.unverified_resolver = wanted_dns;
                if (!backend.set_resolver(old_dns, wanted_dns) ||
                    (backend.hooks.after_dns && !backend.hooks.after_dns(window))) { return false; }
            }
            return true;
        }

        bool apply_goal(const State& target, const OperationWindow& window, bool restoring = false) {
            const auto live = [&] { return window.live(); };
            const auto advance = [&](const State& next) { return step(next, live, window, restoring); };
            const bool address_change = owned.state.address != target.address ||
                owned.state.expires.has_value() != target.expires.has_value();
            if (owned.state.gateway && (owned.state.gateway != target.gateway || address_change)) {
                auto next = owned.state;
                next.gateway.reset();
                if (!advance(next)) { return false; }
            }
            if (owned.state.address && address_change && !advance({owned.state.up, {}, {}, {}})) { return false; }
            if (owned.state.up != target.up &&
                !advance({target.up, owned.state.address, owned.state.gateway, owned.state.expires})) { return false; }
            if (owned.state.address != target.address &&
                !advance({target.up, target.address, {}, target.expires})) { return false; }
            if (owned.state.expires != target.expires) {
                auto next = owned.state;
                next.expires = target.expires;
                if (!advance(next)) { return false; }
            }
            return owned.state.gateway == target.gateway || advance(target);
        }

        bool verify(const OperationWindow& window) override {
            const auto state = backend.read(owned.binding, [&] { return window.live(); });
            return state && backend.defaults_owned(*state) && verify_snapshot(*state);
        }

        bool refresh_candidate(const OperationWindow& window) {
            if (manage_dns) { backend.poll_lease(); }
            if (goal.expires) {
                if (backend.lease_lost || !backend.lease || !dh::remaining(backend.lease->deadline) ||
                    backend.lease_dns != wanted_dns) { return false; }
                if (backend.lease->deadline != *goal.expires) {
                    if (backend.lease->deadline < *goal.expires) {
                        if (backend.firewall) { return false; }
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
                        if (backend.ipsec) { return false; }
#endif
                    }
                    goal.expires = backend.lease->deadline;
                    if (!step(goal, [&] { return window.live(); }, window)) { return false; }
                }
            }
            return true;
        }

        bool verify_snapshot(const ln::NetworkState& state) {
            if (!matches(state, owned.binding, goal) ||
                (manage_dns && backend.get_resolver() != wanted_dns)) { return false; }
            return true;
        }

        const std::optional<int>& peer_namespace() const { return owned.binding.link.peer_namespace; }

        FirewallPort firewall_port(std::string_view id, FirewallZone zone, bool observed) const {
            const auto& state = observed ? owned.state : goal;
            return {id, owned.binding.link.name, owned.binding.link.index, zone, state.address, acquire,
                zone == FirewallZone::wan && state.gateway.has_value()};
        }

        std::optional<dh::BootTime> expiry() const { return goal.expires; }

        bool unchanged() const {
            if (!acquire) { return baseline == goal && (!manage_dns || backend.owned_resolver == wanted_dns); }
            return baseline.expires && backend.lease && !backend.lease_lost &&
                *baseline.expires == backend.lease->deadline && baseline.address == backend.lease->parameters.address &&
                baseline.gateway == backend.lease->parameters.gateway;
        }

        bool can_report(const OperationWindow& window) {
            if (!goal.expires) { return window.live(); }
            backend.poll_lease();
            const auto cutoff = receipt_deadline();
            backend.report_until.store(cutoff);
            const auto now = dh::now();
            return window.live() && now && *now < cutoff;
        }

        dh::BootTime receipt_deadline() const {
            if (!goal.expires) { return dh::BootTime::max(); }
            if (!backend.lease || backend.lease_lost || backend.lease->deadline < *goal.expires ||
                backend.lease_dns != wanted_dns) {
                return dh::BootTime{};
            }
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
            if (backend.ipsec) { return std::min(*goal.expires - 500ms, backend.ipsec->report_cutoff()); }
#endif
            return *goal.expires - 500ms;
        }

        bool restore(const OperationWindow& window) override {
            const auto live = [&] { return window.live(); };
            bool restored = true;
            if (manage_dns) {
                if (created_client) { backend.reset_client(); }
                else if (baseline.expires) { backend.poll_lease(); }
                if (!baseline_live()) { return restore_without_lease(window); }
                if (dns_attempted) {
                    const auto current_dns = backend.get_resolver();
                    restored = current_dns && (*current_dns == old_dns ||
                        (*current_dns == wanted_dns && backend.set_resolver(wanted_dns, old_dns)));
                    if (restored) { backend.unverified_resolver.reset(); }
                }
            }
            while (count > 0 && live()) {
                if (baseline.expires) { backend.poll_lease(); }
                if (!baseline_live()) { return restore_without_lease(window); }
                if (lease_changed()) { return restore_renewed(window) && restored; }
                const auto& entry = journal[count - 1];
                auto current = backend.read(owned.binding, live);
                if (!current) { return false; }
                if (!matches(*current, owned.binding, entry.before, Match::rollback)) {
                    if (!matches(*current, owned.binding, entry.after, Match::rollback)) { return false; }
                    // Reconcile even when the inverse ACK was lost. Never adopt an unrelated state.
                    owned.state = entry.after;
                    owned.unverified = entry.before;
                    (void)mutate(entry.after, entry.before, live);
                    current = backend.read(owned.binding, live);
                    if (!current || !matches(*current, owned.binding, entry.before, Match::rollback)) { return false; }
                }
                owned.state = entry.before;
                owned.unverified.reset();
                --count;
            }
            if (baseline.expires) {
                backend.poll_lease();
                if (!baseline_live()) { return restore_without_lease(window); }
                if (lease_changed()) { return restore_renewed(window) && restored; }
            }
            const auto state = backend.read(owned.binding, live);
            return restored && count == 0 && state && matches(*state, owned.binding, baseline);
        }

        void confirm(std::uint64_t revision) noexcept {
            committed = true;
            backend.owned_resolver = std::move(wanted_dns);
            backend.unverified_resolver.reset();
            backend.committed_wan = wan ? &owned : nullptr;
            backend.revision = revision;
            if (!goal.expires) { backend.reset_client(); }
        }

    private:
        bool baseline_live() const {
            return !baseline.expires || (!backend.lease_lost && backend.lease && backend.client_port == &owned &&
                dh::remaining(backend.lease->deadline) != 0);
        }

        bool lease_changed() const {
            return baseline.expires && *baseline.expires != backend.lease->deadline;
        }

        bool restore_renewed(const OperationWindow& window) {
            const auto live = [&] { return window.live(); };
            if (!backend.reconcile(owned, live, Match::rollback)) { return false; }
            while (live()) {
                auto target = baseline;
                target.expires = backend.lease->deadline;
                if (!apply_goal(target, window, true)) { return false; }
                const auto state = backend.read(owned.binding, live);
                if (!state || !matches(*state, owned.binding, target)) { return false; }
                backend.poll_lease();
                if (!baseline_live()) { return restore_without_lease(window); }
                if (backend.lease->deadline == *target.expires) { return true; }
            }
            return false;
        }

        bool restore_without_lease(const OperationWindow& window) {
            backend.lose_wan(owned, wanted_dns, old_dns, window);
            return false;
        }

        bool select_lease(const OperationWindow& window, const ln::Continue& live) {
            if (!owned.state.up && !step({true, {}, {}, {}}, live, window)) { return false; }
            if (!backend.client) {
                if (backend.retired_client) { return false; }
                const auto current = backend.read(owned.binding, live);
                if (!current || !matches(*current, owned.binding, owned.state) || !live()) { return false; }
                backend.client = dh::Client::start(backend.dhcp->client, backend.dhcp->hook, owned.binding.link.name);
                if (!backend.client) { return false; }
                created_client = true;
                backend.client_port = &owned;
                backend.emit("discovering");
                const auto until = std::min(window.deadline, Clock::now() + 8s);
                while (window.live() && Clock::now() < until) {
                    auto incoming = backend.client->event();
                    if (incoming.kind == dh::EventKind::lost) { backend.emit(incoming.reason); return false; }
                    if (incoming.kind == dh::EventKind::bound) {
                        backend.lease = std::move(incoming.lease);
                        backend.lease_dns = lease_resolver(backend.lease->parameters);
                        break;
                    }
                    std::this_thread::sleep_for(10ms);
                }
                if (backend.lease) { backend.emit("lease_bound"); }
            } else {
                backend.poll_lease();
            }
            if (!window.live() || backend.client_port != &owned || !backend.lease || backend.lease_lost) { return false; }
            const auto& lease = *backend.lease;
            goal = {true, lease.parameters.address, lease.parameters.gateway, lease.deadline};
            const auto current = backend.read(owned.binding, live);
            if (!current || backend.conflict(*current, owned.binding, goal)) { return false; }
            wanted_dns = backend.lease_dns;
            return true;
        }

        bool step(const State& next, const ln::Continue& live, const OperationWindow& window, bool restoring = false) {
            const auto current = backend.read(owned.binding, live);
            if (!current || !matches(*current, owned.binding, owned.state, restoring ? Match::rollback : Match::exact) ||
                !backend.defaults_owned(*current) || (!restoring && count == journal.size())) { return false; }
            if (!restoring) { journal[count++] = {owned.state, next}; }
            owned.unverified = next;
            const bool ack = mutate(owned.state, next, live);
            if (!restoring && (!ack || (backend.hooks.after_ack && !backend.hooks.after_ack(window)))) {
                return false;
            }
            const auto observed = backend.read(owned.binding, live);
            if (!observed || !matches(*observed, owned.binding, next)) { return false; }
            owned.state = next;
            owned.unverified.reset();
            return true;
        }

        bool mutate(const State& before, const State& after, const ln::Continue& live) const {
            return backend.mutate(owned.binding, before, after, live);
        }

        struct JournalEntry { State before, after; };
        Impl& backend;
        Owned& owned;
        State baseline, goal;
        ResolverState old_dns, wanted_dns;
        bool acquire, manage_dns, wan, created_client{}, dns_attempted{}, committed{};
        // Delete route, delete address, change flags, add address, add route.
        std::array<JournalEntry, 6> journal{};
        std::size_t count{};
    };

    bool verify_ports(const NetworkChanges& changes, const OperationWindow& window) {
        if (changes.empty()) { return window.live(); }
        const auto live = [&] { return window.live(); };
        std::optional<int> peer;
        for (const auto& change : changes) {
            auto& entry = static_cast<Change&>(*change);
            if (!live() || !entry.refresh_candidate(window)) { return false; }
            if (entry.peer_namespace()) { peer = entry.peer_namespace(); }
        }
        if (peer && netlink.peer_namespace(upstream, live) != peer) { return false; }
        const auto snapshot = capture(live);
        return snapshot && defaults_owned(*snapshot) && std::all_of(changes.begin(), changes.end(), [&](const auto& change) {
            return live() && static_cast<Change&>(*change).verify_snapshot(*snapshot);
        });
    }

    FirewallCheck check_committed(const CompiledFirewallPolicy& policy, const OperationWindow& window) {
        const auto live = [&] { return window.live(); };
        const auto snapshot = capture(live);
        if (!snapshot) { return FirewallCheck::unavailable; }
        if (!defaults_owned(*snapshot)) { return FirewallCheck::mismatch; }
        for (const auto& entry : policy.zones) {
            const auto port = ownership.find(entry.port_id);
            if (port == ownership.end() || !matches(*snapshot, port->second.binding, port->second.state) ||
                port->second.binding.link.index != entry.ifindex || port->second.binding.link.name != entry.ifname) {
                return FirewallCheck::mismatch;
            }
            const auto remote = port->second.binding.link.peer_namespace;
            if (remote) {
                const auto observed = netlink.peer_namespace(upstream, live);
                if (!observed) { return FirewallCheck::unavailable; }
                if (observed != remote) { return FirewallCheck::mismatch; }
            }
        }
        if (policy.dhcp_wan_ifindex && (!lease || lease_lost || !dh::remaining(lease->deadline))) {
            return FirewallCheck::mismatch;
        }
        if (resolver) {
            const auto observed = get_resolver();
            if (!observed) { return FirewallCheck::unavailable; }
            if (*observed != owned_resolver) { return FirewallCheck::mismatch; }
        }
        return live() ? FirewallCheck::ok : FirewallCheck::unavailable;
    }

    // Own the whole topology change so rollback cannot restore ports while a candidate gate is open.
    struct FirewallChange final : NetworkChange {
        FirewallChange(Impl& backend, const NetworkPlan& plan, NetworkChanges&& changes)
            : backend(backend), ports(std::move(changes)) {
            bindings.reserve(plan.size());
            for (const auto& port : plan) { bindings.emplace_back(port.binding.id, port.desired.role); }
        }

        ~FirewallChange() override {
            if (backend.active_firewall == this) { backend.active_firewall = nullptr; }
        }

        bool preflight(const OperationWindow& window) {
            if (!backend.firewall->preflight(window)) { return false; }
            const auto planned = topology(false);
            const auto& policy = backend.firewall->policy();
            auto checked = compile_firewall_policy(policy, planned);
            for (const auto& port : planned) {
                if (port.zone == FirewallZone::disabled) { continue; }
                closed.zones.push_back({std::string(port.port_id), std::string(port.ifname), port.ifindex, port.zone});
                if (port.dhcp && port.zone == FirewallZone::wan) { closed.dhcp_wan_ifindex = port.ifindex; }
            }
            closed.protected_destinations = policy.protected_destinations();
            const auto* error = std::get_if<FirewallPolicyError>(&checked);
            if (!error) { return backend.firewall->fits(std::get<CompiledFirewallPolicy>(checked)); }
            return *error == FirewallPolicyError::uplink_unready && closed.dhcp_wan_ifindex.has_value();
        }

        bool write(const OperationWindow& window) override {
            backend.active_firewall = this;
            if (backend.committed_firewall && std::ranges::all_of(ports, [](const auto& value) {
                return static_cast<const Change&>(*value).unchanged();
            }) && backend.check_committed(*backend.committed_firewall, window) == FirewallCheck::ok) {
                auto exact = compile_firewall_policy(backend.firewall->policy(), topology(true));
                if (auto* compiled = std::get_if<CompiledFirewallPolicy>(&exact);
                    compiled && *compiled == *backend.committed_firewall && backend.firewall->verify(window)) {
                    candidate = std::move(*compiled);
                    reused = true;
                    verified_in_write = true;
                    return true;
                }
            }

            started = true;
            if (!backend.firewall->stage(closed, window) || !stage_ok("staged", window)) { return false; }
            for (auto& change : ports) {
                if (!window.live()) { return false; }
                ++attempted;
                if (!change->write(window)) { return false; }
            }
            if (!backend.verify_ports(ports, window)) { return false; }
            auto result = compile_firewall_policy(backend.firewall->policy(), topology(true));
            auto* compiled = std::get_if<CompiledFirewallPolicy>(&result);
            if (!compiled) { return false; }
            candidate = std::move(*compiled);
            if (!backend.firewall->install(*candidate, candidate_expiry(), window) || !stage_ok("installed", window)) {
                return false;
            }
            verified_in_write = !backend.hooks.after_firewall;
            return true;
        }

        bool verify(const OperationWindow& window) override {
            // This check follows write synchronously on the same executor. The receipt always takes a fresh snapshot.
            if (std::exchange(verified_in_write, false)) { return window.live(); }
            return verify_now(window);
        }

        bool verify_now(const OperationWindow& window) {
            return candidate && (reused ? backend.check_committed(*candidate, window) == FirewallCheck::ok
                                        : backend.verify_ports(ports, window)) &&
                backend.firewall->verify(window);
        }

        bool may_report(const OperationWindow& window) {
            if ((backend.active && !backend.active->can_report(window)) || !verify_now(window)) { return false; }
            auto cutoff = backend.firewall->report_cutoff();
            if (closed.dhcp_wan_ifindex) {
                backend.poll_lease();
                if (!backend.lease || backend.lease_lost) { return false; }
                cutoff = std::min(cutoff, backend.lease->deadline - 500ms);
                const auto installed = reused && backend.client_port ? backend.client_port->state.expires : candidate_expiry();
                if (!installed || backend.lease->deadline < *installed) { return false; }
            }
            backend.report_until.store(cutoff);
            const auto now = dh::now();
            return now && *now < cutoff && window.live();
        }

        bool restore(const OperationWindow& window) override {
            if (!started) { return window.live(); }
            bool ok = backend.firewall->close(window) == FirewallCheck::ok;
            if (ok) {
                // Check every inverse write that was attempted before restoring the old policy.
                while (attempted > 0 && window.live()) { ok = ports[--attempted]->restore(window) && ok; }
                ok = ok && attempted == 0 && window.live();
            }
            if (ok && backend.committed_firewall) {
                const auto& prior = *backend.committed_firewall;
                ok = backend.check_committed(prior, window) == FirewallCheck::ok && backend.firewall->install(prior,
                    prior.dhcp_wan_ifindex ? std::optional{backend.lease->deadline} : std::nullopt, window, false);
            } else if (ok) {
                ok = backend.firewall->remove_closed(window);
            }
            backend.clear_firewall_retry();
            if (!ok) { backend.committed_firewall.reset(); (void)backend.firewall->close(window); }
            return ok;
        }

        std::chrono::milliseconds restore_budget() const noexcept override { return 2500ms; }

        void confirm() noexcept {
            // Reuse did not change the installed policy. Its lease may have been
            // withdrawn while the coordinator was waiting for the Manager ACK.
            if (reused) { return; }
            backend.committed_firewall = std::move(candidate);
            backend.clear_firewall_retry();
        }

        bool lease_changed() const {
            if (!closed.dhcp_wan_ifindex) { return false; }
            const auto expires = candidate_expiry();
            return !backend.lease || backend.lease_lost || (expires && backend.lease->deadline < *expires);
        }

    private:
        std::vector<FirewallPort> topology(bool observed) const {
            std::vector<FirewallPort> result;
            result.reserve(bindings.size());
            for (std::size_t i = 0; i < bindings.size(); ++i) {
                result.push_back(static_cast<const Change&>(*ports[i]).firewall_port(bindings[i].first, bindings[i].second, observed));
            }
            return result;
        }

        std::optional<dh::BootTime> candidate_expiry() const {
            for (const auto& change : ports) {
                if (const auto expires = static_cast<const Change&>(*change).expiry()) { return expires; }
            }
            return {};
        }

        bool stage_ok(std::string_view stage, const OperationWindow& w) {
            return !backend.hooks.after_firewall || backend.hooks.after_firewall(stage, backend.firewall->policy().digest(), w);
        }

        Impl& backend;
        NetworkChanges ports;
        std::vector<std::pair<std::string, FirewallZone>> bindings;
        CompiledFirewallPolicy closed;
        std::optional<CompiledFirewallPolicy> candidate;
        std::size_t attempted{};
        bool started{}, reused{}, verified_in_write{};
    };

    bool defaults_owned(const ln::NetworkState& snapshot) const {
        return std::all_of(snapshot.routes.begin(), snapshot.routes.end(), [&](const auto& route) {
            if (!is_default(route)) { return true; }
            return std::any_of(ownership.begin(), ownership.end(), [&](const auto& record) {
                return owned_default(route, record.second.binding.link.index, record.second.state);
            });
        });
    }

    std::optional<ln::NetworkState> read(const Binding& binding, const ln::Continue& live) const {
        if (binding.link.peer_namespace &&
            netlink.peer_namespace(upstream, live) != binding.link.peer_namespace) { return {}; }
        return capture(live);
    }

    std::optional<ln::NetworkState> capture(const ln::Continue& live) const {
        if (hooks.snapshot_read) { hooks.snapshot_read(); }
        auto snapshot = netlink.read(live);
        if (scope.physical && snapshot && !scope.physical->ready(*snapshot)) { return {}; }
        return snapshot;
    }

    bool conflict(const ln::NetworkState& snapshot, const Binding& binding, const State& goal) const {
        const auto index = binding.link.index;
        for (const auto& route : snapshot.routes) {
            if (route.index == index) { continue; }
            if ((goal.gateway && is_default(route)) || (goal.address && overlaps_route(route, *goal.address))) {
                return true;
            }
        }
        if (goal.expires && goal.address) {
            for (const auto& other : planned_static) {
                ln::Route subnet;
                subnet.family = AF_INET;
                subnet.table = RT_TABLE_MAIN;
                subnet.prefix = other.length;
                subnet.destination = other.address;
                if (overlaps_route(subnet, *goal.address)) { return true; }
            }
        }
        return false;
    }

    bool mutate(const Binding& binding, const State& before, const State& after, const ln::Continue& live) const {
        if (scope.physical) {
            const auto fresh = capture(live);
            if (!fresh || !pinned(*fresh, binding)) { return false; }
        }
        const auto index = binding.link.index;
        if (before.gateway != after.gateway) {
            return netlink.default_route(index, after.gateway ? *after.gateway : *before.gateway, after.gateway.has_value(),
                                         live, (after.gateway ? after.expires : before.expires).has_value());
        }
        if (before.address != after.address || before.expires != after.expires) {
            const auto lifetime = after.expires ? std::optional{dh::remaining(*after.expires)} : std::nullopt;
            return netlink.address(index, after.address ? *after.address : *before.address, after.address.has_value(),
                                   live, lifetime, before.address && before.address == after.address);
        }
        return netlink.set_up(index, after.up, live);
    }

    std::optional<ResolverState> get_resolver() const {
        auto value = resolver->read("resolv.conf", 256);
        if (value.error == platform::FileError::missing) { return ResolverState{}; }
        if (!value.ok()) { return {}; }
        return ResolverState{std::move(value.bytes)};
    }

    bool set_resolver(const ResolverState& before, const ResolverState& after) {
        if (get_resolver() != before) { return false; }
        if (before == after) { return true; }
        if (!after.bytes) {
            if (!resolver->remove_file("resolv.conf").ok()) { return false; }
        } else {
            if (!resolver->write_new("resolv.next", *after.bytes).ok()) { return false; }
            if (!resolver->replace_file("resolv.next", "resolv.conf").ok()) {
                (void)resolver->remove_file("resolv.next");
                return false;
            }
        }
        return resolver->sync_directory("").ok() && get_resolver() == after;
    }

    void emit(std::string_view event) const noexcept {
        if (!hooks.lease_event) { return; }
        try { hooks.lease_event(event, revision, client ? client->pid() : -1); }
        catch (...) {}
    }

    void poll_lease() {
        if (!client || lease_lost) { return; }
        std::string_view loss_reason;
        for (unsigned i = 0; i < 4; ++i) {
            auto incoming = client->event();
            if (incoming.kind == dh::EventKind::idle) { return; }
            if (incoming.kind == dh::EventKind::lost) { loss_reason = incoming.reason; break; }
            if (incoming.kind != dh::EventKind::renewed || !lease ||
                incoming.lease->parameters.address != lease->parameters.address ||
                incoming.lease->parameters.gateway != lease->parameters.gateway) { loss_reason = "lease_changed"; break; }
            if (incoming.lease->parameters.dns != lease->parameters.dns) {
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
                if (ipsec) {
                    lease_dns = lease_resolver(incoming.lease->parameters);
                    lease->parameters.dns = std::move(incoming.lease->parameters.dns);
                    invalidate_lease_receipt();
                } else
#endif
                { loss_reason = "lease_changed"; break; }
            }
            if (incoming.lease->deadline < lease->deadline) { invalidate_lease_receipt(); }
            lease->deadline = incoming.lease->deadline;
        }
        invalidate_lease_receipt();
        lease_lost = true;
        if (!loss_reason.empty()) { emit(loss_reason); }
    }

    void invalidate_lease_receipt() noexcept {
        if (firewall || (active && active->expiry())) { report_until.store(dh::BootTime{}); }
    }

#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    std::optional<VerifiedWanLease> verified_wan(const ln::NetworkState& snapshot) {
        poll_lease();
        if (!client_port || lease_lost || !lease || pending_cleanup || client_port->unverified) { return {}; }
        const auto& binding = client_port->binding;
        const auto& state = client_port->state;
        if (!state.expires || !state.gateway || state.gateway != lease->parameters.gateway ||
            state.address != lease->parameters.address || !matches(snapshot, binding, state) ||
            !defaults_owned(snapshot)) { return {}; }
        const auto deadline = std::min(*state.expires, lease->deadline);
        if (dh::remaining(deadline) <= 1U) { return {}; }
        return VerifiedWanLease{binding.link.index, *state.address, deadline};
    }
#endif

    void reset_client() noexcept {
        if (client) {
            client->request_stop();
            retired_client = std::move(client);
        }
        lease.reset();
        lease_dns = {};
        client_port = nullptr;
        lease_lost = false;
    }

    bool clear_resolver(const ResolverState& staged, const ResolverState& prior, const ln::Continue& live) {
        if (!live()) { return false; }
        const auto observed = get_resolver();
        if (!observed) { return false; }
        if (!observed->bytes) { return true; }
        return (*observed == staged || *observed == prior) && set_resolver(*observed, {});
    }

    struct WanCleanup {
        Owned* port;
        ResolverState staged, prior;
        Clock::time_point retry{};
        bool failed{};
    };

    void lose_wan(Owned& port, const ResolverState& staged_dns, const ResolverState& prior_dns,
                  const OperationWindow& window) {
        invalidate_lease_receipt();
        committed_firewall.reset();
        clear_firewall_retry();
        pending_cleanup.emplace(WanCleanup{&port, staged_dns, prior_dns});
        retry_cleanup(window);
        reset_client();
    }

    void retry_cleanup(const OperationWindow& window, bool firewall_closed = false) {
        const auto live = [&] { return window.live(); };
        auto& cleanup = *pending_cleanup;
        bool closed = firewall_closed || !firewall || firewall->close(window) == FirewallCheck::ok;
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
        if (ipsec && !firewall_closed) { closed = ipsec->withdraw_wan(window); }
#endif
        if (!closed) {
            if (!cleanup.failed) { emit("lease_cleanup_failed"); }
            cleanup.failed = true;
            cleanup.retry = Clock::now() + 250ms;
            return;
        }
        const bool dns_ok = clear_resolver(cleanup.staged, cleanup.prior, live);
        if (dns_ok) {
            owned_resolver = {};
            unverified_resolver.reset();
        }
        const bool cleaned = (!hooks.cleanup_ready || hooks.cleanup_ready()) &&
            clear_port(*cleanup.port, cleanup.port->state.up, live);
        if (dns_ok && cleaned) {
            emit("lease_lost");
            pending_cleanup.reset();
        } else {
            if (!cleanup.failed) { emit("lease_cleanup_failed"); }
            cleanup.failed = true;
            cleanup.retry = Clock::now() + 250ms;
        }
    }

    bool clear_port(Owned& port, bool up, const ln::Continue& live) {
        if (!reconcile(port, live)) { return false; }
        auto next = port.state;
        if (next.gateway) {
            next.gateway.reset();
            if (!clear_kernel(port, next, live)) { return false; }
        }
        if (next.address) {
            next.address.reset();
            next.expires.reset();
            if (!clear_kernel(port, next, live)) { return false; }
        }
        if (next.up == up) { return true; }
        next.up = up;
        return clear_kernel(port, next, live);
    }

    bool reconcile(Owned& port, const ln::Continue& live, Match mode = Match::cleanup) {
        if (!port.unverified) { return true; }
        const auto observed = read(port.binding, live);
        if (!observed) { return false; }
        // In cleanup either candidate can be missing an expired address. Prefer
        // the requested state if both match because it was the last mutation.
        if (matches(*observed, port.binding, *port.unverified, mode)) { port.state = *port.unverified; }
        else if (!matches(*observed, port.binding, port.state, mode)) { return false; }
        port.unverified.reset();
        return true;
    }

    bool clear_kernel(Owned& port, const State& next, const ln::Continue& live) {
        auto observed = read(port.binding, live);
        if (!observed) { return false; }
        if (!matches(*observed, port.binding, next, Match::cleanup)) {
            if (!matches(*observed, port.binding, port.state, Match::cleanup)) { return false; }
            port.unverified = next;
            (void)mutate(port.binding, port.state, next, live);
            observed = read(port.binding, live);
            if (!observed || !matches(*observed, port.binding, next, Match::cleanup)) { return false; }
        }
        port.state = next;
        port.unverified.reset();
        return true;
    }

    void maintain(const OperationWindow& window) {
        const auto live = [&] { return window.live(); };
        reap_client();
        if (pending_cleanup && !active && Clock::now() >= pending_cleanup->retry) { retry_cleanup(window); }
        if (!client || !client_port || !lease) { maintain_firewall(window); return; }
        poll_lease();
        auto& port = *client_port;
        const auto expires = port.state.expires;
        if (active) {
            auto until = active->receipt_deadline();
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
            if (ipsec && (lease_lost || (expires && lease->deadline < *expires))) { (void)ipsec->withdraw_wan(window); }
#endif
            if (active_firewall) {
                if (active_firewall->lease_changed()) {
                    report_until.store(dh::BootTime{});
                    (void)firewall->close(window);
                }
                until = std::min(until, firewall->report_cutoff());
            }
            report_until.store(until);
            return;
        }
        if (lease_lost || !expires || dh::remaining(*expires) <= 1U || dh::remaining(lease->deadline) <= 1U) {
            lose_wan(port, owned_resolver, owned_resolver, window);
            return;
        }
        const bool dns_changed = lease_dns != owned_resolver;
        if (lease->deadline == *expires && !dns_changed) { maintain_firewall(window); return; }
        const bool shortened = firewall && committed_firewall && lease->deadline < *expires;
        if (shortened) {
            report_until.store(dh::BootTime{});
            if (firewall->close(window) != FirewallCheck::ok) {
                lose_wan(port, owned_resolver, owned_resolver, window);
                return;
            }
        }
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
        if (ipsec && lease->deadline < *expires && !ipsec->withdraw_wan(window)) {
            lose_wan(port, owned_resolver, owned_resolver, window);
            return;
        }
#endif
        auto next = port.state;
        next.expires = lease->deadline;
        const auto observed = read(port.binding, live);
        if (!observed || !matches(*observed, port.binding, port.state) ||
            !defaults_owned(*observed) || get_resolver() != owned_resolver) {
            lease_lost = true;
            lose_wan(port, owned_resolver, owned_resolver, window);
            return;
        }
        if (next != port.state) {
            port.unverified = next;
            (void)mutate(port.binding, port.state, next, live);
            auto renewed = read(port.binding, live);
            if (!renewed && live()) { renewed = read(port.binding, live); }
            if (!renewed || !matches(*renewed, port.binding, next)) {
                lease_lost = true;
                lose_wan(port, owned_resolver, owned_resolver, window);
                return;
            }
            port.state = next;
            port.unverified.reset();
        }
        if (dns_changed) {
            unverified_resolver = lease_dns;
            if (!live() || !set_resolver(owned_resolver, lease_dns)) {
                lose_wan(port, lease_dns, owned_resolver, window);
                return;
            }
            owned_resolver = lease_dns;
            unverified_resolver.reset();
        }
        maintain_firewall(window, shortened);
        emit("lease_renewed");
    }

    void clear_firewall_retry() noexcept {
        firewall_retry.reset();
        firewall_retry_count = 0;
        firewall_close_pending = false;
    }

    [[nodiscard]] Clock::time_point firewall_deadline() const noexcept {
        return firewall_retry.value_or(firewall->refresh_due());
    }

    void maintain_firewall(const OperationWindow& window, bool force = false) {
        if (!committed_firewall) { return; }
        if (force && !firewall_retry) { firewall_retry = Clock::now(); }
        if (active_firewall || Clock::now() < firewall_deadline()) { return; }
        auto& applied = *committed_firewall;
        auto result = check_committed(applied, window);
        if (result == FirewallCheck::ok && firewall_close_pending) {
            result = firewall->close(window);
        }
        if (result == FirewallCheck::ok) {
            result = firewall->refresh(applied.dhcp_wan_ifindex ? std::optional{lease->deadline} : std::nullopt, window);
        }
        if (result == FirewallCheck::ok) { clear_firewall_retry(); return; }

        report_until.store(dh::BootTime{});
        firewall_close_pending = firewall->close(window) != FirewallCheck::ok;
        constexpr unsigned max_refresh_retries = 2;
        if (result == FirewallCheck::unavailable && firewall_retry_count < max_refresh_retries) {
            ++firewall_retry_count;
            firewall_retry = Clock::now() + 250ms;
            return;
        }
        committed_firewall.reset();
        clear_firewall_retry();
        if (hooks.preflight_rejected) { hooks.preflight_rejected("firewall_refresh_failed"); }
    }

    void reap_client() noexcept {
        if (!retired_client) { return; }
        if (hooks.reap_ready) {
            try { if (!hooks.reap_ready()) { return; } }
            catch (...) { return; }
        }
        if (retired_client->reap()) { retired_client.reset(); }
    }

    [[nodiscard]] Clock::time_point maintenance_deadline() const noexcept {
        auto due = client || retired_client ? Clock::now() + 20ms : Clock::time_point::max();
        if (pending_cleanup && !active) { due = std::min(due, pending_cleanup->retry); }
        if (committed_firewall && !active_firewall) { due = std::min(due, firewall_deadline()); }
        return due;
    }

    bool shutdown(const OperationWindow& window) {
        const auto live = [&] { return window.live(); };
        if (firewall) {
            report_until.store(dh::BootTime{});
            auto closed = firewall->close(window);
            if (closed == FirewallCheck::unavailable && live()) { closed = firewall->close(window); }
            if (closed != FirewallCheck::ok) { reset_client(); return false; }
        }
        committed_firewall.reset();
        clear_firewall_retry();
        reset_client();
        if (pending_cleanup) { retry_cleanup(window, true); }
        bool clean = !pending_cleanup;
        if (resolver && (owned_resolver.bytes || unverified_resolver)) {
            const auto& staged = unverified_resolver ? *unverified_resolver : owned_resolver;
            const bool dns_ok = clear_resolver(staged, owned_resolver, live);
            if (dns_ok) {
                owned_resolver = {};
                unverified_resolver.reset();
            }
            clean = dns_ok && clean;
        }
        for (auto& entry : ownership) {
            auto& port = entry.second;
            if (port.unverified || port.state.address || port.state.gateway || port.state.up != port.initial_up) {
                clean = clear_port(port, port.initial_up, live) && clean;
            }
        }
        while (retired_client && live()) {
            reap_client();
            if (retired_client) { std::this_thread::sleep_for(5ms); }
        }
        return clean && !retired_client && (!firewall || firewall->remove_closed(window));
    }

    std::optional<NetworkChanges> reject(std::string_view reason) const {
        if (hooks.preflight_rejected) { hooks.preflight_rejected(reason); }
        return {};
    }

    LabNamespace scope;
    LinuxLabHooks hooks;
    ln::NetlinkIpv4 netlink;
    std::map<std::string, Owned> ownership;
    std::optional<DhcpLabConfig> dhcp;
    std::unique_ptr<NftablesLab> firewall;
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    std::unique_ptr<LinuxIpsecBackend> ipsec;
#endif
    std::optional<CompiledFirewallPolicy> committed_firewall;
    std::optional<Clock::time_point> firewall_retry;
    unsigned firewall_retry_count{};
    bool firewall_close_pending{};
    int upstream{-1};
    std::unique_ptr<platform::DurableFiles> resolver;
    ResolverState owned_resolver;
    std::optional<ResolverState> unverified_resolver;
    std::unique_ptr<dh::Client> client;
    std::unique_ptr<dh::Client> retired_client;
    std::optional<WanCleanup> pending_cleanup;
    std::optional<dh::Lease> lease;
    ResolverState lease_dns;
    std::vector<ln::Ipv4Prefix> planned_static;
    Owned* client_port{};
    Owned* committed_wan{};
    Change* active{};
    FirewallChange* active_firewall{};
    std::atomic<dh::BootTime> report_until{dh::BootTime::max()};
    std::uint64_t revision{};
    bool lease_lost{};
};

LinuxNetworkBackend::LinuxNetworkBackend(LabNamespace ns, LinuxLabHooks hooks, std::optional<DhcpLabConfig> config,
                                         std::optional<FirewallLabConfig> firewall, std::optional<IpsecLabConfig> ipsec)
    : impl_(std::make_unique<Impl>(std::move(ns), std::move(hooks), std::move(config), firewall, std::move(ipsec))) {}
LinuxNetworkBackend::~LinuxNetworkBackend() = default;

IpsecLifecycle* LinuxNetworkBackend::ipsec_lifecycle() noexcept {
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec) { return &impl_->ipsec->lifecycle(); }
#endif
    return nullptr;
}
void LinuxNetworkBackend::maintain(const OperationWindow& window) {
    impl_->maintain(window);
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec && Clock::now() >= impl_->ipsec->maintenance_deadline()) { impl_->ipsec->maintain(window); }
#endif
}
mc::NetworkObservation LinuxNetworkBackend::observe_ipv4(const OperationWindow& window) {
    auto& backend = *impl_;
    mc::NetworkObservation sample;
    // Stamp the start of the Netlink dump so slow readback cannot extend age.
    sample.sampled_ns = monotonic_ns();
    const auto live = [&] { return window.live(); };
    const auto snapshot = live() && valid_namespace(backend.scope) ? backend.capture(live) : std::nullopt;
    if (!snapshot || !live()) { return sample; }
    const auto verified_defaults = backend.defaults_owned(*snapshot);
    std::optional<std::string> dns_source;
    for (const auto& [id, port] : backend.ownership) {
        if (!live()) { return mc::NetworkObservation{{}, {}, 0, sample.sampled_ns, {}, {}}; }
        if (port.unverified || !matches(*snapshot, port.binding, port.state)) { continue; }
        if (port.binding.link.peer_namespace &&
            backend.netlink.peer_namespace(backend.upstream, live) != port.binding.link.peer_namespace) { continue; }
        mc::ObservedIpv4Port observed{id, {}, {}, {}, {}};
        if (port.state.expires) {
            if (&port != backend.client_port || !backend.lease || backend.lease_lost || backend.pending_cleanup ||
                backend.lease->parameters.address != port.state.address ||
                backend.lease->parameters.gateway != port.state.gateway) { continue; }
            const auto expiry = std::min(*port.state.expires, backend.lease->deadline);
            if (dh::remaining(expiry) <= 1U) { continue; }
            observed.lease_until_boot_ns = expiry.count();
        }
        const auto address = std::find_if(snapshot->addresses.begin(), snapshot->addresses.end(), [&](const auto& entry) {
            return entry.index == port.binding.link.index && entry.ipv4.has_value();
        });
        if (address != snapshot->addresses.end()) {
            observed.address = address->ipv4->address;
            observed.prefix = address->ipv4->length;
        }
        if (verified_defaults) {
            const auto route = std::find_if(snapshot->routes.begin(), snapshot->routes.end(), [&](const auto& entry) {
                return owned_default(entry, port.binding.link.index, port.state);
            });
            if (route != snapshot->routes.end()) { observed.gateway = route->gateway; }
        } else if (port.state.gateway) {
            // A competing default makes the verified gateway ambiguous for this port.
            continue;
        }
        if (&port == backend.committed_wan) { dns_source = id; }
        sample.ports.push_back(std::move(observed));
    }
    if (backend.resolver && !backend.unverified_resolver && live() &&
        (!backend.client_port || backend.lease_dns == backend.owned_resolver) && (!backend.committed_wan || dns_source)) {
        const auto state = backend.get_resolver();
        if (state && *state == backend.owned_resolver && live()) {
            auto servers = parse_resolver(*state);
            if (servers && (servers->empty() || dns_source)) {
                sample.dns = mc::ObservedNetworkDns{std::move(dns_source), std::move(*servers), monotonic_ns()};
            }
        }
    }
    return sample;
}
std::optional<bool> LinuxNetworkBackend::observe_policy(const mc::Version& version, const OperationWindow& window) {
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec) { return impl_->ipsec->observe_committed(version, window); }
#else
    (void)version;
    (void)window;
#endif
    return {};
}
Clock::time_point LinuxNetworkBackend::maintenance_deadline() const noexcept {
    auto due = impl_->maintenance_deadline();
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec) { due = std::min(due, impl_->ipsec->maintenance_deadline()); }
#endif
    return due;
}
bool LinuxNetworkBackend::shutdown(const OperationWindow& window) {
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec && !impl_->ipsec->shutdown(window)) { return false; }
#endif
    return impl_->shutdown(window);
}
std::chrono::milliseconds LinuxNetworkBackend::shutdown_budget() const noexcept {
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec) { return 3s; }
#endif
    return impl_->firewall ? 2500ms : 1s;
}
void LinuxNetworkBackend::commit(const mc::Version& version) noexcept {
    if (impl_->active) { impl_->active->confirm(version.revision); }
    if (impl_->active_firewall) {
        impl_->active_firewall->confirm();
        impl_->revision = version.revision;
    }
#ifdef SBK_EDGE_ENABLE_IPSEC_LAB
    if (impl_->ipsec) { impl_->ipsec->commit(version); }
#endif
}
bool LinuxNetworkBackend::may_report_applied(const OperationWindow& window) {
    if (impl_->active_firewall) { return impl_->active_firewall->may_report(window); }
    return impl_->active ? impl_->active->can_report(window) : window.live();
}

bool LinuxNetworkBackend::report_is_current() const noexcept {
    const auto until = impl_->report_until.load();
    if (until == dh::BootTime::max()) { return true; }
    const auto now = dh::now();
    return now && *now < until;
}

bool LinuxNetworkBackend::verify(const NetworkChanges& changes, const OperationWindow& window) {
    auto& backend = *impl_;
    if (changes.empty()) { return window.live(); }
    const bool verified = backend.active_firewall ? backend.active_firewall->verify(window) : backend.verify_ports(changes, window);
    if (verified && backend.hooks.after_verify) { backend.hooks.after_verify(window); }
    return verified && window.live();
}

std::optional<NetworkChanges> LinuxNetworkBackend::assemble(const NetworkPlan& plan, NetworkChanges&& ports,
                                                          const OperationWindow& window) {
    auto& backend = *impl_;
    if (!backend.firewall) { return std::move(ports); }
    auto change = std::make_unique<Impl::FirewallChange>(backend, plan, std::move(ports));
    if (!change->preflight(window)) { return backend.reject("firewall_preflight"); }
    NetworkChanges transaction;
    transaction.push_back(std::move(change));
    return transaction;
}

std::optional<NetworkChanges> LinuxNetworkBackend::prepare(const NetworkPlan& plan, const OperationWindow& window) {
    auto& backend = *impl_;
    if (!valid_namespace(backend.scope)) { return backend.reject("netns_scope"); }
    const auto live = [&] { return window.live(); };
    const auto& physical = backend.scope.physical;
    if (physical && !physical->admits(plan)) { return backend.reject("physical_wan_roles"); }
    if (backend.dhcp) {
        if (backend.maintenance_deadline() != Clock::time_point::max()) {
            // A committed lease remains the local executor's responsibility
            // even if the newly admitted Manager work is cancelled.
            backend.maintain({{}, Clock::now() + 1s, nullptr, {}});
        }
        if (!live() || backend.pending_cleanup || backend.unverified_resolver ||
            backend.get_resolver() != backend.owned_resolver) {
            return backend.reject("foreign_resolver_or_unhealthy");
        }
    }
    const bool direct = backend.scope.link_mode == LabLinkMode::qemu_virtio;
    const bool needs_peer = !direct && !physical;
    const auto remote = backend.dhcp && needs_peer ? backend.netlink.peer_namespace(backend.upstream, live) : std::nullopt;
    if (backend.dhcp && needs_peer && !remote) { return backend.reject("dhcp_peer_namespace"); }
    const auto snapshot = backend.capture(live);
    if (!snapshot) { return backend.reject("kernel_snapshot"); }
    if (direct && (plan.empty() || plan.size() > 2 || snapshot->links.size() != plan.size() + 1 ||
        std::count_if(snapshot->links.begin(), snapshot->links.end(), [](const auto& link) {
            return link.identity.name == "lo" && !link.identity.ethernet;
        }) != 1)) { return backend.reject("virtio_lab_topology"); }
    if (!backend.defaults_owned(*snapshot)) { return backend.reject("foreign_default_route"); }

    struct Prepared {
        const std::string& id;
        Owned baseline;
        State goal;
        bool acquire, manage_dns, wan;
        ResolverState dns;
    };
    std::vector<Prepared> prepared;
    std::vector<ln::Ipv4Prefix> static_addresses;
    prepared.reserve(plan.size());
    for (const auto& entry : plan) {
        if (!window.live()) { return {}; }
        const auto selector_kind = direct ? domain::SelectorKind::mac_address : domain::SelectorKind::interface_name;
        if (!physical && entry.binding.selector_kind != selector_kind) {
            return backend.reject("unsupported_selector");
        }
        auto policy = entry.desired;
        const auto* ipv4 = std::get_if<mc::StaticIpv4>(&policy.ipv4);
        const bool wan = policy.role == mc::EthernetRole::wan;
        const bool acquire = std::holds_alternative<mc::Dhcp>(policy.ipv4);
        ResolverState dns;
        if (backend.dhcp && ipv4 && ipv4->dns) {
            if (!wan && !ipv4->dns->empty()) { return backend.reject("unsupported_lan_dns"); }
            std::vector<ln::Ipv4> servers;
            for (const auto& text : *ipv4->dns) {
                const auto address = dh::ip(text);
                if (!address) { return backend.reject("unsupported_dns"); }
                servers.push_back(*address);
            }
            if (!servers.empty()) { dns.bytes = resolver_contents(servers); }
            std::get<mc::StaticIpv4>(policy.ipv4).dns.reset();
        }
        const auto goal = acquire && backend.dhcp && wan ? std::optional{State{true, {}, {}, {}}} : desired_state(policy);
        if (!goal) { return backend.reject("unsupported_ipv4_policy"); }
        std::optional<Binding> binding;
        if (physical) {
            if (const auto* link = physical->resolve(*snapshot, entry.binding)) { binding = Binding{link->identity, {}}; }
        } else if (direct) {
            binding = resolve_virtio(*snapshot, entry.binding.selector, backend.scope.tag);
        } else {
            binding = resolve(*snapshot, entry.binding.selector, backend.scope.tag, remote,
                              backend.dhcp ? backend.dhcp->upstream_link_index : 0);
        }
        if (!binding || (acquire && needs_peer && !binding->link.peer_namespace) ||
            (binding->link.peer_namespace && policy.role == mc::EthernetRole::lan)) {
            return backend.reject("missing_or_unowned_link");
        }
        if (std::any_of(prepared.begin(), prepared.end(), [&](const auto& port) {
            return port.id == entry.binding.id || port.baseline.binding.link == binding->link ||
                port.baseline.binding.link == binding->peer;
        })) { return backend.reject("duplicate_link"); }

        const auto owned = backend.ownership.find(entry.binding.id);
        Owned before{*binding, State{find_link(*snapshot, binding->link.index)->up, {}, {}}};
        before.initial_up = before.state.up;
        const bool previous_wan = owned != backend.ownership.end() && &owned->second == backend.committed_wan;
        if (backend.dhcp && wan && backend.committed_wan && !previous_wan) {
            return backend.reject("active_wan_move");
        }
        if (owned != backend.ownership.end()) {
            if (owned->second.binding != *binding) { return backend.reject("link_identity_changed"); }
            before = owned->second;
        }
        if (!matches(*snapshot, *binding, before.state)) { return backend.reject("foreign_port_state"); }
        if (goal->address && std::any_of(snapshot->routes.begin(), snapshot->routes.end(), [&](const auto& route) {
            return route.index != binding->link.index && overlaps_route(route, *goal->address);
        })) { return backend.reject("foreign_subnet_route"); }
        if (goal->gateway && std::any_of(snapshot->routes.begin(), snapshot->routes.end(), [&](const auto& route) {
            return is_default(route) && route.index != binding->link.index;
        })) { return backend.reject("default_route_on_other_port"); }
        if (goal->address) { static_addresses.push_back(*goal->address); }
        prepared.push_back({entry.binding.id, std::move(before), *goal, acquire,
                            backend.dhcp.has_value() && (wan || previous_wan), wan, std::move(dns)});
    }
    backend.planned_static = std::move(static_addresses);
    NetworkChanges changes;
    changes.reserve(prepared.size());
    for (auto& port : prepared) {
        auto it = backend.ownership.try_emplace(port.id, std::move(port.baseline)).first;
        changes.push_back(std::make_unique<Impl::Change>(backend, it->second, port.goal, port.acquire,
                                                        port.manage_dns, port.wan, std::move(port.dns)));
    }
    return changes;
}

}  // namespace sbk::edge::net_agent
