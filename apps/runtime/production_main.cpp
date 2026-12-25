#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/platform/linux/metadata_path.hpp>
#include <sbk_edge/runtime/production_runtime.hpp>
#ifdef SBK_EDGE_ENABLE_MX05_PRODUCTION
#include <sbk_edge/runtime/device_polling.hpp>
#endif

#include <fcntl.h>
#include <atomic>
#include <nlohmann/json.hpp>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::domain;
using namespace std::chrono_literals;
using Json = nlohmann::json;

class Descriptor final {
public:
    explicit Descriptor(int value) : value_(value) {}
    ~Descriptor() { if (value_ >= 0) { (void)::close(value_); } }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    int get() const { return value_; }
private:
    int value_;
};

bool trusted(const struct stat& metadata) {
    return (metadata.st_uid == 0 || metadata.st_uid == ::geteuid()) && (metadata.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}

bool same(const struct stat& original, const struct stat& current) {
    return original.st_dev == current.st_dev && original.st_ino == current.st_ino &&
        original.st_size == current.st_size && original.st_ctim.tv_sec == current.st_ctim.tv_sec &&
        original.st_ctim.tv_nsec == current.st_ctim.tv_nsec;
}

class HardwareInput final {
public:
    explicit HardwareInput(const std::filesystem::path& path)
        : path_(path), root_(platform::linux::open_metadata_path(path.parent_path(), O_DIRECTORY)),
          file_(root_.get() < 0 ? -1 : platform::linux::open_metadata_path(path.filename(), 0, root_.get())) {
        struct stat root{};
        if (path_.empty() || !path_.is_absolute() || path_.lexically_normal() != path_ || !path_.has_filename() ||
            root_.get() < 0 || ::fstat(root_.get(), &root) != 0 || !trusted(root) ||
            file_.get() < 0 || ::fstat(file_.get(), &identity_) != 0 || !S_ISREG(identity_.st_mode) ||
            !trusted(identity_) || identity_.st_nlink != 1) { throw std::runtime_error("hardware_input_invalid"); }
    }

    platform::FileInputResult read(std::size_t limit = config::max_config_bytes) const {
        auto result = platform::read_regular_file("/proc/self/fd/" + std::to_string(file_.get()), limit);
        if (!current()) { return {{}, platform::FileInputError::inaccessible}; }
        return result;
    }

    bool current() const {
        const Descriptor now(platform::linux::open_metadata_path(path_));
        struct stat metadata{};
        return now.get() >= 0 && ::fstat(now.get(), &metadata) == 0 && same(identity_, metadata);
    }
private:
    const std::filesystem::path path_;
    const Descriptor root_, file_;
    struct stat identity_{};
};

struct EvnPollingConfig {
    std::filesystem::path catalog, desired;
    std::uint64_t revision{};
};

ipc::QueryServerOptions ipc_options(const HardwareInput& input, [[maybe_unused]] std::optional<EvnPollingConfig>& evn) {
    const auto bytes = input.read(16 * 1024);
    if (!bytes.successful()) { throw std::runtime_error("ipc_config_invalid"); }
    std::set<std::string> fields;
    const auto settings = Json::parse(bytes.bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        if ((event == Json::parse_event_t::object_start && depth != 0) || event == Json::parse_event_t::array_start ||
            (event == Json::parse_event_t::key && !fields.insert(value.get<std::string>()).second)) {
            throw std::runtime_error("ipc_config_invalid");
        }
        return true;
    });
    const bool polling = settings.contains("telemetry_public_key_file");
    if (!settings.is_object() || settings.size() != (polling ? 9U : 5U) || !settings.at("schema_version").is_number_unsigned() ||
        (settings.at("schema_version") != 1 && settings.at("schema_version") != 2)) {
        throw std::runtime_error("ipc_config_invalid");
    }
    const auto path = [&](const char* field) {
        const auto value = settings.at(field).get<std::string>();
        const std::filesystem::path resolved(value);
        if (value.size() > 4096 || value.find('\0') != std::string::npos || !resolved.is_absolute() ||
            resolved.lexically_normal() != resolved) { throw std::runtime_error("ipc_config_invalid"); }
        return resolved;
    };
    ipc::QueryServerOptions options;
    options.endpoint_directory = path("endpoint_directory");
    options.secret_key_file = path("secret_key_file");
    options.peers = {{path("manager_public_key_file"), "production-manager-ports"}};
    const auto mode = settings.at("resource_profile").get<std::string>();
    if (mode == "low_memory_256_mib") { options.resource_profile = ipc::ResourceProfile::low_memory_256_mib; }
    else if (mode != "standard") { throw std::runtime_error("ipc_config_invalid"); }
    if (polling) {
#ifdef SBK_EDGE_ENABLE_MX05_PRODUCTION
        const auto& version = settings.at("polling_revision");
        const auto key = path("telemetry_public_key_file");
        if (options.resource_profile != ipc::ResourceProfile::low_memory_256_mib ||
            !version.is_number_unsigned() || version == 0 || key == options.peers.front().public_key_file) {
            throw std::runtime_error("evn_polling_config_invalid");
        }
        evn = EvnPollingConfig{path("polling_catalog_file"), path("polling_config_file"), version.get<std::uint64_t>()};
        options.peers.push_back({key, "production-mx05-evn", false, true});
#else
        throw std::runtime_error("evn_polling_disabled");
#endif
    }
    options.build_id = "production-runtime";
    options.status_enabled = false;
    options.runtime.production_uart = settings.at("schema_version") == 2;
    return options;
}

const char* lifecycle_name(RuntimeLifecycle lifecycle) {
    switch (lifecycle) {
    case RuntimeLifecycle::created: return "created";
    case RuntimeLifecycle::starting: return "starting";
    case RuntimeLifecycle::running: return "running";
    case RuntimeLifecycle::degraded: return "degraded";
    case RuntimeLifecycle::stopping: return "stopping";
    case RuntimeLifecycle::stopped: return "stopped";
    case RuntimeLifecycle::failed: return "failed";
    }
    return "unknown";
}

const char* reason_name(runtime::RuntimeError error) {
    using enum runtime::RuntimeError;
    switch (error) {
    case profile_failed: return "profile_failed";
    case epoch_failed: return "epoch_failed";
    case resolution_failed: return "resolution_failed";
    case registry_failed: return "registry_failed";
    case initialization_failed: return "initialization_failed";
    case startup_timeout: return "startup_timeout";
    case worker_failed: return "worker_failed";
    case heartbeat_expired: return "heartbeat_expired";
    case publish_failed: return "publish_failed";
    case cancelled: return "cancelled";
    case shutdown_timeout: return "shutdown_timeout";
    default: return "bootstrap_failed";
    }
}

std::string hex(const RuntimeEpoch& epoch) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    for (const auto byte : epoch.bytes) {
        result.push_back(digits[byte >> 4U]);
        result.push_back(digits[byte & 15U]);
    }
    return result;
}

Json observed_ports(const platform::HardwareViewEnvelope& view, bool observe_uart) {
    Json result = Json::array();
    const auto now = std::chrono::steady_clock::now();
    for (const auto& row : view.status().resources()) {
        if (row.key.id.empty()) { continue; }
        const bool current = row.ethernet && view.status().resource_fresh(row.key, now, 600ms);
        const auto carrier = current ? row.ethernet->carrier : LinkState::unknown;
        Json port{{"id", row.key.id}, {"kind", row.key.kind == ResourceKind::ethernet ? "ethernet" : "rs485"},
            {"identity_verified", current}, {"admin_up", current ? Json(row.ethernet->admin_up) : Json(nullptr)},
            {"carrier", carrier == LinkState::up ? "up" : carrier == LinkState::down ? "down" : "unknown"},
            {"reason", row.reason ? Json(resource_error_code_name(*row.reason)) : Json(nullptr)}};
        if (observe_uart && row.key.kind == ResourceKind::rs485) {
            const auto* entry = view.registry().find(row.key);
            const bool verified = entry && entry->binding && entry->binding->linux_uart &&
                view.status().resource_fresh(row.key, now, 600ms);
            const bool absent = row.reason == ResourceErrorCode::resource_not_found &&
                now >= row.observed_at && now - row.observed_at <= 600ms;
            port["identity_verified"] = verified;
            port["node_present"] = verified || absent ? Json(verified) : Json(nullptr);
        }
        result.push_back(std::move(port));
    }
    return result;
}

bool emit(platform::linux::BoundedStdout& output, const Json& event) {
    return output.write_line(event.dump());
}

int terminal(platform::linux::BoundedStdout& output, const runtime::RuntimeDiagnostics& state,
             const char* admission_failure = nullptr) {
    const bool clean = !state.cleanup_failure && state.cleanup_complete;
    const bool stopped = clean && state.lifecycle == RuntimeLifecycle::stopped && !admission_failure && !state.failure;
    // Cancellation during startup is a clean signal-driven stop.
    const bool cancelled = clean && state.lifecycle == RuntimeLifecycle::stopped && !admission_failure &&
        state.failure && state.failure->code == runtime::RuntimeError::cancelled;
    Json event{{"event", "production_bootstrap_stopped"}, {"lifecycle", admission_failure ? "failed" : lifecycle_name(state.lifecycle)},
               {"cleanup_complete", clean}, {"bootstrap_ready", false}, {"ready_for_control", false}};
    if (admission_failure) { event["reason"] = admission_failure; }
    else if (state.failure) {
        event["reason"] = reason_name(state.failure->code);
        if (state.failure->resource) { event["resource_id"] = state.failure->resource->id; }
        if (state.failure->detail) { event["detail"] = resource_error_code_name(*state.failure->detail); }
    }
    if (state.cleanup_failure) { event["cleanup_reason"] = reason_name(state.cleanup_failure->code); }
    return emit(output, event) ? (stopped || cancelled ? 0 : 1) : 1;
}

int run(const char* path, const char* ipc_config, platform::linux::BoundedStdout& output) {
    if (::geteuid() == 0) { throw std::runtime_error("unprivileged_service_required"); }
    platform::linux::ProcessSignalBridge signals;
    HardwareInput input(path);
    auto bytes = input.read();
    if (!bytes.successful()) { throw std::runtime_error("hardware_input_invalid"); }
    const auto loaded = config::HardwareConfigLoader{}.load_profile_text(bytes.bytes);
    if (!loaded.valid() || !input.current()) { throw std::runtime_error("hardware_profile_invalid"); }
    std::optional<HardwareInput> endpoint_input;
    std::optional<EvnPollingConfig> evn;
    ipc::QueryServerOptions options;
    if (ipc_config) {
        endpoint_input.emplace(ipc_config);
        options = ipc_options(*endpoint_input, evn);
    }
    const bool observe_uart = options.runtime.production_uart;
    runtime::RuntimePolicy policy;
    if (evn) { policy.hardware_capacity = config::HardwareCapacityProfile::low_memory_256_mib; }
    runtime::RuntimeCore core(policy, runtime::production_runtime_dependencies(observe_uart));
    std::atomic<bool> ipc_ready{false};
#ifdef SBK_EDGE_ENABLE_MX05_PRODUCTION
    std::optional<HardwareInput> desired_input, catalog_input;
    std::unique_ptr<runtime::DevicePolling> polling;
    runtime::EvnTelemetrySlot telemetry;
    if (evn) {
        desired_input.emplace(evn->desired);
        catalog_input.emplace(evn->catalog);
        options.runtime.telemetry = [&]() -> std::shared_ptr<const ipc::TelemetrySnapshot> {
            return ipc_ready.load() ? telemetry.read() : nullptr;
        };
    }
#endif
    std::unique_ptr<ipc::QueryServer> server;
    if (ipc_config) {
        options.runtime.production_ports = [&]() -> std::shared_ptr<const platform::HardwareViewEnvelope> {
            if (!ipc_ready.load() || signals.cancellation().stop_requested() || !input.current() ||
                !endpoint_input->current()) { return {}; }
            auto view = core.view();
            const auto state = core.lifecycle();
            if (state != RuntimeLifecycle::running && state != RuntimeLifecycle::degraded) { return {}; }
            return view;
        };
        server = std::make_unique<ipc::QueryServer>(std::move(options));
        server->start();
    }
    if (!core.start_profile(loaded.profile, signals.cancellation()).successful()) {
        if (server) { server->stop(); }
        const auto result = terminal(output, core.diagnostics());
        return signals.finish() ? result : 1;
    }
#ifdef SBK_EDGE_ENABLE_MX05_PRODUCTION
    if (evn) {
        const auto desired = desired_input->read(config::polling_document_max_bytes);
        const config::PollingProfileCatalog catalog(evn->catalog);
        if (!desired.successful() || !catalog_input->current()) { throw std::runtime_error("evn_polling_input_invalid"); }
        const auto resolved = config::resolve_polling_document(desired.bytes, *loaded.profile, catalog, {}, evn->revision);
        polling = std::make_unique<runtime::DevicePolling>(*loaded.profile, core.view()->registry().version().epoch,
            resolved, catalog);
    }
#endif
    const auto& profile = loaded.profile->inventory();
    Json previous;
    const char* admission_failure = nullptr;
    bool output_failed = false;
    while (!signals.cancellation().stop_requested()) {
        auto view = core.view();
        const auto lifecycle = core.lifecycle();
        if (!view || (lifecycle != RuntimeLifecycle::running && lifecycle != RuntimeLifecycle::degraded)) { break; }
        if (!input.current()) { admission_failure = "hardware_input_changed"; break; }
        if (endpoint_input && !endpoint_input->current()) { admission_failure = "ipc_config_changed"; break; }
#ifdef SBK_EDGE_ENABLE_MX05_PRODUCTION
        if (polling) {
            if (!desired_input->current() || !catalog_input->current()) { admission_failure = "evn_polling_input_changed"; break; }
            (void)polling->capture(telemetry);
            if (polling->report().failed) { admission_failure = "evn_polling_failed"; break; }
        }
#endif
        if (server) {
            const auto metrics = server->metrics();
            if (metrics.failed || metrics.clock_failed) { admission_failure = "ipc_unavailable"; break; }
            ipc_ready.store(true);
        }
        Json observed{{"lifecycle", lifecycle_name(lifecycle)}, {"ports", observed_ports(*view, observe_uart)}};
        if (observed != previous) {
            const auto kind = previous.is_null() ? "production_bootstrap_ready" : "production_bootstrap_status";
            previous = observed;
            observed.update({{"event", kind}, {"profile_id", profile.profile_id}, {"profile_revision", profile.profile_revision},
                {"profile_hash", loaded.profile->sha256()}, {"runtime_epoch", hex(view->registry().version().epoch)},
                {"generation", view->registry().version().generation}, {"status_revision", view->status().revision()},
                {"bootstrap_ready", true}, {"ready_for_control", false}});
            if (!emit(output, observed)) { output_failed = true; break; }
        }
        signals.wait_until(std::chrono::steady_clock::now() + 100ms);
    }
    ipc_ready.store(false);
    if (server) { server->stop(); }
    (void)core.stop();
    const auto result = output_failed ? 1 : terminal(output, core.diagnostics(), admission_failure);
    return signals.finish() ? result : 1;
}
}  // namespace

int main(int argc, char** argv) {
    ::umask(0177); // The Unix IPC listener verifies that sockets initially have mode 0600.
    platform::linux::BoundedStdout output;
    if (!output.ready()) { return 1; }
    int status = 2;
    try {
        if ((argc == 3 || (argc == 5 && std::string_view(argv[3]) == "--ipc-config")) &&
            std::string_view(argv[1]) == "--hardware-config") {
            status = run(argv[2], argc == 5 ? argv[4] : nullptr, output);
        }
        else if (!emit(output, {{"event", "production_bootstrap_rejected"}, {"reason", "invalid_arguments"}})) { status = 1; }
    } catch (const std::exception&) {
        // Avoid exposing paths or raw configuration on the service log.
        (void)emit(output, {{"event", "production_bootstrap_rejected"}, {"reason", "startup_input_rejected"}});
        status = 1;
    }
    return output.finish() ? status : 1;
}
