#include <sbk_edge/runtime/lab_runtime.hpp>
#include <sbk_edge/config/startup_metadata.hpp>
#include <sbk_edge/runtime/polling_apply.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/northbound/telemetry_health.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <nlohmann/json.hpp>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <stdexcept>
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
}
int main(int argc, char** argv) {
    ::umask(0177);
    try {
        if (argc != 2) { return 2; }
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
        std::uint64_t health_sequence{};
        const auto hardware_file = path(settings, "hardware");
        const auto hardware = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(hardware_file);
        if (!hardware.valid() || hardware.profile->inventory().environment != domain::Environment::lab) { return 2; }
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
        endpoint.runtime = {[&] { return core.view(); }, [&] { return core.diagnostics(); }, [&] { return telemetry.read(); }};
        ipc::QueryServer server(std::move(endpoint));
        server.start();
        if (!core.start_profile(hardware.profile).successful()) { return 1; }
        const auto manager_keys = path(settings, "manager_keys");
        ipc::manager_config::ClientOptions connection{path(settings, "manager_endpoint"), manager_keys / "runtime.secret",
            manager_keys / "runtime.public", manager_keys / "server.public", {}, {}};
        runtime::PollingApply apply(hardware.profile, core.view()->registry().version().epoch, catalog, std::move(bindings), std::move(connection));
        if (!output.write_line(Json{{"event", "runtime_service_ready"}, {"startup", {{"schema_id", startup->schema_id},
            {"schema_version", startup->schema_version}, {"sha256", startup->sha256}}}}.dump())) { return 1; }
        auto report_due = Clock::now();
        while (!signals.cancellation().stop_requested()) {
            apply.tick(telemetry);
            const auto status = apply.report();
            if (status.restart_required || status.worker_failed) {
                apply.stop(telemetry); server.stop(); (void)core.stop();
                return status.restart_required ? 75 : 1;
            }
            if (Clock::now() >= report_due) {
                if (!output.write_line(Json{{"event", "runtime_config_status"}, {"desired_revision", status.desired_revision},
                    {"active_revision", status.active_revision}, {"applied", status.applied}, {"failures", status.failures},
                    {"recoveries", status.recoveries}}.dump())) { return 1; }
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
