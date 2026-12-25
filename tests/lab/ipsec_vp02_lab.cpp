#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/net_agent/ipsec_lifecycle.hpp>
#include <sbk_edge/net_agent/linux_network_backend.hpp>
#include <sbk_edge/net_agent/network_participant.hpp>

#include "nftables_lab.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace sbk::edge;
namespace na = net_agent;
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;
constexpr config::Ipv4Cidr lab_protected{0xcb007180U, 25};

mc::Delivery make_delivery(const domain::HardwareProfile& profile, const mc::ParticipantSession& session, bool enabled) {
    ipc::ProfileHash hash{};
    for (std::size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<std::uint8_t>(std::stoul(profile.sha256().substr(i * 2, 2), nullptr, 16));
    }
    mc::Network network{{{"eth_wan", mc::EthernetRole::wan, mc::StaticIpv4{"192.0.2.2", 24, "192.0.2.1", {}}},
                         {"eth_lan", mc::EthernetRole::lan, mc::StaticIpv4{"198.51.100.2", 24, {}, {}}}}};
    config::NetworkPolicyV2 policy;
    policy.protected_destinations = {lab_protected};
    if (enabled) {
        policy.vpn_acl = {{config::VpnDirection::gateway_output, {0xc6336402U, 32}, {0xcb007191U, 32},
                           config::NetworkProtocol::icmp_echo, {}}};
    }
    policy.ipsec = config::IpsecConfig{enabled, "site_to_hub", "eth_wan", "eth_lan", "192.0.2.1",
        "gateway.vp01.test", "hub.vp01.test", "lab_gateway", "lab_ca"};
    mc::Projection projection{hash, {}, mc::NetworkV2{std::move(network), std::move(policy)}};
    projection.digest = mc::projection_digest(projection).value.value();
    mc::Version version{{1}, "vp02-lab", {2}, enabled ? 1U : 2U, {3}};
    ipc::Uuid apply{4, static_cast<std::uint8_t>(version.revision)};
    const auto deadline = std::chrono::duration_cast<std::chrono::nanoseconds>((na::Clock::now() + 8s).time_since_epoch()).count();
    return {{session, apply, version, projection.digest, deadline}, std::move(projection)};
}

ipc::Result<mc::Message> reply(mc::Payload payload) { return {mc::Message{{}, std::move(payload)}, {}}; }

int check_gate_horizon(char** argv) {
    const auto ns = platform::linux_net::current_namespace();
    const auto phase = std::string_view(argv[5]);
    if (!ns || (phase != "slow-write" && phase != "slow-ack")) { return 2; }
    na::NftablesLab firewall({*ns, {std::stoull(argv[2]), std::stoull(argv[3])}, "vp02-gate-test"}, argv[4], {}, "sbk-vp02-vpn");
    na::CompiledFirewallPolicy policy;
    policy.zones.push_back({"probe", "lo", 1, na::FirewallZone::lan});
    policy.local.push_back({1, na::FirewallDirection::input, {{0x7f000001U, 32}, na::FirewallProtocol::tcp, 18443}});
    const na::OperationWindow window{{}, na::Clock::now() + 5s, nullptr, {}};
    if (!firewall.preflight(window) || !firewall.stage(policy, window)) { return 1; }
    const auto boot = na::dhcp_lab::now();
    if (!boot || firewall.refresh(*boot + 1700ms, window) != na::FirewallCheck::unavailable) { return 1; }
    if (phase == "slow-ack") {
        // The helper committed before being stopped, and this fixture rejects
        // the immediate flush. Observe kernel expiry without a cleanup write.
        if (firewall.verify(window, false)) { return 1; }
        const auto remaining = *boot + 1700ms - na::dhcp_lab::now().value();
        if (remaining > 0ns) { std::this_thread::sleep_for(remaining); }
    }
    if (!firewall.verify(window, false)) { return 1; }
    std::cout << "VP02 gate horizon verified " << phase << std::endl;
    return 0;
}

int run_ipc(const domain::HardwareProfile& hw, na::LinuxNetworkBackend& backend, const std::filesystem::path& commands,
            const std::filesystem::path& ipc_directory, const std::filesystem::path& keys) {
    mc::ClientOptions options{ipc_directory, keys / "network.secret", keys / "network.public", keys / "server.public",
        {}, {std::string(mc::apply_network_v2)}, true};
    options.offer_network_observation = true;
    options.offer_network_policy_proof = true;
    mc::Client client(std::move(options));
    std::stop_source stop;
    bool requested{};
    const bool trace_ipc = std::filesystem::exists(commands / "trace-ipc");
    const auto started = na::Clock::now();
    const auto elapsed_ms = [&] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(na::Clock::now() - started).count();
    };
    std::jthread watchdog([&](std::stop_token shutdown) {
        const auto deadline = na::Clock::now() + 120s;
        while (!shutdown.stop_requested() && na::Clock::now() < deadline) {
            std::error_code error;
            if (std::filesystem::exists(commands / "stop", error)) { requested = true; break; }
            std::this_thread::sleep_for(25ms);
        }
        stop.request_stop();
    });
    na::run_network_participant(hw, backend, [&](mc::Payload item, na::Clock::time_point deadline, bool liveness) {
        const auto* receipt = std::get_if<mc::SubmitReceipt>(&item);
        if (receipt && receipt->outcome == mc::Outcome::applied && std::filesystem::exists(commands / "hold-applied")) {
            std::cout << "VP02 held applied receipt " << receipt->key.version.revision << std::endl;
            while (!stop.stop_requested() && na::Clock::now() < deadline) { std::this_thread::sleep_for(10ms); }
            return ipc::Result<mc::Message>{{}, ipc::CodecError::deadline_expired};
        }
        const auto applied_revision = receipt && receipt->outcome == mc::Outcome::applied ? receipt->key.version.revision : 0;
        const auto sequence = receipt ? receipt->sequence : 0;
        const auto operation = receipt ? "receipt" : std::holds_alternative<mc::GetApply>(item) ? "poll" :
            std::holds_alternative<mc::OpenParticipant>(item) ? "open" : "close";
        const auto before = elapsed_ms();
        auto response = client.call(std::move(item), deadline, liveness);
        const auto* error = response.value ? std::get_if<mc::Error>(&response.value->payload) : nullptr;
        if (trace_ipc && (sequence || !response.successful() || error)) {
            const auto after = elapsed_ms();
            std::cout << "VP02 IPC trace ms=" << after << " op=" << operation
                      << " sequence=" << sequence << " elapsed_ms=" << after - before
                      << " codec=" << (response.error ? static_cast<int>(*response.error) : -1)
                      << " error=" << (error ? static_cast<int>(error->code) : -1)
                      << " reason=" << (error ? static_cast<int>(error->reason) : -1) << std::endl;
        }
        if (applied_revision && response.successful() && std::holds_alternative<mc::ReceiptAck>(response.value->payload) &&
            std::filesystem::exists(commands / "discard-applied-ack")) {
            std::cout << "VP02 discarded applied ACK " << applied_revision << std::endl;
            return ipc::Result<mc::Message>{{}, ipc::CodecError::deadline_expired};
        }
        return response;
    }, stop.get_token(), [&](const auto& event) {
        if (trace_ipc && (event.kind == na::ParticipantEventKind::accepted || event.kind == na::ParticipantEventKind::fenced)) {
            std::cout << "VP02 IPC trace ms=" << elapsed_ms() << " event="
                      << (event.kind == na::ParticipantEventKind::accepted ? "accepted" : "fenced")
                      << " active=" << event.key.has_value() << " restore=" << static_cast<int>(event.restore) << std::endl;
        }
        if (event.kind == na::ParticipantEventKind::registered) { std::cout << "VP02 IPC registered" << std::endl; }
        if (event.kind == na::ParticipantEventKind::fenced) {
            std::cout << "VP02 IPC fenced" << std::endl;
            if (event.key && event.restore == na::RestoreStatus::contained) {
                std::cout << "VP02 contained revision " << event.key->version.revision << std::endl;
            }
        }
        if (event.kind == na::ParticipantEventKind::applied) {
            std::cout << "VP02 revision applied " << event.key->version.revision << std::endl;
        }
        if (event.kind == na::ParticipantEventKind::failed) {
            std::cout << "VP02 revision failed " << event.key->version.revision << std::endl;
        }
    });
    watchdog.request_stop();
    watchdog.join();
    client.stop();
    if (!requested) { return 1; }
    std::cout << "VP02 clean shutdown kept guard" << std::endl;
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 6 && std::string_view(argv[1]) == "gate-horizon") {
        try { return check_gate_horizon(argv); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 6 && std::string_view(argv[1]) == "contain-crashed-owner") {
        try {
            const auto target = platform::linux_net::current_namespace();
            if (!target) { return 1; }
            na::NftablesLab firewall({*target, {std::stoull(argv[2]), std::stoull(argv[3])}, argv[4]},
                                     argv[5], {}, "sbk-vp02-vpn");
            return firewall.contain_crashed_owner({{}, na::Clock::now() + 3s, nullptr, {}}) ? 0 : 1;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc != 15 && argc != 17) { return 2; }
    const int peer = ::open(argv[7], O_RDONLY | O_CLOEXEC);
    if (peer < 0) { return 2; }
    struct Close { int fd; ~Close() { ::close(fd); } } close{peer};
    try {
        const auto hw = config::HardwareConfigLoader{}.load_profile_file(argv[1]);
        const auto target = platform::linux_net::current_namespace();
        if (!hw.valid() || hw.profile->inventory().environment != domain::Environment::lab || !target) {
            throw std::runtime_error("ipsec_test_profile");
        }
        const std::filesystem::path commands(argv[14]);
        na::LinuxLabHooks hooks{};
        hooks.preflight_rejected = [](auto error) { std::cerr << "VP02 preflight " << error << '\n'; };
        hooks.lease_event = [](auto event, auto, int pid) {
            std::cout << "VP02 DHCP " << event << ' ' << pid << std::endl;
        };
        na::LinuxNetworkBackend backend({*target, {std::stoull(argv[2]), std::stoull(argv[3])}, argv[4]},
            std::move(hooks),
            na::DhcpLabConfig{peer, std::stoi(argv[8]), argv[9], argv[10], argv[11]}, {},
            na::IpsecLabConfig{argv[5], argv[6], {}, "lab_gateway", "lab_ca", argv[12], argv[13], 42,
                [](auto error) { std::cerr << "VP02 backend " << error << '\n'; },
                [&commands](na::IpsecLabCheck check) {
                    if (check == na::IpsecLabCheck::vici_connection) {
                        return !std::filesystem::exists(commands / "vici-socket-disconnected");
                    }
                    const auto unavailable = commands / "vici-readback-unavailable";
                    if (check == na::IpsecLabCheck::vici_readback) { return !std::filesystem::exists(unavailable); }
                    const auto fail_install = commands / (check == na::IpsecLabCheck::vpn_rules_replaced ?
                        "fail-vpn-after-replace" : "fail-vpn-after-activate");
                    if (!std::filesystem::exists(fail_install)) { return true; }
                    std::filesystem::rename(fail_install, unavailable);
                    return false;
                }});
        auto* ipsec = backend.ipsec_lifecycle();
        if (!ipsec) { throw std::runtime_error("ipsec_test_backend"); }
        if (argc == 17) {
            if (std::filesystem::exists(commands / "stage-boot-guard")) {
                na::NetworkV2Plan boot;
                boot.policy.protected_destinations = {lab_protected};
                if (!ipsec->begin(boot)->close({{}, na::Clock::now() + 3s, nullptr, {}})) {
                    throw std::runtime_error("ipsec_test_boot_guard");
                }
                std::cout << "VP02 boot guard verified" << std::endl;
            }
            return run_ipc(*hw.profile, backend, commands, argv[15], argv[16]);
        }
        std::stop_source stop;
        const mc::ParticipantSession session{{1}, {2}};
        auto delivery = make_delivery(*hw.profile, session, true);
        bool applied{}, disabled{};
        std::jthread watchdog([&](std::stop_token shutdown) {
            const auto deadline = na::Clock::now() + 30s;
            while (!shutdown.stop_requested() && na::Clock::now() < deadline) { std::this_thread::sleep_for(10ms); }
            if (!shutdown.stop_requested()) { stop.request_stop(); }
        });
        na::run_network_participant(*hw.profile, backend, [&](mc::Payload item, na::Clock::time_point, bool) {
            if (std::holds_alternative<mc::OpenParticipant>(item)) { return reply(session); }
            if (std::holds_alternative<mc::GetApply>(item)) {
                if (applied && !disabled && std::filesystem::exists(commands / "disable")) {
                    delivery = make_delivery(*hw.profile, session, false);
                    applied = false;
                    disabled = true;
                }
                if (std::filesystem::exists(commands / "stop")) { stop.request_stop(); }
                const mc::OwnerStatus owner{session.owner, 1, mc::Lifecycle::running, mc::Readiness::ready,
                    delivery.key.version, applied ? mc::ApplyPhase::applied : mc::ApplyPhase::applying, mc::ResetPhase::idle};
                return reply(mc::ApplyDelivery{owner, applied ? std::nullopt : std::optional{delivery}});
            }
            if (const auto* receipt = std::get_if<mc::SubmitReceipt>(&item)) {
                if (receipt->outcome == mc::Outcome::failed) { throw std::runtime_error("ipsec_apply_failed"); }
                applied = receipt->outcome == mc::Outcome::applied;
                return reply(mc::ReceiptAck{*receipt});
            }
            return reply(mc::CloseAck{session});
        }, stop.get_token(), [&](const auto& event) {
            if (event.kind == na::ParticipantEventKind::applied) {
                std::cout << "VP02 revision applied " << event.key->version.revision << std::endl;
            } else if (event.kind == na::ParticipantEventKind::fenced && !stop.stop_requested()) {
                stop.request_stop();
                std::cerr << "VP02 fenced before receipt\n";
            }
        });
        if (!applied || !disabled || !std::filesystem::exists(commands / "stop")) { return 1; }
        std::cout << "VP02 clean shutdown kept guard\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VP02 lab failure " << error.what() << '\n';
        return 1;
    }
}
