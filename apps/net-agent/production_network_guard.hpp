#pragma once

#include "nft_process.hpp"
#include "production_ethernet.hpp"

#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/platform/linux/netlink_ipv4.hpp>
#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
#include <sbk_edge/net_agent/linux_network_backend.hpp>
#include "nftables_lab.hpp"
#endif

#include <arpa/inet.h>
#include <linux/rtnetlink.h>
#include <netinet/ether.h>
#include <nlohmann/json.hpp>
#include <sys/stat.h>

namespace sbk::edge::net_agent::production {
namespace ln = platform::linux_net;
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;
using Json = nlohmann::json;

class BootGuard {
public:
    explicit BootGuard(int fd) {
        const nft::Fd descriptor(fd);
        constexpr unsigned seals = F_SEAL_SEAL | F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK;
        const int actual_seals = ::fcntl(fd, F_GET_SEALS);
        struct stat info{};
        if (fd <= STDERR_FILENO || actual_seals < 0 || (static_cast<unsigned>(actual_seals) & seals) != seals ||
            ::fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 || info.st_size <= 0 ||
            info.st_size > 288 * 1024) { throw std::runtime_error("WAN guard descriptor"); }
        std::string raw(static_cast<std::size_t>(info.st_size), '\0');
        if (::pread(fd, raw.data(), raw.size(), 0) != info.st_size) { throw std::runtime_error("WAN guard read"); }
        const auto document = Json::parse(raw);
        const auto& scope = document.at("namespace");
        target_ = ln::NamespaceId{scope.at("device").get<std::uint64_t>(), scope.at("inode").get<std::uint64_t>()};
        before_ = document.at("before");
        after_ = document.at("after");
        transaction_ = document.at("takeover").get<std::string>();
        auto profile = config::HardwareConfigLoader{}.load_profile_text(document.at("hardware").get_ref<const std::string&>());
        const bool has_backend = document.contains("backend");
        const bool has_ports = document.contains("physical_ports");
        const bool has_roles = has_backend && document.at("backend").contains("physical_roles");
        if (!permitted() || !profile.valid() || scope.size() != 2 ||
            document.size() != 5 + document.count("backend") + document.count("physical_ports") ||
            (has_backend && has_roles != has_ports) ||
            !before_.is_array() || !after_.is_array() || before_.size() != 6 || after_.size() != before_.size() ||
            transaction_.empty() || transaction_.size() > 4096) { throw std::runtime_error("WAN guard scope"); }
        profile_ = std::move(profile.profile);
        if (has_ports) {
            const auto roles = has_roles ? document.at("backend").at("physical_roles") : Json{};
            physical_ = std::make_shared<const PhysicalEthernet>(document.at("physical_ports"),
                profile_->inventory().ethernet_ports, roles);
            if (has_roles && !physical_->writable()) { throw std::runtime_error("physical Ethernet roles"); }
        }
        if (has_backend) {
#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
            managed_ = document.at("backend");
#else
            throw std::runtime_error("managed WAN backend unavailable in build");
#endif
        }
    }

    bool take_over(const OperationWindow& window) {
        if (!permitted()) { return false; }
        const auto initial = model(window);
        if (physical_ && physical_->writable()) {
            const auto snapshot = ln::NetlinkIpv4(target_).read([&] { return window.live(); });
            if (!snapshot || !physical_->ready(*snapshot)) { return false; }
        }
        if (initial == after_) { return true; }
        return initial == before_ && permitted() && nft_.run(true, transaction_, window, 8192) && verified(window);
    }

    bool verified(const OperationWindow& window) { return permitted() && model(window) == after_ && permitted(); }

    [[nodiscard]] std::optional<bool> physical_ethernet(const OperationWindow& window) const {
        if (!physical_) { return std::nullopt; }
        const auto live = [&] { return window.live(); };
        if (!permitted()) { return false; }
        const auto snapshot = ln::NetlinkIpv4(target_).read(live);
        return snapshot && physical_->verified(*snapshot) && live() && permitted();
    }

#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
    bool managed() const noexcept { return !managed_.is_null(); }
    const domain::HardwareProfile& profile() const noexcept { return *profile_; }

    std::unique_ptr<LinuxNetworkBackend> open_backend(const std::function<void(std::string_view)>& fault) {
        auto settings = std::exchange(managed_, nullptr);
        const auto& vpn = settings.at("vici");
        const bool direct = physical_ && physical_->writable();
        const nft::Fd init(settings.at("init_fd").get<int>());
        const nft::Fd upstream(direct ? -1 : settings.at("upstream_fd").get<int>());
        const nft::Fd daemon(settings.at("daemon_fd").get<int>());
        const ln::NamespaceId initial{settings.at("init_device").get<std::uint64_t>(), settings.at("init_inode").get<std::uint64_t>()};
        if ((direct && (settings.contains("upstream_fd") || settings.contains("upstream_pid") || settings.contains("upstream_index"))) ||
            init.get() <= STDERR_FILENO || (!direct && upstream.get() <= STDERR_FILENO) || daemon.get() <= STDERR_FILENO ||
            init.get() == upstream.get() || init.get() == daemon.get() || upstream.get() == daemon.get() ||
            !ln::pin_lab_init_namespace(init.get(), initial) || vpn.at("pid").get<int>() <= 1) {
            throw std::runtime_error("managed WAN descriptors");
        }
        DhcpLabConfig dhcp{upstream.get(), direct ? 0 : settings.at("upstream_index").get<int>(),
            settings.at("dhcp_client").get<std::string>(), settings.at("dhcp_hook").get<std::string>(),
            settings.at("resolver_directory").get<std::string>()};
        IpsecLabConfig ipsec;
        ipsec.socket = vpn.at("socket").get<std::string>();
        ipsec.nft = "/usr/sbin/nft";
        ipsec.credential_ref = vpn.at("credential_ref").get<std::string>();
        ipsec.trust_ref = vpn.at("trust_ref").get<std::string>();
        ipsec.certificate = vpn.at("certificate").get<std::string>();
        ipsec.authority = vpn.at("authority").get<std::string>();
        ipsec.interface_id = vpn.at("interface_id").get<std::uint32_t>();
        ipsec.fault = fault;
        ipsec.managed_daemon_pid = vpn.at("pid").get<int>();
        ipsec.managed_daemon_pidfd = daemon.get();
        ipsec.verify_boot_guard = [this](Json rows) {
            if (released_) { return rows.empty(); }
            order(rows);
            return rows == after_;
        };
        ipsec.hand_over_boot_guard = [this](const OperationWindow& window) {
            if (!released_) {
                if (physical_) {
                    const auto snapshot = ln::NetlinkIpv4(target_).read([&] { return window.live(); });
                    if (!snapshot || !physical_->ready(*snapshot)) { return false; }
                }
                released_ = verified(window) && nft_.run(true, "delete table inet sbk_wan_boot_guard\n", window, 8192).has_value();
            }
            return released_ && window.live();
        };
        LinuxLabHooks hooks;
        hooks.preflight_rejected = fault;
        return std::make_unique<LinuxNetworkBackend>(LabNamespace{target_, initial, settings.at("tag").get<std::string>(),
            LabLinkMode::veth, physical_},
            std::move(hooks), std::move(dhcp), std::nullopt, std::move(ipsec));
    }
#endif

    struct Ipv4Readback {
        bool lan{}, static_wan{};
        bool operator==(const Ipv4Readback&) const = default;
    };

    Ipv4Readback ipv4(const mc::Projection& projection, const OperationWindow& window) const {
        // GetDesired has the same Ethernet projection as a delivery but does
        // not grant a participant session, apply authority, or a receipt.
        auto ethernet = projection;
        if (const auto* v2 = std::get_if<mc::NetworkV2>(&projection.payload)) {
            const auto digest = mc::projection_digest(projection);
            if (!digest.successful() || *digest.value != projection.digest) { return {}; }
            ethernet.payload = v2->ethernet;
            const auto projected = mc::projection_digest(ethernet);
            if (!projected.successful()) { return {}; }
            ethernet.digest = *projected.value;
        }
        const auto plan = build_network_plan(*profile_, ethernet);
        if (!plan || !permitted()) { return {}; }
        const ln::NetlinkIpv4 netlink(target_);
        const auto live = [&] { return window.live(); };
        const auto snapshot = netlink.read(live);
        if (!snapshot || (physical_ && !physical_->verified(*snapshot)) ||
            !netlink.uses_default_ipv4_rules(live) || !live()) { return {}; }
        Ipv4Readback result;
        for (const auto& port : *plan) {
            const auto* desired = std::get_if<mc::StaticIpv4>(&port.desired.ipv4);
            if (!desired) { continue; } // DHCP requires proof of a live owned lease.
            const auto* link = exact_ethernet_link(*snapshot, port.binding);
            if (!link || !link->up || !matches_ipv4(*snapshot, link->identity.index, *desired)) { continue; }
            if (port.desired.role == mc::EthernetRole::lan) { result.lan = true; }
            if (port.desired.role == mc::EthernetRole::wan) { result.static_wan = true; }
        }
        return live() && permitted() ? result : Ipv4Readback{};
    }

private:
    bool permitted() const { return ln::current_namespace() == target_ && ln::has_net_admin(); }

    Json model(const OperationWindow& window) {
        const auto output = nft_.run(false, {}, window, 8192);
        if (!output) { return {}; }
        const auto document = Json::parse(*output, nullptr, false);
        if (!document.is_object() || !document.contains("nftables")) { return {}; }
        const auto& rows = document.at("nftables");
        if (!rows.is_array() || rows.size() != before_.size() + 1 || !rows.front().contains("metainfo")) { return {}; }
        Json clean = Json::array();
        for (auto it = std::next(rows.begin()); it != rows.end(); ++it) {
            auto row = *it;
            if (!row.is_object() || row.size() != 1 || !row.begin().value().is_object()) { return {}; }
            row.begin().value().erase("handle");
            clean.push_back(std::move(row));
        }
        order(clean);
        return clean;
    }

    static void order(Json& rows) {
        const auto key = [](const Json& row) {
            const auto member = row.begin();
            const int rank = member.key() == "table" ? 0 : member.key() == "chain" ? 1 : member.key() == "rule" ? 2 : 3;
            return std::pair{rank, member->value(rank == 2 ? "chain" : "name", std::string{})};
        };
        std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
    }

    static bool matches_ipv4(const ln::NetworkState& state, int index, const mc::StaticIpv4& desired) {
        ln::Ipv4 address{};
        if (desired.prefix > 32 || ::inet_pton(AF_INET, desired.address.c_str(), address.data()) != 1) { return false; }
        const auto present = [index](const auto& candidate) { return candidate.index == index; };
        const auto row = std::ranges::find_if(state.addresses, present);
        if (row == state.addresses.end() || std::ranges::count_if(state.addresses, present) != 1 ||
            row->lifetime || !row->ipv4 || row->ipv4->address != address || row->ipv4->length != desired.prefix) { return false; }
        if (!desired.gateway) {
            return std::ranges::none_of(state.routes, [index](const auto& route) {
                return route.family == AF_INET && route.table == RT_TABLE_MAIN && !route.prefix && route.index == index;
            });
        }
        ln::Ipv4 gateway{};
        if (::inet_pton(AF_INET, desired.gateway->c_str(), gateway.data()) != 1) { return false; }
        const auto primary_default = [](const auto& route) {
            return route.family == AF_INET && route.table == RT_TABLE_MAIN && !route.prefix;
        };
        const auto route = std::ranges::find_if(state.routes, primary_default);
        return route != state.routes.end() && std::ranges::count_if(state.routes, primary_default) == 1 &&
            route->index == index && route->type == RTN_UNICAST && route->scope == RT_SCOPE_UNIVERSE &&
            route->protocol == RTPROT_STATIC && !route->destination && !route->source &&
            route->gateway == gateway && !route->other_attributes && !route->indirect;
    }

    ln::NamespaceId target_;
    Json before_, after_;
    std::string transaction_;
    std::shared_ptr<const domain::HardwareProfile> profile_;
    std::shared_ptr<const PhysicalEthernet> physical_;
    nft::NftProcess nft_{"/usr/sbin/nft", {}, 750ms, "sbk_wan_boot_guard"};
#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
    Json managed_;
    bool released_{};
#endif
};
}  // namespace sbk::edge::net_agent::production
