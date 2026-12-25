#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/runtime/lab_runtime.hpp>
#include <sbk_edge/runtime/evn_telemetry_slot.hpp>
#include <sbk_edge/ipc/development/evn_fixture_json.hpp>
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
#include <sbk_edge/analytics/pv_deviation.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/runtime/device_polling.hpp>
#endif
#include <sbk_edge/platform/hardware_registry_store.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <iostream>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Json = nlohmann::json;
void emit(Json value) { std::cout << value.dump() << '\n' << std::flush; }
class LabClock final : public platform::linux::HostClockSource {
public:
    mutable std::atomic<bool> fault{false};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        auto value = clock_.sample(); if (value && fault.load()) { value->boottime_ns += 100'000'000; } return value;
    }
private:
    platform::linux::LinuxHostClock clock_;
};
Json metrics(const ipc::QueryMetrics& m) {
    return {{"event", "stats"}, {"received", m.received}, {"replied", m.replied}, {"denied", m.denied}, {"busy", m.busy},
        {"expired", m.expired}, {"malformed", m.malformed}, {"resets", m.resets}, {"captures", m.captures},
        {"pending_peak", m.pending_peak}, {"encoded_peak", m.encoded_peak}, {"encoded_live", m.encoded_live},
        {"clock_failed", m.clock_failed}, {"failed", m.failed}, {"listener_closed", m.listener_closed}, {"zap_stopped", m.zap_stopped},
        {"published", m.published}, {"publication_drops", m.publication_drops}};
}
const char* state_name(ipc::ConsumerState state) {
    switch (state) {
        case ipc::ConsumerState::disconnected: return "disconnected";
        case ipc::ConsumerState::bootstrapping: return "bootstrapping";
        case ipc::ConsumerState::synced: return "synced";
        case ipc::ConsumerState::desynced: return "desynced";
        case ipc::ConsumerState::no_view: return "no_view";
    }
    return "invalid";
}
Json consumer_stats(ipc::QueryClient& client) {
    const auto view = client.view(); const auto metrics = client.status_metrics();
    Json out{{"event", "consumer_stats"}, {"state", state_name(view.state)}, {"has_sample", bool(view.sample)},
        {"received_events", metrics.received_events}, {"resync_attempts", metrics.resync_attempts}, {"resync_failures", metrics.resync_failures},
        {"encoded_peak", metrics.encoded_peak}, {"buffered_events", metrics.buffered_events}, {"clock_failed", metrics.clock_failed}, {"stopped", metrics.stopped}};
    if (view.sample) {
        const auto& data = std::get<ipc::Snapshot>(view.sample->payload);
        out["sequence"] = view.sample->header.sequence; out["sampled_ns"] = view.sample->header.sampled_ns;
        out["resources"] = data.resources.size(); out["simulated"] = data.provenance.simulated;
        out["ready_for_control"] = data.provenance.ready_for_control;
        out["first_resource_usable"] = !data.resources.empty() && view.usable(data.resources.front().key);
    }
    return out;
}
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
struct PvAnalyticsLabState {
    struct Entry {
        std::uint32_t device_id{};
        std::string group_id;
        double installed_dc_kwp{};
    };
    bool loaded{};
    analytics::PvDeviationPolicy policy;
    std::vector<Entry> entries;
    std::vector<analytics::PvSuppressionEvidence> suppressions;

    bool load_file(const std::filesystem::path& path) {
        constexpr std::size_t max_bytes = 16 * 1024;
        const auto raw = platform::read_regular_file(path, max_bytes);
        if (!raw.successful()) { return false; }
        const auto doc = Json::parse(raw.bytes);
        if (!doc.is_object() || doc.at("schema_version").get<std::uint64_t>() != 1U) { return false; }
        analytics::PvDeviationPolicy next_policy;
        if (doc.contains("min_peers")) { next_policy.min_peers = doc.at("min_peers").get<std::size_t>(); }
        if (doc.contains("min_reference_ratio_kw_per_kwp")) {
            next_policy.min_reference_ratio_kw_per_kwp = doc.at("min_reference_ratio_kw_per_kwp").get<double>();
        }
        if (doc.contains("relative_deviation_threshold")) {
            next_policy.relative_deviation_threshold = doc.at("relative_deviation_threshold").get<double>();
        }
        const auto& list = doc.at("devices");
        if (!list.is_array() || list.empty() || list.size() > analytics::max_pv_analytics_devices) { return false; }
        std::vector<Entry> next_entries;
        next_entries.reserve(list.size());
        for (const auto& item : list) {
            if (!item.is_object()) { return false; }
            Entry entry{item.at("device_id").get<std::uint32_t>(), item.at("group_id").get<std::string>(),
                item.at("installed_dc_kwp").get<double>()};
            if (entry.device_id == 0 || entry.group_id.empty() ||
                entry.group_id.size() > analytics::max_pv_group_id_bytes) { return false; }
            next_entries.push_back(std::move(entry));
        }
        policy = next_policy;
        entries = std::move(next_entries);
        suppressions.clear();
        loaded = true;
        return true;
    }

    bool set_suppression(const Json& payload, const runtime::DevicePolling::SnapshotCapture& capture) {
        if (!loaded || !payload.is_object()) { return false; }
        if (payload.value("clear", false)) { suppressions.clear(); return true; }
        const auto device_id = payload.at("device_id").get<std::uint32_t>();
        const auto state_text = payload.at("state").get<std::string>();
        const auto ttl_ms = payload.value("ttl_ms", 5000LL);
        if (device_id == 0 || ttl_ms < 0 || ttl_ms > 60000) { return false; }
        auto state = analytics::PvSuppressionState::unknown;
        if (state_text == "normal") { state = analytics::PvSuppressionState::normal; }
        else if (state_text == "curtailed") { state = analytics::PvSuppressionState::curtailed; }
        else if (state_text == "maintenance") { state = analytics::PvSuppressionState::maintenance; }
        else if (state_text != "unknown") { return false; }
        domain::DeviceSnapshotBinding binding{capture.runtime_epoch, device_id, capture.config_revision, 1};
        for (const auto& device : capture.devices) {
            if (device.binding.device_id == device_id) { binding = device.binding; break; }
        }
        std::erase_if(suppressions, [&](const auto& item) { return item.binding.device_id == device_id; });
        if (state != analytics::PvSuppressionState::unknown) {
            suppressions.push_back({state, binding, capture.captured_at,
                capture.captured_at + std::chrono::milliseconds{ttl_ms}});
        }
        return true;
    }

    Json evaluate(const runtime::DevicePolling::SnapshotCapture& capture) const {
        analytics::PvDeviationPolicy effective = policy;
        effective.max_age = capture.max_age;
        effective.max_sample_skew = capture.max_skew;
        std::vector<analytics::PvInverterInput> inputs;
        inputs.reserve(entries.size());
        for (const auto& entry : entries) {
            analytics::PvInverterInput item;
            item.metadata = {entry.device_id, entry.group_id, entry.installed_dc_kwp};
            item.expected_binding = {capture.runtime_epoch, entry.device_id, capture.config_revision, 1};
            for (const auto& device : capture.devices) {
                if (device.binding.device_id == entry.device_id && device.role == northbound::EvnSourceRole::pv) {
                    item.expected_binding = device.binding;
                    item.power_point = device.power_point;
                    item.power_inverted = device.inverted;
                    item.snapshot = device.snapshot.get();
                    break;
                }
            }
            for (const auto& supp : suppressions) {
                if (supp.binding.device_id == entry.device_id) { item.suppression = supp; break; }
            }
            inputs.push_back(item);
        }
        const auto report = analytics::evaluate_pv_deviation({capture.runtime_epoch, capture.config_revision},
            capture.captured_at, effective, inputs);
        Json rows = Json::array();
        for (const auto& row : report.assessments) {
            Json out{{"device_id", row.device_id}, {"group_id", row.group_id},
                {"installed_dc_kwp", row.installed_dc_kwp}, {"status", analytics::to_string(row.status)},
                {"reason", analytics::to_string(row.reason)}, {"valid_peer_count", row.valid_peer_count},
                {"sequence", row.snapshot_sequence}};
            if (row.active_power_kw) { out["active_power_kw"] = *row.active_power_kw; }
            else { out["active_power_kw"] = nullptr; }
            if (row.normalized_ratio_kw_per_kwp) { out["ratio"] = *row.normalized_ratio_kw_per_kwp; }
            else { out["ratio"] = nullptr; }
            if (row.peer_reference_ratio_kw_per_kwp) { out["reference"] = *row.peer_reference_ratio_kw_per_kwp; }
            else { out["reference"] = nullptr; }
            if (row.relative_deviation) { out["relative_deviation"] = *row.relative_deviation; }
            else { out["relative_deviation"] = nullptr; }
            rows.push_back(std::move(out));
        }
        std::string epoch_hex;
        epoch_hex.reserve(32);
        constexpr char hex[] = "0123456789abcdef";
        for (const auto byte : report.scope.runtime_epoch.bytes) {
            epoch_hex.push_back(hex[byte >> 4U]);
            epoch_hex.push_back(hex[byte & 0x0fU]);
        }
        Json out{{"event", "pv_analytics"},
            {"runtime_epoch", std::move(epoch_hex)},
            {"config_revision", report.scope.config_revision},
            {"capture_ns", std::chrono::duration_cast<std::chrono::nanoseconds>(
                report.evaluated_at.time_since_epoch()).count()},
            {"assessments", std::move(rows)}};
        if (report.error) { out["error"] = analytics::to_string(*report.error); }
        else { out["error"] = nullptr; }
        return out;
    }
};
#endif
}
int main(int argc, char** argv) {
    ::umask(0177); // Bootstrap before any Runtime/ZeroMQ thread; never changed later.
    try {
        if (argc == 3 && std::string_view(argv[1]) == "keys") {
            for (auto name : {"server", "allowed", "denied", "unknown", "wrong-server"}) { ipc::create_lab_keypair(argv[2], name); }
            emit({{"event", "keys_created"}}); return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "telemetry-key") {
            ipc::create_lab_keypair(argv[2], "connector");
            emit({{"event", "keys_created"}}); return 0;
        }
        bool polling_enabled = false;
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
        polling_enabled = argc == 5 && std::string_view(argv[1]) == "serve-256mib-polling";
#endif
        const bool telemetry_enabled = argc == 5 && (std::string_view(argv[1]) == "serve-256mib-telemetry" || polling_enabled);
        const bool low_memory = argc == 5 && (std::string_view(argv[1]) == "serve-256mib" || telemetry_enabled);
        if (argc == 5 && (std::string_view(argv[1]) == "serve" || low_memory)) {
            const std::filesystem::path directory(argv[2]), keys(argv[3]);
            runtime::LabRuntimePolicy policy;
            if (low_memory) { policy.hardware_capacity = config::HardwareCapacityProfile::low_memory_256_mib; }
            runtime::LabRuntime runtime(policy);
            runtime::EvnTelemetrySlot telemetry;
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
            std::unique_ptr<runtime::DevicePolling> polling;
            PvAnalyticsLabState pv_analytics;
#endif
            auto clock = std::make_shared<LabClock>();
            ipc::QueryServerOptions options; options.endpoint_directory = directory; options.secret_key_file = keys / "server.secret";
            if (low_memory) { options.resource_profile = ipc::ResourceProfile::low_memory_256_mib; }
            options.peers = {{keys / "allowed.public", "lab-reader", true}, {keys / "denied.public", "lab-denied", false}};
            options.runtime = {[&] { return runtime.view(); }, [&] { return runtime.diagnostics(); }}; options.clock = clock;
            if (telemetry_enabled) {
                options.peers.push_back({keys / "connector.public", "connector", false, true});
                options.runtime.telemetry = [&] { return telemetry.read(); };
            }
            ipc::QueryServer server(std::move(options)); server.start(); emit({{"event", "listening"}});
            bool running = false; std::string input;
            for (;;) {
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
                if (polling) { (void)polling->capture(telemetry); }
#endif
                pollfd fd{STDIN_FILENO, POLLIN, 0}; const auto count = ::poll(&fd, 1, 50);
                if (count < 0) { break; }
                if (!count) { continue; }
                char buffer[256]; const auto bytes = ::read(STDIN_FILENO, buffer, sizeof(buffer));
                if (bytes <= 0) { break; }
                input.append(buffer, static_cast<std::size_t>(bytes));
                if (input.size() > (telemetry_enabled ? 4096U : 1024U)) { throw std::runtime_error("lab_input_limit"); }
                std::size_t newline{}; bool quit = false;
                while ((newline = input.find('\n')) != std::string::npos) {
                    const auto command = input.substr(0, newline); input.erase(0, newline + 1);
                    if (command == "start" && !running) { const auto result = runtime.start(argv[4]); running = result.started; emit({{"event", "runtime_started"}, {"started", running}}); }
                    else if (command == "stats") {
                        auto data = metrics(server.metrics()); data["runtime_running"] = runtime.lifecycle() == domain::RuntimeLifecycle::running;
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
                        if (polling) {
                            const auto report = polling->report();
                            data["polling"] = {{"devices", report.devices}, {"reads", report.reads},
                                {"unsuccessful_reads", report.unsuccessful_reads}, {"identity_rejections", report.identity_rejections},
                                {"captures", report.captures}, {"failed", report.failed}};
                        }
#endif
                        emit(std::move(data));
                    }
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
                    else if (polling_enabled && running && !polling && command.starts_with("polling-start ")) {
                        bool started = false;
                        try {
                            const auto view = runtime.view();
                            if (view) {
                                polling = std::make_unique<runtime::DevicePolling>(view->registry().profile(), view->registry().version().epoch,
                                    command.substr(14));
                                started = true;
                            }
                        } catch (const std::exception&) {}
                        emit({{"event", "polling_started"}, {"started", started}});
                    }
                    else if (polling_enabled && running && polling && command.starts_with("pv-analytics-load ")) {
                        bool loaded = false;
                        try { loaded = pv_analytics.load_file(command.substr(18)); } catch (const std::exception&) {}
                        emit({{"event", "pv_analytics_loaded"}, {"loaded", loaded}, {"devices", pv_analytics.entries.size()}});
                    }
                    else if (polling_enabled && running && polling && command.starts_with("pv-suppression ")) {
                        bool updated = false;
                        try {
                            updated = pv_analytics.set_suppression(Json::parse(std::string_view(command).substr(15)),
                                polling->lab_snapshot_capture());
                        } catch (const std::exception&) {}
                        emit({{"event", "pv_suppression_set"}, {"updated", updated}});
                    }
                    else if (polling_enabled && running && polling && pv_analytics.loaded && command == "pv-analytics-eval") {
                        emit(pv_analytics.evaluate(polling->lab_snapshot_capture()));
                    }
#endif
                    else if (command == "stop-ipc") { server.stop(); emit(metrics(server.metrics())); }
                    else if (command == "clock-fault") { clock->fault = true; emit({{"event", "clock_fault_injected"}}); }
                    else if (telemetry_enabled && !polling_enabled && running && command.starts_with("telemetry ")) {
                        bool published = false;
                        try {
                            auto sample = ipc::development::read_projection(Json::parse(std::string_view(command).substr(10)));
                            if (const auto view = runtime.view()) {
                                sample.capture.scope.runtime_epoch = view->registry().version().epoch;
                                published = telemetry.publish(std::move(sample));
                            }
                        } catch (const Json::exception&) {
                        } catch (const std::invalid_argument&) {
                        }
                        emit({{"event", "telemetry_offered"}, {"published", published}});
                    }
                    else if (command == "quit") { quit = true; break; }
                    else { emit({{"event", "invalid_command"}}); }
                }
                if (quit) { break; }
            }
#ifdef SBK_EDGE_RUNTIME_POLLING_LAB
            telemetry.clear();
            polling.reset();
#endif
            server.stop(); const bool stopped = runtime.stop(); auto final = metrics(server.metrics()); final["event"] = "stopped";
            final["runtime_stopped"] = stopped; emit(std::move(final)); return 0;
        }
        if (argc == 5 && std::string_view(argv[1]) == "watch") {
            const std::filesystem::path keys(argv[3]); const std::string name(argv[4]);
            if (name != "allowed" && name != "denied" && name != "unknown") { throw std::runtime_error("lab_key_name"); }
            auto clock = std::make_shared<LabClock>();
            ipc::QueryClientOptions options{argv[2], keys / (name + ".secret"), keys / (name + ".public"), keys / "server.public", clock, true};
            ipc::QueryClient client(std::move(options)); emit({{"event", "watching"}}); std::string input;
            bool quit = false;
            while (!quit) {
                pollfd fd{STDIN_FILENO, POLLIN, 0}; const auto count = ::poll(&fd, 1, 50);
                if (count < 0) { break; } if (!count) { continue; }
                char buffer[256]; const auto bytes = ::read(STDIN_FILENO, buffer, sizeof(buffer)); if (bytes <= 0) { break; }
                input.append(buffer, static_cast<std::size_t>(bytes)); if (input.size() > 1024) { throw std::runtime_error("lab_input_limit"); }
                std::size_t newline{};
                while ((newline = input.find('\n')) != std::string::npos) {
                    const auto command = input.substr(0, newline); input.erase(0, newline + 1);
                    if (command == "stats") { emit(consumer_stats(client)); }
                    else if (command == "clock-fault") { clock->fault = true; emit({{"event", "clock_fault_injected"}}); }
                    else if (command == "quit") { quit = true; break; }
                    else { emit({{"event", "invalid_command"}}); }
                }
            }
            client.stop(); auto final = consumer_stats(client); final["event"] = "consumer_stopped"; emit(std::move(final)); return 0;
        }
        const std::string_view query_mode = argc == 8 ? argv[1] : "";
        if (query_mode == "query" || query_mode == "query-linux" || query_mode == "query-production" ||
            query_mode == "query-production-uart") {
            const std::filesystem::path keys(argv[3]); const std::string name(argv[4]);
            if (name != "allowed" && name != "denied" && name != "unknown") { throw std::runtime_error("lab_key_name"); }
            const std::string pin(argv[7]); if (pin != "server" && pin != "wrong-server") { throw std::runtime_error("lab_pin_name"); }
            ipc::QueryClientOptions options{argv[2], keys / (name + ".secret"), keys / (name + ".public"), keys / (pin + ".public"), {}};
            options.require_linux_ports = query_mode == "query-linux";
            options.require_production_uart = query_mode == "query-production-uart";
            options.require_production_ports = options.require_production_uart || query_mode == "query-production";
            ipc::QueryClient client(std::move(options));
            const auto timeout = std::stoi(argv[6]); if (timeout < 1 || timeout > 5000) { throw std::runtime_error("lab_timeout"); }
            const auto query = std::string_view(argv[5]) == "snapshot" ? ipc::Query::snapshot : ipc::Query::service_status;
            const auto answer = client.query(query, std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout));
            Json out{{"event", "reply"}};
            if (answer.failure) { out["failure"] = static_cast<int>(*answer.failure); }
            if (answer.message) {
                if (const auto* error = std::get_if<ipc::ErrorPayload>(&answer.message->payload)) { out["error"] = ipc::error_reason(*error); }
                else if (const auto* snapshot = std::get_if<ipc::Snapshot>(&answer.message->payload)) {
                    out["kind"] = "snapshot"; out["resources"] = snapshot->resources.size(); out["sequence"] = answer.message->header.sequence;
                    out["status_revision"] = snapshot->status_revision; out["simulated"] = snapshot->provenance.simulated;
                    out["ready_for_control"] = snapshot->provenance.ready_for_control;
                    if (query_mode != "query") {
                        out["minor"] = answer.message->header.minor;
                        out["production_ports"] = snapshot->production_ports;
                    }
                } else { out["kind"] = "service_status"; }
            }
            emit(std::move(out)); return answer.successful() ? 0 : 2;
        }
        emit({{"error", "lab_usage"}}); return 1;
    } catch (...) { emit({{"error", "lab_failure"}}); return 1; }
}
