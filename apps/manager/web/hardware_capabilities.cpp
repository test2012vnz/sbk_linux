#include <sbk_edge/manager/web/hardware_capabilities.hpp>
#include <sbk_edge/ipc/time.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace sbk::edge::manager::web {
namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;
using namespace domain;

template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15U]);
    }
    return result;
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
const char* resolution_name(ResolutionOutcome value) {
    switch (value) {
        case ResolutionOutcome::resolved: return "resolved";
        case ResolutionOutcome::unresolved: return "unresolved";
        case ResolutionOutcome::not_declared: return "not_declared";
    }
    return "unknown";
}
Json reason_json(std::optional<ResourceErrorCode> reason) {
    return reason ? Json(resource_error_code_name(*reason)) : Json(nullptr);
}
bool same_stream(const ipc::Message& a, const ipc::Message& b) {
    return a.header.server_instance == b.header.server_instance && a.header.host_boot == b.header.host_boot &&
        a.header.clock == b.header.clock && std::get<ipc::Snapshot>(a.payload).view == std::get<ipc::Snapshot>(b.payload).view;
}
bool monotonic_sample(const ipc::Message& old, const ipc::Message& next) {
    if (!same_stream(old, next)) { return true; }
    if (next.header.sequence < old.header.sequence || next.header.sampled_ns < old.header.sampled_ns ||
        std::get<ipc::Snapshot>(next.payload).status_revision < std::get<ipc::Snapshot>(old.payload).status_revision) { return false; }
    return next.header.sequence != old.header.sequence ||
        (next.header.sampled_ns == old.header.sampled_ns && next.payload == old.payload);
}
}

CapabilitiesSource capabilities_source(const ipc::QueryClientOptions& options) noexcept {
    if (options.require_production_uart) { return CapabilitiesSource::production_uart; }
    if (options.require_production_ports) { return CapabilitiesSource::production_runtime; }
    return options.require_linux_ports ? CapabilitiesSource::linux_observer : CapabilitiesSource::simulated;
}

CapabilitiesResponse capabilities_unavailable(const char* reason, CapabilitiesSource source) {
    return {503, Json{{"schema_version", static_cast<int>(source)}, {"state", "unavailable"}, {"snapshot", nullptr},
        {"error", {{"code", reason}}}}.dump()};
}

CapabilitiesResponse project_capabilities(const ipc::Message& message,
    const platform::linux::HostClockSample& now, ipc::ResourceProfile profile, CapabilitiesSource source) {
    const bool linux_ports = source == CapabilitiesSource::linux_observer;
    const bool uart_mode = source == CapabilitiesSource::production_uart;
    const bool production = source == CapabilitiesSource::production_runtime || uart_mode;
    const auto unavailable = [source](const char* reason) { return capabilities_unavailable(reason, source); };
    const auto* snapshot = std::get_if<ipc::Snapshot>(&message.payload);
    if (!snapshot || snapshot->linux_observer != linux_ports || snapshot->production_ports != production ||
        (production && message.header.minor != (uart_mode ? 4 : 3)) ||
        ipc::validate_message(message, ipc::Channel::rpc_reply)) {
        return unavailable("upstream_invalid");
    }
    const auto& header = message.header;
    if (header.clock.mode != ipc::ClockMode::time_namespace || header.host_boot != now.boot ||
        header.clock.namespace_device != now.namespace_device || header.clock.namespace_inode != now.namespace_inode ||
        now.monotonic_before_ns < 0 || now.monotonic_after_ns < now.monotonic_before_ns ||
        now.monotonic_after_ns - now.monotonic_before_ns > ipc::limits::bracket_ns) {
        return unavailable("clock_unavailable");
    }
    const auto stamp = now.monotonic_after_ns;
    const auto age = ipc::effective_age(snapshot->snapshot_age_ns, header.sampled_ns, stamp);
    if (!age.successful()) { return unavailable("upstream_invalid"); }
    if (*age.value > snapshot->snapshot_max_age_ns) { return unavailable("snapshot_stale"); }
    Json ports = Json::array();
    for (const auto& resource : snapshot->resources) {
        if (resource.key.kind != ResourceKind::rs485 && resource.key.kind != ResourceKind::ethernet) { continue; }
        const auto observation = ipc::effective_age(resource.observation_age_ns, header.sampled_ns, stamp);
        if (!observation.successful()) { return unavailable("upstream_invalid"); }
        Json progress = nullptr;
        bool progress_current = false;
        if (resource.last_progress_age_ns) {
            const auto value = ipc::effective_age(*resource.last_progress_age_ns, header.sampled_ns, stamp);
            if (!value.successful()) { return unavailable("upstream_invalid"); }
            progress = std::to_string(*value.value);
            progress_current = *value.value <= snapshot->resource_max_age_ns;
        }
        const bool current = *observation.value <= snapshot->resource_max_age_ns;
        const bool available = current && resource.availability == Availability::available;
        const bool usable = production ? available && progress_current &&
            (resource.admin_up.has_value() || (uart_mode && resource.node_present == true)) :
            linux_ports ? available : ipc::resource_usable(*snapshot, resource, header.sampled_ns, stamp);
        Json port{{"kind", resource.key.kind == ResourceKind::rs485 ? "rs485" : "ethernet"},
            {"id", resource.key.id}, {"required", resource.required},
            {"resolution", resolution_name(resource.resolution)}, {"resolution_reason", reason_json(resource.resolution_reason)},
            {"availability", availability_name(resource.availability)}, {"health", health_name(resource.health)},
            {"status_reason", reason_json(resource.status_reason)}, {"observation_age_ns", std::to_string(*observation.value)},
            {"last_progress_age_ns", std::move(progress)}, {"status_usable", usable}};
        if (linux_ports || production) {
            const auto carrier = resource.observed_carrier.value_or(LinkState::unknown);
            port["admin_up"] = (production ? usable : current) && resource.admin_up ? Json(*resource.admin_up) : Json(nullptr);
            port["carrier"] = usable && carrier == LinkState::up ? "up" : usable && carrier == LinkState::down ? "down" : "unknown";
            if (production) { port["identity_verified"] = usable; }
            if (!production || uart_mode) {
                port["node_present"] = current && resource.node_present &&
                    (*resource.node_present ? (!uart_mode || usable) : true) ? Json(*resource.node_present) : Json(nullptr);
            }
        }
        ports.push_back(std::move(port));
    }
    std::sort(ports.begin(), ports.end(), [](const auto& a, const auto& b) {
        return std::pair{a.at("kind"), a.at("id")} < std::pair{b.at("kind"), b.at("id")};
    });
    const auto& view = snapshot->view;
    Json data{{"source", uart_mode ? "production_uart" : production ? "production_runtime" :
                        linux_ports ? "linux_observer" : "runtime_ipc"},
        {"identity", {{"host_boot", hex(header.host_boot)}, {"server_instance", hex(*header.server_instance)},
            {"runtime_epoch", hex(view.epoch)}, {"generation", std::to_string(view.generation)}, {"profile_hash", hex(view.profile_hash)}}},
        {"sequence", std::to_string(*header.sequence)}, {"status_revision", std::to_string(snapshot->status_revision)},
        {"profile", {{"id", snapshot->profile_id}, {"revision", snapshot->profile_revision}, {"schema_version", snapshot->profile_schema_version}}},
        {"lifecycle", lifecycle_name(snapshot->lifecycle)}, {"age_ns", std::to_string(*age.value)},
        {"max_age_ns", std::to_string(snapshot->snapshot_max_age_ns)}, {"resource_max_age_ns", std::to_string(snapshot->resource_max_age_ns)},
        {"provenance", {{"simulated", snapshot->provenance.simulated}, {"resources_verified", snapshot->provenance.resources_verified},
            {"ready_for_control", snapshot->provenance.ready_for_control}}}, {"ports", std::move(ports)}};
    auto body = Json{{"schema_version", static_cast<int>(source)}, {"state", "snapshot"}, {"snapshot", std::move(data)}, {"error", nullptr}}.dump();
    const std::size_t cap = profile == ipc::ResourceProfile::low_memory_256_mib ? 32U * 1024U : 128U * 1024U;
    if (body.size() > cap) { return unavailable("response_limit"); }
    return {200, std::move(body)};
}

class HardwareCapabilities::Impl {
public:
    struct State { std::shared_ptr<const ipc::Message> sample; const char* error{"runtime_unavailable"}; };
    ipc::QueryClientOptions options;
    std::shared_ptr<const platform::linux::HostClockSource> clock;
    ipc::ClockGuard guard;
    std::mutex clock_mutex, stop_mutex, wait_mutex;
    std::condition_variable wake;
    std::atomic<bool> stopped{false}, clock_failed{false};
    std::atomic<std::shared_ptr<const State>> state{std::make_shared<const State>()};
    std::unique_ptr<ipc::QueryClient> client;
    std::jthread worker;

    explicit Impl(ipc::QueryClientOptions value) : options(std::move(value)),
        clock(options.clock ? options.clock : std::make_shared<platform::linux::LinuxHostClock>()) {
        if (options.status_subscription) { throw std::invalid_argument("capabilities_requires_query_only"); }
        options.clock = clock;
        if (!stamp()) { throw std::runtime_error("capabilities_clock_unavailable"); }
        client = std::make_unique<ipc::QueryClient>(options);
        worker = std::jthread([this](std::stop_token stop) { run(stop); });
    }
    ~Impl() { stop(); }
    std::optional<platform::linux::HostClockSample> stamp() {
        const auto sample = clock->sample();
        std::lock_guard lock(clock_mutex);
        if (clock_failed || !sample || guard.observe({sample->monotonic_before_ns, sample->boottime_ns, sample->monotonic_after_ns})) {
            clock_failed = true;
            return {};
        }
        return sample;
    }
    void unavailable(const char* reason) { state.store(std::make_shared<const State>(State{{}, reason})); }
    CapabilitiesResponse read() {
        const auto failure = [this](const char* reason) { return capabilities_unavailable(reason, capabilities_source(options)); };
        if (stopped) { return failure("shutting_down"); }
        const auto sample = stamp();
        if (!sample) { return failure("clock_unavailable"); }
        const auto current = state.load();
        if (!current) { return failure("shutting_down"); }
        if (!current->sample) { return failure(current->error); }
        return project_capabilities(*current->sample, *sample, options.resource_profile, capabilities_source(options));
    }
    void run(std::stop_token stop) noexcept {
        try {
            unsigned failures = 0;
            std::shared_ptr<const ipc::Message> previous;
            while (!stop.stop_requested() && !stopped) {
                auto answer = client->query(ipc::Query::snapshot, std::chrono::steady_clock::now() + 350ms);
                if (stop.stop_requested() || stopped) { break; }
                const auto now = stamp();
                const bool snapshot = answer.successful() && std::holds_alternative<ipc::Snapshot>(answer.message->payload);
                if (!now) { unavailable("clock_unavailable"); break; }
                if (snapshot) {
                    const auto projected = project_capabilities(*answer.message, *now, options.resource_profile,
                                                                capabilities_source(options));
                    if (projected.status == 200 && (!previous || monotonic_sample(*previous, *answer.message))) {
                        previous = std::make_shared<const ipc::Message>(std::move(*answer.message));
                        state.store(std::make_shared<const State>(State{previous, nullptr}));
                        failures = 0;
                    } else {
                        if (projected.status == 200) { unavailable("upstream_invalid"); }
                        else if (!options.require_linux_ports || !previous ||
                                 !same_stream(*previous, *answer.message)) { unavailable("runtime_unavailable"); }
                        failures = std::min(failures + 1, 4U);
                    }
                } else {
                    if ((!options.require_linux_ports && !options.require_production_ports) || !previous ||
                        answer.failure == ipc::QueryFailure::protocol_error ||
                        (answer.successful() && !std::holds_alternative<ipc::Snapshot>(answer.message->payload))) {
                        unavailable(answer.failure == ipc::QueryFailure::protocol_error ? "upstream_invalid" : "runtime_unavailable");
                    }
                    failures = std::min(failures + 1, 4U);
                }
                const auto delay = failures == 0 ? 250ms : std::min(5000ms, 1000ms * (1U << (failures - 1)));
                std::unique_lock lock(wait_mutex);
                wake.wait_for(lock, delay, [&] { return stopped.load(); });
            }
        } catch (...) { unavailable("internal_error"); }
    }
    void stop() noexcept {
        std::lock_guard lock(stop_mutex);
        if (stopped.exchange(true)) { return; }
        state.store(nullptr);
        worker.request_stop();
        wake.notify_all();
        client->stop();
        if (worker.joinable()) { worker.join(); }
    }
};

HardwareCapabilities::HardwareCapabilities(ipc::QueryClientOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
HardwareCapabilities::~HardwareCapabilities() = default;
CapabilitiesResponse HardwareCapabilities::read() { return impl_->read(); }
void HardwareCapabilities::stop() noexcept { impl_->stop(); }
}  // namespace sbk::edge::manager::web
