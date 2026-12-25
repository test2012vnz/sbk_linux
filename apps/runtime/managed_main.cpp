#include <sbk_edge/runtime/lab_runtime.hpp>
#include <sbk_edge/config/startup_metadata.hpp>
#include <sbk_edge/runtime/polling_apply.hpp>
#include <sbk_edge/runtime/ota_maintenance.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/northbound/telemetry_health.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#ifdef SBK_EDGE_HORUS_WAN_BENCH
#include "horus_wan_ports.hpp"
#endif
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
#include <sbk_edge/history/telemetry_feed.hpp>
#endif
#include <nlohmann/json.hpp>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/stat.h>

namespace {
using namespace sbk::edge;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
Json read(const std::filesystem::path& path) {
    const auto bytes = platform::read_regular_file(path, 16 * 1024);
    if (!bytes.successful()) { throw std::runtime_error("runtime_bootstrap_input"); }
    return Json::parse(bytes.bytes);
}
std::filesystem::path path(const Json& value, std::string_view key) {
    const auto text = value.at(key).get<std::string>();
    const auto result = std::filesystem::path(text);
    if (!result.is_absolute() || text.find('\0') != text.npos) { throw std::invalid_argument("runtime_bootstrap_path"); }
    return result;
}
int descriptor(std::string_view text) {
    int fd{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), fd);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || fd < 3) {
        throw std::invalid_argument("runtime_control_descriptor");
    }
    return fd;
}

int horus_channel(std::string_view text) {
    const auto fd = descriptor(text);
    ucred peer{};
    socklen_t peer_size = sizeof(peer);
    int type{};
    socklen_t type_size = sizeof(type);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &peer_size) != 0 || peer.uid != 0 ||
        ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_size) != 0 || type != SOCK_SEQPACKET) {
        throw std::runtime_error("runtime_horus_maintenance_channel");
    }
    return fd;
}
}
int main(int argc, char** argv) {
    ::umask(0177);
    try {
#ifdef SBK_EDGE_HORUS_WAN_BENCH
        if (argc == 4 && std::string_view(argv[1]) == "--horus-wan-ports") {
            return runtime::run_horus_wan_ports(argv[2], argv[3]);
        }
#endif
        const bool lab_maintenance = argc == 5 && std::string_view(argv[2]) == "--lab-ota-maintenance";
        const bool horus_maintenance = argc == 4 && std::string_view(argv[2]) == "--horus-maintenance";
        if (argc != 2 && !lab_maintenance && !horus_maintenance) { return 2; }
        const auto maintenance_channel = horus_maintenance ? horus_channel(argv[3]) : -1;
        platform::linux::ProcessSignalBridge signals;
        platform::linux::BoundedStdout output;
        std::optional<config::StartupMetadata> startup;
        const auto settings = [&] {
            const auto input = platform::read_regular_file(argv[1], config::startup_document_max_bytes);
            if (!input.successful()) { throw std::runtime_error("runtime_bootstrap_input"); }
            auto parsed = Json::parse(input.bytes);
            if (!parsed.at("schema_version").is_number_integer() || parsed.at("schema_version") != 1) { throw std::invalid_argument("runtime_bootstrap_version"); }
            startup = config::describe_startup(input.bytes, "sbk.runtime.run-config", 1);
            if (!startup) { throw std::runtime_error("runtime_startup_metadata"); }
            return parsed;
        }();
        const bool health_reporting = settings.value("health_reporting", false);
        const auto polling_version = settings.value("polling_version", Json(1));
        const bool polling_probe = settings.value("polling_lab_probe", false);
        if (!polling_version.is_number_integer() || (polling_version != 1 && polling_version != 2) ||
            ((polling_version == 2 || polling_probe) && (lab_maintenance || settings.contains("ota_control")))) { return 2; }
        const auto polling_format = polling_version == 2 ? config::PollingFormat::v2_lab : config::PollingFormat::v1;
        const bool history_configured = settings.contains("history_socket");
        unsigned probe_reports{};
        std::uint64_t health_sequence{};
        const auto hardware_file = path(settings, "hardware");
        const auto hardware = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(hardware_file);
        if (!hardware.valid() || hardware.profile->inventory().environment != domain::Environment::lab) { return 2; }
        if (horus_maintenance && hardware.profile->inventory().board.update_platform_id != "horus-r1-ota-bench") { return 2; }
        auto catalog = std::make_shared<const config::PollingProfileCatalog>(path(settings, "catalog"));
        const auto io = read(path(settings, "bindings"));
        if (io.at("schema_version") != 1 || !io.at("rs485").is_array() || io.at("rs485").size() > 16) { return 2; }
        std::vector<config::PollingPortBinding> bindings;
        for (const auto& port : io.at("rs485")) { bindings.push_back({port.at("port_id").get<std::string>(), path(port, "path")}); }
        runtime::LabRuntimePolicy policy;
        policy.hardware_capacity = config::HardwareCapacityProfile::low_memory_256_mib;
        runtime::LabRuntime core(policy);
        runtime::EvnTelemetrySlot telemetry;
        const auto runtime_keys = path(settings, "runtime_keys");
        ipc::QueryServerOptions endpoint;
        endpoint.endpoint_directory = path(settings, "runtime_endpoint");
        endpoint.secret_key_file = runtime_keys / "server.secret";
        endpoint.resource_profile = ipc::ResourceProfile::low_memory_256_mib;
        endpoint.peers = {{runtime_keys / "allowed.public", "monitor", true}, {runtime_keys / "connector.public", "connector", false, true}};
        const auto mx05_peer = runtime_keys / "mx05-alarm.public";
        if (settings.value("mx05_telemetry_peer", false) && std::filesystem::exists(mx05_peer)) {
            endpoint.peers.push_back({mx05_peer, "mx05-alarm", false, true});
        }
        endpoint.runtime = {[&] { return core.view(); }, [&] { return core.diagnostics(); }, [&] { return telemetry.read(); }};
        ipc::QueryServer server(std::move(endpoint));
        server.start();
        if (!core.start_profile(hardware.profile).successful()) { return 1; }
        if (settings.contains("ota_control") != lab_maintenance) { return 2; }
        std::optional<runtime::LabOtaMaintenance> maintenance;
        if (lab_maintenance) {
            maintenance.emplace(settings.at("ota_control"), core.view()->registry().version().epoch,
                                descriptor(argv[3]), descriptor(argv[4]));
        }
        const auto manager_keys = path(settings, "manager_keys");
        ipc::manager_config::ClientOptions connection{path(settings, "manager_endpoint"), manager_keys / "runtime.secret",
            manager_keys / "runtime.public", manager_keys / "server.public", {}, {}};
        runtime::DevicePolling::SnapshotSink history_sink;
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
        std::atomic<std::uint64_t> history_unavailable{};
        if (history_configured) {
            auto publisher = std::make_shared<history::FeedPublisher>(path(settings, "history_socket"));
            history_sink = [publisher = std::move(publisher), &history_unavailable](const domain::DeviceSnapshot& snapshot) noexcept {
                if (!publisher->offer(snapshot)) { ++history_unavailable; }
            };
        }
#else
        if (history_configured) { return 2; }
#endif
        runtime::PollingApply apply(hardware.profile, core.view()->registry().version().epoch, catalog,
            std::move(bindings), std::move(connection), polling_format, std::move(history_sink));
        if (!output.write_line(Json{{"event", "runtime_service_ready"}, {"startup", {{"schema_id", startup->schema_id},
            {"schema_version", startup->schema_version}, {"sha256", startup->sha256}}}}.dump())) { return 1; }
        auto report_due = Clock::now();
        bool held = false;
        while (!signals.cancellation().stop_requested()) {
            if (maintenance) { maintenance->tick(); }
            if (horus_maintenance && !held) {
                char request{};
                const auto received = ::recv(maintenance_channel, &request, 1, MSG_DONTWAIT | MSG_TRUNC);
                if (received == 1 && request == 'H') {
                    apply.stop(telemetry);
                    held = true;
                    if (::send(maintenance_channel, "Q", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1 ||
                        !output.write_line(R"({"event":"runtime_horus_maintenance","state":"quiesced"})")) { return 1; }
                } else if (received >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    return 1;
                }
            }
            if (held) {
                signals.wait_until(Clock::now() + 50ms);
                continue;
            }
            apply.tick(telemetry);
            const auto status = apply.report();
            if (status.restart_required || status.worker_failed) {
                apply.stop(telemetry); server.stop(); (void)core.stop();
                return status.restart_required ? 75 : 1;
            }
            if (Clock::now() >= report_due) {
#ifdef SBK_EDGE_ENABLE_HISTORY_STORAGE
                if (history_configured && !output.write_line(Json{{"event", "runtime_history_feed"},
                    {"unavailable", history_unavailable.load()}}.dump())) { return 1; }
#endif
                if (!output.write_line(Json{{"event", "runtime_config_status"}, {"desired_revision", status.desired_revision},
                    {"active_revision", status.active_revision}, {"applied", status.applied}, {"failures", status.failures},
                    {"recoveries", status.recoveries}}.dump())) { return 1; }
                if (polling_probe && status.polling_running && probe_reports < 48) {
                    ++probe_reports;
                    const auto observations = apply.lab_observations();
                    constexpr std::size_t rows_per_line = 12;
                    for (std::size_t start = 0; start < observations.size(); start += rows_per_line) {
                        Json rows = Json::array();
                        for (auto i = start; i < observations.size() && i < start + rows_per_line; ++i) {
                            const auto& row = observations[i];
                            rows.push_back({{"id", row.id}, {"unit", row.unit}, {"seq", row.sequence},
                                {"quality", static_cast<unsigned>(row.quality)},
                                {"power_w", row.power_w ? Json(*row.power_w) : Json(nullptr)},
                                {"age_ms", row.age_ms ? Json(*row.age_ms) : Json(nullptr)}});
                        }
                        const auto epoch = core.view()->registry().version().epoch;
                        if (!output.write_line(Json{{"event", "polling_lab_observations"}, {"report", probe_reports},
                            {"revision", status.active_revision}, {"runtime_epoch", ipc::development::health_identity(epoch.bytes)},
                            {"config_generation", ipc::development::health_identity(status.config_generation)},
                            {"total", observations.size()}, {"offset", start}, {"rows", std::move(rows)}}.dump())) { return 1; }
                    }
                }
                if (health_reporting) {
                    const auto sample = telemetry.read();
                    const auto health = northbound::telemetry_health(sample.get(), Clock::now());
                    const auto generation = ipc::development::health_identity(core.view()->registry().version().epoch.bytes) + ":" +
                        ipc::development::health_identity(status.config_epoch) + ":" + ipc::development::health_identity(status.config_generation) + ":" +
                        std::to_string(status.desired_revision) + ":" + std::to_string(status.active_revision);
                    if (!output.write_line(ipc::development::health_report("runtime", health_sequence, generation,
                        {{"manager_connected", status.manager_connected}, {"config_current", status.config_current},
                         {"polling_running", status.polling_running}, {"telemetry_fresh", health.fresh}, {"telemetry_good", health.good}},
                        status.active_revision ? Json{{"runtime_epoch", ipc::development::health_identity(core.view()->registry().version().epoch.bytes)},
                         {"config_epoch", ipc::development::health_identity(status.config_epoch)},
                         {"config_generation", ipc::development::health_identity(status.config_generation)},
                         {"revision", status.active_revision}, {"hardware_sha256", hardware.profile->sha256()}} : Json::object()).dump())) { return 1; }
                }
                report_due = Clock::now() + 1s;
            }
            signals.wait_until(Clock::now() + 50ms);
        }
        apply.stop(telemetry);
        server.stop();
        (void)core.stop();
        return output.finish() && signals.finish() ? 0 : 1;
    } catch (const std::exception&) {
        std::fputs("Runtime service startup or configuration failed\n", stderr);
        return 1;
    }
}
