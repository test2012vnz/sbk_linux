#include "production_network_guard.hpp"

#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
#include <sbk_edge/net_agent/network_participant.hpp>
#include <thread>
#endif

#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <cstdio>
#include <fcntl.h>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
namespace mc = ipc::manager_config;
namespace native = platform::linux;
namespace na = net_agent;

std::filesystem::path path(std::string text) {
    std::filesystem::path result(text);
    if (text.size() > 1024 || text.find('\0') != text.npos || !result.is_absolute() || result == "/" ||
        result.lexically_normal() != result) { throw std::invalid_argument("invalid net-agent path"); }
    return result;
}

mc::ClientOptions settings(const std::filesystem::path& file) {
    constexpr std::size_t limit = 8192;
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) { throw std::invalid_argument("net-agent config unavailable"); }
    const auto close_file = [](FILE* stream) { (void)std::fclose(stream); };
    std::unique_ptr<FILE, decltype(close_file)> input(::fdopen(fd, "r"), close_file);
    if (!input) { ::close(fd); throw std::invalid_argument("net-agent config unavailable"); }
    struct stat metadata{};
    if (::fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) || metadata.st_uid != 0 ||
        metadata.st_gid != ::getegid() || (metadata.st_mode & 07777) != 0640 || metadata.st_nlink != 1 ||
        metadata.st_size <= 0 || metadata.st_size > static_cast<off_t>(limit)) {
        throw std::invalid_argument("net-agent config protection");
    }
    std::array<char, limit + 1> bytes;
    const auto size = std::fread(bytes.data(), 1, bytes.size(), input.get());
    if (std::ferror(input.get()) || size != static_cast<std::size_t>(metadata.st_size)) {
        throw std::invalid_argument("net-agent config changed");
    }
    std::set<std::string> keys;
    const auto doc = Json::parse(bytes.data(), bytes.data() + size, [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > 2 || (event == Json::parse_event_t::key && !keys.insert(value.get<std::string>()).second)) {
            throw std::invalid_argument("invalid net-agent config");
        }
        return true;
    });
    const auto& ipc = doc.at("ipc");
    if (doc.size() != 1 || !ipc.is_object() || ipc.size() != 4) { throw std::invalid_argument("invalid net-agent IPC"); }
    return {path(ipc.at("endpoint_directory").get<std::string>()), path(ipc.at("secret_key_file").get<std::string>()),
        path(ipc.at("public_key_file").get<std::string>()), path(ipc.at("server_key_file").get<std::string>()),
        {}, {std::string(mc::features.front())}};
}

#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
int run_backend(mc::ClientOptions options, na::production::BootGuard& guard, native::ProcessSignalBridge& signals,
                native::BoundedStdout& output) {
    auto backend = guard.open_backend([&output](std::string_view reason) {
        // Only publish fixed diagnostic codes from the local backend.
        if (!reason.empty() && reason.size() <= 64 && reason.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == reason.npos) {
            (void)output.write_line(Json{{"event", "production_net_agent_backend_fault"}, {"reason", reason}}.dump());
        }
    });
    options.offer_network_v2 = true;
    options.offer_network_observation = true;
    options.offer_network_policy_proof = true;
    options.required_features.emplace_back(mc::apply_network_v2);
    options.required_features.emplace_back(mc::network_policy_proof_v1);
    mc::Client client(std::move(options));
    if (!output.write_line(R"({"event":"production_net_agent_backend","guard_owned":true,"dataplane_ready":false})")) { return 1; }
    std::atomic<bool> finished{};
    bool failed{};
    std::jthread worker([&](std::stop_token stop) {
        try {
            na::run_network_participant(guard.profile(), *backend,
                [&](mc::Payload request, Clock::time_point deadline, bool liveness) {
                    return client.call(std::move(request), deadline, liveness);
                }, stop, [&](const na::ParticipantEvent& event) {
                    if (event.kind == na::ParticipantEventKind::registered) {
                        (void)output.write_line(R"({"event":"production_net_agent_backend_registered","dataplane_ready":false})");
                    }
                });
        } catch (...) { failed = true; }
        finished.store(true);
    });
    while (!signals.cancellation().stop_requested() && !finished.load() && client.clock_failure() == ipc::ClockFailure::none) {
        signals.wait_until(Clock::now() + 200ms);
    }
    worker.request_stop();
    worker.join();
    client.stop();
    return signals.finish() && signals.received_signal() != 0 && !failed ? 0 : 1;
}
#endif

int run(mc::ClientOptions options, int guard_fd) {
    native::ProcessSignalBridge signals;
    native::BoundedStdout output;
    const auto stop = signals.cancellation();
    std::optional<na::production::BootGuard> guard;
    if (guard_fd >= 0) {
        guard.emplace(guard_fd);
        if (!guard->take_over({stop, Clock::now() + 3s, nullptr, {}})) {
            throw std::runtime_error("WAN guard handoff");
        }
        options.offer_network_v2 = true;
    }
#ifdef SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION
    if (guard && guard->managed()) { return run_backend(std::move(options), *guard, signals, output); }
#endif
    mc::Client client(std::move(options));
    Json last;
    bool reporting = true;
    while (!stop.stop_requested() && reporting && client.clock_failure() == ipc::ClockFailure::none) {
        const bool guard_owned = !guard || guard->verified({stop, Clock::now() + 750ms, nullptr, {}});
        if (!guard_owned) { break; }
        const auto result = client.call(mc::GetOwnerStatus{}, Clock::now() + 250ms);
        const auto* owner = result.value ? std::get_if<mc::OwnerStatus>(&result.value->payload) : nullptr;
        const bool available = owner && owner->lifecycle == mc::Lifecycle::running &&
            owner->readiness == mc::Readiness::ready && owner->current.has_value();
        Json status{{"event", "production_net_agent_status"}, {"config_owner_available", available}, {"dataplane_ready", false}};
        if (guard) {
            status["guard_owned"] = true;
            na::production::BootGuard::Ipv4Readback readback;
            Json revision;
            if (available) {
                const auto reply = client.call(mc::GetDesired{mc::ProjectionKind::network, owner->current}, Clock::now() + 250ms);
                const auto* desired = reply.value ? std::get_if<mc::Desired>(&reply.value->payload) : nullptr;
                if (desired && desired->owner.current == owner->current && desired->owner.instance == owner->instance) {
                    readback = guard->ipv4(desired->projection, {stop, Clock::now() + 250ms, nullptr, {}});
                    const auto after = client.call(mc::GetOwnerStatus{}, Clock::now() + 250ms);
                    const auto* current = after.value ? std::get_if<mc::OwnerStatus>(&after.value->payload) : nullptr;
                    if (current && current->instance == owner->instance && current->current == owner->current &&
                        current->lifecycle == mc::Lifecycle::running && current->readiness == mc::Readiness::ready) {
                        revision = owner->current->revision;
                    } else { readback = {}; }
                }
            }
            if (const auto physical = guard->physical_ethernet({stop, Clock::now() + 250ms, nullptr, {}})) {
                status["physical_ports_verified"] = *physical;
                if (!*physical) { revision = nullptr; readback = {}; }
            }
            status["ipv4_readback"] = {{"revision", std::move(revision)}, {"lan_verified", readback.lan},
                {"static_wan_verified", readback.static_wan}};
        }
        if (last != status) {
            reporting = output.write_line(status.dump());
            last = std::move(status);
        }
        signals.wait_until(Clock::now() + 500ms);
    }
    client.stop();
    return signals.finish() && signals.received_signal() != 0 ? 0 : 1;
}
}

int main(int argc, char** argv) {
    if ((argc != 3 && argc != 5) || std::string_view(argv[1]) != "--config" || ::getuid() == 0 || ::geteuid() != ::getuid()) {
        std::fputs("net-agent requires a protected configuration and an unprivileged service UID\n", stderr);
        return 2;
    }
    try {
        int fd = -1;
        if (argc == 5) {
            const std::string_view raw(argv[4]);
            const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), fd);
            if (std::string_view(argv[3]) != "--wan-guard-fd" || parsed.ec != std::errc{} ||
                parsed.ptr != raw.data() + raw.size() || fd <= STDERR_FILENO) { return 2; }
        }
        return run(settings(path(argv[2])), fd);
    } catch (...) {
        std::fputs("production net-agent rejected startup\n", stderr);
        return 1;
    }
}
