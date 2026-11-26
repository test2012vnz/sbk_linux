#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/net_agent/linux_network_backend.hpp>
#include <sbk_edge/net_agent/network_participant.hpp>
#include "network_backend_fixture.hpp"

#include <nlohmann/json.hpp>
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
    }
    std::terminate();
}

void run(const std::filesystem::path& directory, const std::filesystem::path& keys, const domain::HardwareProfile& profile,
         na::NetworkBackend& backend, const std::atomic<unsigned>& writes, const std::function<bool()>& baseline,
         std::atomic<bool>& release, const std::atomic<unsigned>* snapshots = nullptr) {
    mc::Client client({directory, keys / "network.secret", keys / "network.public", keys / "server.public",
                       {}, {std::string(mc::features[3])}});
    std::exception_ptr failure;
    std::jthread worker([&](std::stop_token stop) {
        try {
            na::run_network_participant(profile, backend,
                [&](mc::Payload request, auto deadline, bool liveness) {
                    return client.call(std::move(request), deadline, liveness);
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
    if (argc != 5 && argc != 10 && argc != 15) { return 2; }
    const std::string_view mode = argv[4];
    try {
        const auto loaded = config::HardwareConfigLoader{}.load_profile_file(argv[3]);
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
                                  mode == "kernel-drift" || mode == "kernel-late-fail")) {
            std::atomic<unsigned> writes{}, snapshots{};
            na::LinuxNetworkBackend backend({{std::stoull(argv[5]), std::stoull(argv[6])},
                {std::stoull(argv[7]), std::stoull(argv[8])}, argv[9]}, {
                [](auto reason) { emit({{"event", "preflight"}, {"reason", reason}}); },
                [&](const na::OperationWindow& window) {
                    const auto count = ++writes;
                    if (mode == "kernel-late-fail" && count == 5) { return false; }
                    if (count != 1 || mode == "kernel" || mode == "kernel-late-fail") { return true; }
                    emit({{"event", "partial"}, {"writes", count}});
                    while (window.live() && !release.load()) { std::this_thread::sleep_for(5ms); }
                    return false;
                }, {}, {}, [&] { ++snapshots; }});
            run(argv[1], argv[2], *loaded.profile, backend, writes, {}, release, &snapshots);
        } else if (argc == 15 && (mode == "dhcp" || mode == "dhcp-dns-fail" || mode == "dhcp-dns-interrupt" ||
                                 mode == "dhcp-dns-pause-second" || mode == "dhcp-dns-fail-second" ||
                                 mode == "dhcp-wan-ack-fail" ||
                                 mode == "dhcp-no-reap" || mode == "dhcp-cleanup-retry" ||
                                 mode == "dhcp-loss-before-receipt")) {
            std::atomic<unsigned> writes{};
            unsigned dns_writes{};
            bool cleanup_blocked{};
            na::LinuxNetworkBackend backend({{std::stoull(argv[5]), std::stoull(argv[6])},
                {std::stoull(argv[7]), std::stoull(argv[8])}, argv[9]}, {
                [](auto reason) { emit({{"event", "preflight"}, {"reason", reason}}); },
                [&](const na::OperationWindow& window) {
                    const auto count = ++writes;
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
                na::DhcpLabConfig{std::stoi(argv[10]), std::stoi(argv[11]), argv[12], argv[13], argv[14]});
            run(argv[1], argv[2], *loaded.profile, backend, writes, {}, release);
        } else { return 2; }
        return 0;
    } catch (const std::exception& error) {
        emit({{"event", "lab_failure"}, {"reason", error.what()}});
        return 3;
    }
}
