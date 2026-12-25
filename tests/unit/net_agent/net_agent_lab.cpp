#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/net_agent/linux_network_backend.hpp>
#include <sbk_edge/net_agent/network_participant.hpp>
#include "network_backend_fixture.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <syncstream>
#include <sys/stat.h>

namespace {
using namespace sbk::edge;
using namespace net_agent_test;
namespace mc = ipc::manager_config;
using Json = nlohmann::json;

void emit(const Json& value) {
    std::osyncstream line(std::cout);
    line << value.dump() << std::endl;
}

std::string_view name(na::ParticipantEventKind kind) {
    switch (kind) {
    case na::ParticipantEventKind::registered: return "registered";
    case na::ParticipantEventKind::accepted: return "accepted";
    case na::ParticipantEventKind::applied: return "applied";
    case na::ParticipantEventKind::failed: return "failed";
    case na::ParticipantEventKind::fenced: return "fenced";
    }
    std::terminate();
}

std::string_view name(na::RestoreStatus result) {
    switch (result) {
    case na::RestoreStatus::not_needed: return "not_needed";
    case na::RestoreStatus::restored: return "restored";
    case na::RestoreStatus::failed: return "failed";
    case na::RestoreStatus::contained: return "contained";
    }
    std::terminate();
}

void run_dhcp_firewall_checkpoint(const domain::HardwareProfile& profile, na::LinuxNetworkBackend& backend,
                                  const std::atomic<unsigned>& writes, bool lease_loss, bool& fail_followup) {
    na::NetworkPlan plan;
    for (const auto& port : profile.inventory().ethernet_ports) {
        if (port.id == "eth_lan") {
            plan.push_back({port, {mc::EthernetRole::lan, mc::StaticIpv4{"198.51.100.2", 24, {}, {}}}});
        } else if (port.id == "eth_wan") {
            plan.push_back({port, {mc::EthernetRole::wan, mc::Dhcp{}}});
        }
    }
    if (plan.size() != 2) { throw std::runtime_error("checkpoint requires the two-port lab profile"); }
    std::ranges::sort(plan, {}, [](const auto& port) { return port.binding.id; });
    const auto window = [](auto budget) { return na::OperationWindow{{}, na::Clock::now() + budget, nullptr, {}}; };
    const auto expect = [](std::string_view expected) {
        std::string command;
        if (!std::getline(std::cin, command) || command != expected) { throw std::runtime_error("checkpoint command"); }
    };
    emit({{"event", "registered"}});
    expect("apply");
    auto first = na::apply_network(plan, backend, window(8s));
    if (first.status != na::ApplyStatus::applied) { throw std::runtime_error("initial checkpoint apply"); }
    mc::Version version;
    version.revision = 1;
    backend.commit(version);
    first.undo.clear();
    emit({{"event", "checkpoint_applied"}});

    if (lease_loss) {
        expect("reapply");
        const auto previous_writes = writes.load();
        auto reuse = na::apply_network(plan, backend, window(3s));
        if (reuse.status != na::ApplyStatus::applied || writes.load() != previous_writes ||
            !backend.may_report_applied(window(1s))) {
            throw std::runtime_error("checkpoint reapply admission");
        }
        emit({{"event", "reapply_admitted"}});
        expect("lease-exited");
        if (!backend.report_is_current()) { throw std::runtime_error("checkpoint admission expired before fault"); }
        backend.maintain(window(1s));
        if (backend.report_is_current()) { throw std::runtime_error("admission survived lease withdrawal"); }
        // The coordinator preserves an ACK already recorded by Manager.
        backend.commit(version);
        reuse.undo.clear();
        backend.maintain(window(1s));
        fail_followup = true;
        const auto followup = na::apply_network(plan, backend, window(8s));
        if (followup.status != na::ApplyStatus::write_failed || followup.restore != na::RestoreStatus::restored) {
            throw std::runtime_error("late ACK altered the rollback baseline");
        }
        emit({{"event", "late_ack_checked"}});
    }
    expect("quit");
    if (!backend.shutdown(window(backend.shutdown_budget()))) { throw std::runtime_error("network_backend_shutdown_failed"); }
}

void run(const std::filesystem::path& directory, const std::filesystem::path& keys, const domain::HardwareProfile& profile,
         na::NetworkBackend& backend, const std::atomic<unsigned>& writes, const std::function<bool()>& baseline,
         std::atomic<bool>& release, const std::atomic<unsigned>* snapshots = nullptr, bool pause_reapply = false,
         bool trace_direct_rpc = false) {
    mc::ClientOptions options{directory, keys / "network.secret", keys / "network.public", keys / "server.public",
        {}, {std::string(mc::features[3])}, backend.ipsec_lifecycle() != nullptr};
    options.offer_network_observation = backend.observes_ipv4();
    mc::Client client(std::move(options));
    std::exception_ptr failure;
    std::jthread worker([&](std::stop_token stop) {
        try {
            unsigned applied_receipts{};
            unsigned trace_lines{};
            na::run_network_participant(profile, backend,
                [&](mc::Payload request, auto deadline, bool liveness) -> ipc::Result<mc::Message> {
                    const auto* receipt = std::get_if<mc::SubmitReceipt>(&request);
                    if (pause_reapply && receipt && receipt->outcome == mc::Outcome::applied && ++applied_receipts == 2) {
                        // Keep the worker available for the lease event while delaying the coordinator receipt.
                        emit({{"event", "reapply_receipt_pending"}});
                        const auto fixture_deadline = na::Clock::now() + 1500ms;
                        while (!stop.stop_requested() && !release.load() && na::Clock::now() < fixture_deadline) {
                            std::this_thread::sleep_for(5ms);
                        }
                        return {{}, ipc::CodecError::deadline_expired};
                    }
                    if (!trace_direct_rpc || trace_lines == 16) {
                        return client.call(std::move(request), deadline, liveness);
                    }
                    const bool applied = receipt && receipt->outcome == mc::Outcome::applied;
                    const auto request_kind = request.index();
                    const auto began = na::Clock::now();
                    auto response = client.call(std::move(request), deadline, liveness);
                    const auto* rejected = response.value ? std::get_if<mc::Error>(&response.value->payload) : nullptr;
                    if (applied || !response.successful() || rejected) {
                        ++trace_lines;
                        std::cerr << Json{{"event", "direct_ipc_rpc"}, {"request_kind", request_kind}, {"applied_receipt", applied},
                            {"elapsed_ms", std::chrono::duration_cast<std::chrono::milliseconds>(na::Clock::now() - began).count()},
                            {"codec_error", response.error ? static_cast<int>(*response.error) : -1},
                            {"error", rejected ? static_cast<int>(rejected->code) : -1}}.dump() << '\n' << std::flush;
                    }
                    return response;
                }, stop, [&](const na::ParticipantEvent& event) {
                    Json message{{"event", name(event.kind)}, {"writes", writes.load()},
                                 {"restore", name(event.restore)}};
                    if (snapshots) { message["snapshots"] = snapshots->load(); }
                    if (event.key) { message["revision"] = event.key->version.revision; }
                    if (baseline && (event.kind == na::ParticipantEventKind::failed ||
                                     event.kind == na::ParticipantEventKind::fenced)) {
                        message["baseline"] = baseline();
                    }
                    emit(message);
                });
        } catch (...) {
            failure = std::current_exception();
        }
    });
    std::string command;
    while (std::getline(std::cin, command) && command != "quit") {
        if (command == "release") { release.store(true); }
    }
    worker.request_stop();
    worker.join();
    client.stop();
    if (failure) { std::rethrow_exception(failure); }
}
}  // namespace

int main(int argc, char** argv) {
    ::umask(0077);
    int init_namespace_fd = -1;
    if (argc >= 3 && std::string_view(argv[argc - 2]) == "--init-netns-fd") {
        try { init_namespace_fd = std::stoi(argv[argc - 1]); } catch (...) { return 2; }
        argc -= 2;
    }
    std::optional<na::FirewallLabConfig> firewall;
    if (argc == 14 || argc == 19) {
        if (std::string_view(argv[argc - 4]) != "--firewall") { return 2; }
        firewall = na::FirewallLabConfig{argv[argc - 3], argv[argc - 2], argv[argc - 1]};
        argc -= 4;
    }
    if (argc != 5 && argc != 10 && argc != 15) { return 2; }
    const std::string_view mode = argv[4];
    const bool direct = mode == "dhcp-virtio";
    try {
        if (init_namespace_fd >= 0 && (!direct || argc != 15 ||
            !platform::linux_net::pin_lab_init_namespace(init_namespace_fd, {std::stoull(argv[7]), std::stoull(argv[8])}))) {
            throw std::runtime_error("init_namespace_proof");
        }
        const auto capacity = direct ? config::HardwareCapacityProfile::low_memory_256_mib
                                     : config::HardwareCapacityProfile::standard;
        const auto loaded = config::HardwareConfigLoader{capacity}.load_profile_file(argv[3]);
        if (!loaded.valid() || loaded.profile->inventory().environment != domain::Environment::lab) {
            throw std::runtime_error("lab hardware profile invalid");
        }
        std::atomic<bool> release{};
        if (argc == 5 && (mode == "normal" || mode == "readback-failure" || mode == "interrupt")) {
            MemoryBackend backend(*loaded.profile);
            const auto baseline = backend.ports;
            backend.bad_readback = mode == "readback-failure";
            backend.block_second = mode == "interrupt";
            backend.on_block = [&] { emit({{"event", "partial"}, {"writes", backend.writes.load()}}); };
            run(argv[1], argv[2], *loaded.profile, backend, backend.writes, [&] { return backend.ports == baseline; }, release);
        } else if (argc == 10 && (mode == "kernel" || mode == "kernel-interrupt" ||
                                  mode == "kernel-drift" || mode == "kernel-late-fail" ||
                                  (firewall && (mode == "kernel-firewall-stage-fail" || mode == "kernel-firewall-install-fail" ||
                                                mode == "kernel-firewall-second-install-fail" ||
                                                mode == "kernel-firewall-readback-drift")))) {
            std::atomic<unsigned> writes{}, snapshots{};
            unsigned installations{};
            na::LinuxLabHooks hooks{
                [](auto reason) { emit({{"event", "preflight"}, {"reason", reason}}); },
                [&](const na::OperationWindow& window) {
                    const auto count = ++writes;
                    if (mode == "kernel-late-fail" && count == 5) { return false; }
                    if (count != 1 || (mode != "kernel-interrupt" && mode != "kernel-drift")) { return true; }
                    emit({{"event", "partial"}, {"writes", count}});
                    while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                    return false;
                }, {}, {}, [&] { ++snapshots; }};
            if (firewall) {
                hooks.after_firewall = [&](std::string_view stage, std::string_view digest, const na::OperationWindow& window) {
                    emit({{"event", "firewall_stage"}, {"stage", stage}, {"policy_sha256", digest}});
                    if (stage == "installed") { ++installations; }
                    if (stage == "installed" && mode == "kernel-firewall-readback-drift") {
                        while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                    }
                    return !(stage == "staged" && mode == "kernel-firewall-stage-fail") &&
                           !(stage == "installed" && (mode == "kernel-firewall-install-fail" ||
                             (mode == "kernel-firewall-second-install-fail" && installations == 2)));
                };
            }
            na::LinuxNetworkBackend backend({{std::stoull(argv[5]), std::stoull(argv[6])},
                {std::stoull(argv[7]), std::stoull(argv[8])}, argv[9]}, std::move(hooks), {}, std::move(firewall));
            run(argv[1], argv[2], *loaded.profile, backend, writes, {}, release, &snapshots);
        } else if (argc == 15 && (direct || mode == "dhcp" || mode == "dhcp-dns-fail" || mode == "dhcp-dns-interrupt" ||
                                 mode == "dhcp-dns-pause-second" || mode == "dhcp-dns-fail-second" ||
                                 mode == "dhcp-wan-ack-fail" ||
                                 mode == "dhcp-no-reap" || mode == "dhcp-cleanup-retry" ||
                                 mode == "dhcp-loss-before-receipt" ||
                                 (firewall && (mode == "dhcp-renew-during-reapply" || mode == "dhcp-admission-loss" ||
                                               mode == "dhcp-shutdown-read-retry")))) {
            std::atomic<unsigned> writes{};
            unsigned dns_writes{};
            bool cleanup_blocked{};
            bool fail_followup{};
            const auto link_mode = direct ? na::LabLinkMode::qemu_virtio : na::LabLinkMode::veth;
            na::LinuxNetworkBackend backend({{std::stoull(argv[5]), std::stoull(argv[6])},
                {std::stoull(argv[7]), std::stoull(argv[8])}, argv[9], link_mode}, {
                [](auto reason) { emit({{"event", "preflight"}, {"reason", reason}}); },
                [&](const na::OperationWindow& window) {
                    const auto count = ++writes;
                    if (fail_followup) { return false; }
                    if (mode != "dhcp-wan-ack-fail" || count != 6) { return true; }
                    emit({{"event", "wan_mutated"}});
                    while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                    return false;
                },
                [](auto event, auto revision, auto pid) { emit({{"event", event}, {"revision", revision}, {"pid", pid}}); },
                [&](const na::OperationWindow& window) {
                    ++dns_writes;
                    if ((mode == "dhcp-dns-fail" || mode == "dhcp-dns-interrupt") && dns_writes == 1) {
                        emit({{"event", "dns_written"}});
                        if (mode == "dhcp-dns-interrupt") {
                            while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                        }
                        return false;
                    }
                    if ((mode == "dhcp-dns-pause-second" || mode == "dhcp-dns-fail-second") && dns_writes == 2) {
                        emit({{"event", "dns_written"}});
                        while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                        return mode == "dhcp-dns-pause-second";
                    }
                    return true;
                }, {}, [&] { return mode != "dhcp-no-reap"; },
                [&] { return mode != "dhcp-cleanup-retry" || std::exchange(cleanup_blocked, true); },
                [&](const na::OperationWindow& window) {
                    if (mode != "dhcp-loss-before-receipt") { return; }
                    emit({{"event", "verified"}});
                    while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                }},
                na::DhcpLabConfig{std::stoi(argv[10]), std::stoi(argv[11]), argv[12], argv[13], argv[14]}, std::move(firewall));
            if (mode == "dhcp-admission-loss" || mode == "dhcp-shutdown-read-retry") {
                run_dhcp_firewall_checkpoint(*loaded.profile, backend, writes, mode == "dhcp-admission-loss", fail_followup);
            } else {
                run(argv[1], argv[2], *loaded.profile, backend, writes, {}, release, nullptr,
                    mode == "dhcp-renew-during-reapply", direct);
            }
        } else { return 2; }
        return 0;
    } catch (const std::exception& error) {
        emit({{"event", "lab_failure"}, {"reason", error.what()}});
        return 3;
    }
}
