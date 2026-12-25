#include "../production_config_entry.hpp"
#include "../config_branch_foreground.hpp"
#include "../time_policy_development.hpp"

#include <sbk_edge/manager/mx05_alarm_ipc.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>

#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::manager {
namespace {
namespace boot = development::branch_foreground;
namespace mc = ipc::manager_config;
namespace native = platform::linux;
using namespace std::chrono_literals;

int run(const std::filesystem::path& file, const char*& phase) {
    boot::require(::geteuid() != 0 && ::getuid() == ::geteuid(), "mx05_service_uid");
    boot::Clock clock;
    const auto now = clock.now();
    boot::require(now.has_value(), "mx05_startup_clock");
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 30000, 5, {}};
    const auto input = native::read_pinned_configuration({file.parent_path(), file.filename().string(), 0}, window);
    boot::require(input.configuration != nullptr, "mx05_startup_input");
    const auto settings = development::time_deployment::strict_json(input.configuration->bytes());
    boot::require(settings.is_object() && settings.size() == 3 && settings.at("schema_version").is_number_unsigned() &&
        settings.at("schema_version") == 1, "mx05_startup_schema");
    const auto& alarm = settings.at("mx05");
    const auto& ipc_settings = settings.at("ipc");
    boot::require(alarm.is_object() && alarm.size() == 3 && ipc_settings.is_object() && ipc_settings.size() == 3,
        "mx05_startup_fields");
    const auto& source = alarm.at("telemetry");
    const auto& mapping = alarm.at("web_actors");
    boot::require(source.is_object() && source.size() == 4 && mapping.is_object() && !mapping.empty() && mapping.size() <= 16,
        "mx05_startup_alarm");
    Mx05AlarmIpc::Actors actors;
    for (const auto& [account, value] : mapping.items()) {
        const auto actor = boot::number<observability::AlarmActorId>(value);
        boot::require(actor != 0 && mc::valid_alarm_account(account), "mx05_startup_actor");
        actors.emplace(account, actor);
    }
    const auto endpoint = boot::path(ipc_settings.at("endpoint_directory"));
    const auto telemetry_endpoint = boot::path(source.at("endpoint_directory"));
    const auto store = boot::path(alarm.at("store"));
    boot::require(endpoint != telemetry_endpoint && store.parent_path() != endpoint && store.parent_path() != telemetry_endpoint,
        "mx05_startup_paths");
    platform::SteadyClock epoch_clock;
    const auto identity = native::LinuxRuntimeEpochProvider{}.create({epoch_clock, epoch_clock.now() + 500ms});
    boot::require(identity.successful(), "mx05_startup_epoch");

    native::ProcessSignalBridge signals;
    native::BoundedStdout output;
    phase = "store";
    auto service = std::make_shared<Mx05AlarmService>(*identity.epoch, std::nullopt, make_mx05_telemetry_poll({telemetry_endpoint,
        boot::path(source.at("secret_key_file")), boot::path(source.at("public_key_file")), boot::path(source.at("server_key_file")),
        {}, false, ipc::ResourceProfile::low_memory_256_mib, true}), store);
    phase = "ipc";
    mc::ServerOptions options;
    options.directory = endpoint;
    options.secret_key = boot::path(ipc_settings.at("secret_key_file"));
    options.peers = {{boot::path(ipc_settings.at("web_public_key_file")), std::string(mx05_web_principal),
        static_cast<unsigned>(mc::Role::alarm_reader) | static_cast<unsigned>(mc::Role::alarm_acknowledger)}};
    options.build_id = "production-mx05";
    options.enable_mx05_alarms = true;
    options.handler = std::make_shared<Mx05AlarmIpc>(service, std::move(actors));
    mc::Server server(std::move(options));
    server.start();
    phase = "supervision";
    boot::require(output.write_line(R"({"event":"production_mx05_listening"})"), "mx05_startup_output");
    while (!signals.cancellation().stop_requested() && server.clock_failure() == ipc::ClockFailure::none) {
        signals.wait_until(Mx05Clock::now() + 250ms);
    }
    server.stop();
    service->stop();
    const bool requested = signals.received_signal() != 0;
    return signals.finish() && requested ? 0 : 1;
}
}  // namespace

int run_mx05_production(const char* config_path) {
    ::umask(0177);
    const char* phase = "config";
    try {
        return run(boot::path(std::string(config_path)), phase);
    } catch (...) {
        std::fprintf(stderr, "production MX05 failed at %s\n", phase);
        return 1;
    }
}
}  // namespace sbk::edge::manager
