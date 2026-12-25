#include "lab_process.hpp"
#include "lab_exit_policy.hpp"

#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/runtime/lab_runtime.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <csignal>
#include <exception>
#include <string>
#include <utility>

namespace sbk::edge::runtime {
namespace {
using Json = nlohmann::json;
using namespace domain;
using namespace std::chrono_literals;
constexpr auto process_observation_interval = 20ms;
constexpr std::size_t max_resource_errors = 16;
constexpr std::size_t max_diagnostic_text_bytes = 256;

const char* lifecycle_name(RuntimeLifecycle value) {
    switch (value) {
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
const char* kind_name(ResourceKind value) {
    switch (value) {
        case ResourceKind::rs485: return "rs485";
        case ResourceKind::ethernet: return "ethernet";
        case ResourceKind::wifi: return "wifi";
        case ResourceKind::bluetooth: return "bluetooth";
        case ResourceKind::cellular: return "cellular";
        case ResourceKind::rtc: return "rtc";
        case ResourceKind::watchdog: return "watchdog";
    }
    return "unknown";
}
const char* availability_name(Availability value) {
    switch (value) {
        case Availability::unknown: return "unknown";
        case Availability::available: return "available";
        case Availability::unavailable: return "unavailable";
        case Availability::not_applicable: return "not_applicable";
    }
    return "unknown";
}
const char* health_name(ResourceHealth value) {
    switch (value) {
        case ResourceHealth::not_started: return "not_started";
        case ResourceHealth::starting: return "starting";
        case ResourceHealth::healthy: return "healthy";
        case ResourceHealth::degraded: return "degraded";
        case ResourceHealth::failed: return "failed";
        case ResourceHealth::stopped: return "stopped";
        case ResourceHealth::not_applicable: return "not_applicable";
    }
    return "unknown";
}
const char* failure_name(RuntimeError value) {
    switch (value) {
        case RuntimeError::invalid_state: return "invalid_state";
        case RuntimeError::invalid_policy: return "invalid_policy";
        case RuntimeError::profile_failed: return "profile_failed";
        case RuntimeError::lab_required: return "lab_required";
        case RuntimeError::epoch_failed: return "epoch_failed";
        case RuntimeError::resolution_failed: return "resolution_failed";
        case RuntimeError::registry_failed: return "registry_failed";
        case RuntimeError::initialization_failed: return "initialization_failed";
        case RuntimeError::startup_timeout: return "startup_timeout";
        case RuntimeError::worker_failed: return "worker_failed";
        case RuntimeError::heartbeat_expired: return "heartbeat_expired";
        case RuntimeError::publish_failed: return "publish_failed";
        case RuntimeError::cancelled: return "cancelled";
        case RuntimeError::shutdown_timeout: return "shutdown_timeout";
        case RuntimeError::internal_error: return "internal_error";
        case RuntimeError::invalid_dependencies: return "invalid_dependencies";
    }
    return "unknown";
}
Json failure_json(const std::optional<RuntimeFailure>& failure) {
    if (!failure) { return nullptr; }
    Json result{{"code", failure_name(failure->code)}, {"resource", nullptr}, {"detail", nullptr}};
    if (failure->resource) { result["resource"] = {{"kind", kind_name(failure->resource->kind)}, {"id", failure->resource->id}}; }
    if (failure->detail) { result["detail"] = resource_error_code_name(*failure->detail); }
    return result;
}
Json event_base(const char* event) {
    return {{"format_version", 1}, {"event", event}, {"mode", "lab"}, {"scope", "runtime_lab"}, {"simulated", true},
        {"resources_verified", false}, {"ready_for_control", false}};
}
std::string bounded_text(const std::string& text) {
    if (text.size() <= max_diagnostic_text_bytes) { return text; }
    auto end = max_diagnostic_text_bytes;
    // Diagnostic strings are valid UTF-8 from the JSON loader. Do not split a
    // codepoint when bounding a schema pointer containing an untrusted key.
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0U) == 0x80U) { --end; }
    return text.substr(0, end);
}
Json snapshot_event(const char* event, const LabRuntime& engine) {
    const auto diagnostics = engine.diagnostics();
    const auto view = engine.view();
    auto output = event_base(event);
    output["lifecycle"] = lifecycle_name(diagnostics.lifecycle);
    output["cleanup_complete"] = diagnostics.cleanup_complete;
    output["failure"] = failure_json(diagnostics.failure);
    output["cleanup_failure"] = failure_json(diagnostics.cleanup_failure);
    output["worker_count"] = diagnostics.workers.size();
    output["workers_finished"] = std::count_if(diagnostics.workers.begin(), diagnostics.workers.end(),
        [](const auto& worker) { return worker.finished; });
    output["profile"] = nullptr;
    output["registry"] = nullptr;
    output["port_counts"] = nullptr;
    output["ports"] = nullptr;
    output["resource_errors"] = Json::array();
    output["resource_error_total"] = 0;
    output["profile_errors"] = Json::array();
    for (const auto& diagnostic : diagnostics.profile_errors) {
        output["profile_errors"].push_back({{"code", diagnostic_code_name(diagnostic.code)},
            {"path", bounded_text(diagnostic.path)}, {"message", bounded_text(diagnostic.message)}});
    }
    if (view) {
        const auto& profile = view->registry().profile();
        const auto& inventory = profile.inventory();
        output["profile"] = {{"id", inventory.profile_id}, {"revision", inventory.profile_revision}, {"sha256", profile.sha256()}};
        std::string epoch;
        constexpr char hex[] = "0123456789abcdef";
        for (const auto byte : view->registry().version().epoch.bytes) {
            epoch.push_back(hex[byte >> 4]); epoch.push_back(hex[byte & 0x0f]);
        }
        output["registry"] = {{"epoch", epoch}, {"generation", view->registry().version().generation},
            {"status_revision", view->status().revision()}, {"lifecycle", lifecycle_name(view->status().lifecycle())}};
        auto ports = Json::array();
        std::size_t rs485_count = 0;
        std::size_t ethernet_count = 0;
        std::size_t errors = 0;
        for (const auto& entry : view->registry().entries()) {
            const auto kind = entry.key.kind;
            if (kind == ResourceKind::rs485 || kind == ResourceKind::ethernet) {
                if (kind == ResourceKind::rs485) { ++rs485_count; } else { ++ethernet_count; }
                const auto* status = view->status().find(entry.key);
                ports.push_back({{"kind", kind_name(kind)}, {"id", entry.key.id}, {"required", entry.required},
                    {"availability", status ? Json(availability_name(status->availability)) : Json(nullptr)},
                    {"health", status ? Json(health_name(status->health)) : Json(nullptr)}});
            }
            if (!entry.reason) { continue; }
            ++errors;
            if (output["resource_errors"].size() < max_resource_errors) {
                output["resource_errors"].push_back({{"kind", kind_name(entry.key.kind)}, {"id", entry.key.id},
                    {"code", resource_error_code_name(*entry.reason)}});
            }
        }
        output["port_counts"] = {{"rs485", rs485_count}, {"ethernet", ethernet_count}};
        output["ports"] = std::move(ports);
        output["resource_error_total"] = errors;
    }
    return output;
}
const char* signal_reason(int value) { return value == SIGINT ? "sigint" : "sigterm"; }
int startup_exit_code(const RuntimeStartResult& result, const RuntimeDiagnostics& diagnostics) {
    if (result.failure && result.failure->code == RuntimeError::profile_failed) {
        return !diagnostics.profile_errors.empty() && diagnostics.profile_errors.front().code == DiagnosticCode::input_io_error ? 3 : 4;
    }
    if (result.failure && (result.failure->code == RuntimeError::internal_error || result.failure->code == RuntimeError::epoch_failed ||
        result.failure->code == RuntimeError::invalid_dependencies || result.failure->code == RuntimeError::invalid_policy)) { return 5; }
    return 6;
}
}

int run_lab_process(const std::filesystem::path& hardware_config, std::optional<std::chrono::milliseconds> duration,
                    config::HardwareCapacityProfile capacity) {
    platform::linux::BoundedStdout output;
    if (!output.ready()) { return 8; }
    try {
        platform::linux::ProcessSignalBridge signals;
        LabRuntimePolicy policy;
        policy.hardware_capacity = capacity;
        LabRuntime engine(policy);
        if (!output.write_line(event_base("starting").dump())) { return 8; }
        const auto started = engine.start(hardware_config, signals.cancellation());
        int exit_code = 0;
        const char* reason = "runtime_failure";
        if (!started.successful()) {
            exit_code = startup_exit_code(started, engine.diagnostics());
            reason = "startup_failure";
            if (started.failure && started.failure->code == RuntimeError::cancelled && signals.received_signal() != 0) {
                exit_code = 0; reason = signal_reason(signals.received_signal());
            }
        } else {
            const auto deadline = duration ? std::chrono::steady_clock::now() + *duration : std::chrono::steady_clock::time_point::max();
            if (!output.write_line(snapshot_event("started", engine).dump())) {
                const bool cleaned = engine.stop();
                return detail::lab_output_failure_exit(0, true, cleaned, engine.diagnostics());
            }
            while (true) {
                const auto lifecycle = engine.lifecycle();
                if (lifecycle == RuntimeLifecycle::failed) { exit_code = 7; break; }
                if (signals.error_number() != 0) { exit_code = 5; reason = "signal_error"; break; }
                if (signals.received_signal() != 0) { reason = signal_reason(signals.received_signal()); break; }
                if (std::chrono::steady_clock::now() >= deadline) { reason = "duration"; break; }
                if (lifecycle == RuntimeLifecycle::stopped) { exit_code = 7; reason = "unexpected_stop"; break; }
                signals.wait_until(std::min(deadline, std::chrono::steady_clock::now() + process_observation_interval));
            }
        }
        const bool cleaned = engine.stop();
        const auto diagnostics = engine.diagnostics();
        if (!cleaned || !diagnostics.cleanup_complete || diagnostics.cleanup_failure ||
            (started.successful() && diagnostics.lifecycle == RuntimeLifecycle::failed)) { exit_code = 7; }
        if (!signals.finish() && (exit_code == 0 ||
            (started.failure && started.failure->code == RuntimeError::cancelled && exit_code != 7))) {
            exit_code = 5; reason = "signal_error";
        }
        auto final = snapshot_event(exit_code == 0 ? "stopped" : "failed", engine);
        final["stop_reason"] = reason;
        final["received_signal"] = signals.received_signal();
        final["exit_code"] = exit_code;
        if (!output.write_line(final.dump())) {
            return detail::lab_output_failure_exit(exit_code, started.successful(), cleaned, diagnostics);
        }
        if (!output.finish() && exit_code == 0) { return 8; }
        return exit_code;
    } catch (const std::exception&) {
        auto final = event_base("failed");
        final["failure"] = {{"code", "internal_error"}};
        final["stop_reason"] = "internal_error";
        final["exit_code"] = 5;
        return output.write_line(final.dump()) ? 5 : 8;
    }
}
}  // namespace sbk::edge::runtime
