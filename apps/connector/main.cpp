#include <sbk_edge/iec104/evn_archive_worker.hpp>
#include <sbk_edge/iec104/evn_listener.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/development/evn_fixture_json.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/config/startup_metadata.hpp>
#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/northbound/telemetry_health.hpp>
#include "time_client.hpp"
#ifdef SBK_EDGE_ENABLE_MQTT_DELIVERY
#include "mqtt_delivery.hpp"
#endif

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/timex.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <string_view>

namespace {

using namespace sbk::edge;
using namespace std::chrono;
using Json = nlohmann::json;
using Clock = steady_clock;
using Utc = std::optional<std::uint64_t>;
using platform::linux::BoundedStdout;
using platform::linux::ProcessSignalBridge;

constexpr std::size_t max_config_bytes = 8192;
class LinuxArchiveLineageSource final : public iec104::ArchiveLineageSource {
public:
    std::optional<iec104::ArchiveLineageId> create() override {
        platform::linux::LinuxRuntimeEpochProvider source; platform::SteadyClock clock;
        const auto epoch = source.create({clock, clock.now() + std::chrono::milliseconds(100), {}});
        return epoch.successful() ? std::optional(epoch.epoch->bytes) : std::nullopt;
    }
};
Json lineage_report(const std::optional<iec104::ArchiveLineage>& value) {
    if (!value) { return nullptr; }
    return {{"format", value->format}, {"branch", ipc::development::health_identity(value->branch)},
        {"origin", value->origin == iec104::ArchiveLineageOrigin::created ? "created" : "adopted"},
        {"operation", value->origin == iec104::ArchiveLineageOrigin::adopted ? Json(ipc::development::health_identity(value->operation)) : Json(nullptr)}};
}
constexpr std::size_t max_frame_bytes = 4096;
constexpr auto utc_start = 946'684'800'000ULL;  // 2000-01-01 UTC
constexpr auto utc_end = 4'102'444'800'000ULL;   // 2100-01-01 UTC
constexpr auto ipc_retry_delay = milliseconds(250);
constexpr unsigned ipc_retry_limit = 4;

using ipc::development::identity;
using ipc::development::integer;
using ipc::development::require;
using ipc::development::read_projection;

bool on_interface(std::string_view name, std::string_view host, bool fixture) {
    if (name.empty() || name.size() >= IFNAMSIZ || host.size() >= INET_ADDRSTRLEN || host.find('\0') != host.npos) { return false; }
    in_addr expected{};
    if (::inet_pton(AF_INET, std::string(host).c_str(), &expected) != 1 || expected.s_addr == INADDR_ANY) { return false; }
    ifaddrs* list{};
    if (::getifaddrs(&list) != 0) { return false; }
    const std::unique_ptr<ifaddrs, decltype(&::freeifaddrs)> addresses{list, ::freeifaddrs};
    for (auto* item = list; item; item = item->ifa_next) {
        if (!item->ifa_addr || item->ifa_addr->sa_family != AF_INET || name != item->ifa_name ||
            (item->ifa_flags & IFF_UP) == 0 || (!fixture && (item->ifa_flags & IFF_LOOPBACK) != 0)) { continue; }
        if (reinterpret_cast<const sockaddr_in*>(item->ifa_addr)->sin_addr.s_addr == expected.s_addr) { return true; }
    }
    return false;
}

bool kernel_utc_synchronized() noexcept {
    timex status{};
    const auto result = ::adjtimex(&status);
    return result >= TIME_OK && result < TIME_ERROR && !(status.status & (STA_UNSYNC | STA_CLOCKERR));
}

iec104::UtcSource utc_source(Utc fixture, const std::atomic_bool& synchronized) {
    if (fixture) {
        return [epoch = *fixture, start = Clock::now()]() noexcept -> Utc {
            const auto elapsed = static_cast<std::uint64_t>(duration_cast<milliseconds>(Clock::now() - start).count());
            return elapsed < utc_end - epoch ? Utc{epoch + elapsed} : std::nullopt;
        };
    }
    return [&synchronized]() noexcept -> Utc {
        if (!synchronized.load()) { return {}; }
        const auto elapsed = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        if (elapsed < static_cast<std::int64_t>(utc_start) || elapsed >= static_cast<std::int64_t>(utc_end)) { return {}; }
        return static_cast<std::uint64_t>(elapsed);
    };
}

class FixtureClock final : public platform::linux::HostClockSource {
public:
    enum class Mode { normal, unavailable, different_namespace };
    std::atomic<Mode> mode{Mode::normal};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        const auto state = mode.load();
        if (state == Mode::unavailable) { return {}; }
        auto value = native_.sample();
        if (value && state == Mode::different_namespace) { value->namespace_inode ^= 1U; }
        return value;
    }
private:
    platform::linux::LinuxHostClock native_;
};

class RuntimeTelemetry final {
public:
    explicit RuntimeTelemetry(const Json& settings, std::shared_ptr<const platform::linux::HostClockSource> source)
        : clock_(std::make_shared<connector::TimeClock>(std::move(source))), options_(options(settings, clock_)),
          client_(std::make_unique<ipc::QueryClient>(options_)) {}

    bool poll(iec104::EvnListener& listener) {
        if (client_) {
            const auto status = client_->status_metrics();
            if (status.failed || status.stopped) { return retire(listener); }
        }
        const auto now = Clock::now();
        if (now < next_) { return true; }
        if (!client_) {
            ++retries_; ++restarts;
            try { client_ = std::make_unique<ipc::QueryClient>(options_); }
            catch (const std::exception&) { return retire(listener); }
        }
        const auto response = client_->query(ipc::Query::telemetry_snapshot, Clock::now() + milliseconds(350));
        next_ = Clock::now() + ipc_retry_delay;
        if (response.failure == ipc::QueryFailure::protocol_error || response.failure == ipc::QueryFailure::clock_failed ||
            response.failure == ipc::QueryFailure::stopped || client_->status_metrics().failed) { return retire(listener); }
        if (!response.successful()) { query_ok = false; ++unavailable; return true; }
        const auto* sample = std::get_if<ipc::TelemetrySnapshot>(&response.message->payload);
        if (!sample) {
            query_ok = false;
            const auto* error = std::get_if<ipc::ErrorPayload>(&response.message->payload);
            if (error && error->code == ipc::ErrorCode::view_unavailable) { listener.clear_snapshot(); current.reset(); }
            ++unavailable;
            return true;
        }
        query_ok = true; last_response = Clock::now();
        if (latest && !northbound::newer_evn_capture(sample->capture, *latest)) { return true; }
        if (latest && sample->capture.scope.runtime_epoch != latest->scope.runtime_epoch) { ++epoch_changes; }
        listener.publish(*sample);
        current = *sample;
        latest = sample->capture;
        retries_ = 0;
        ++updates;
        return true;
    }

    std::optional<northbound::EvnCapture> latest;
    std::optional<northbound::EvnProjection> current;
    Clock::time_point last_response{};
    bool query_ok{};
    std::uint64_t updates{}, unavailable{}, epoch_changes{}, restarts{};
    [[nodiscard]] bool restart_pending() const noexcept { return !client_; }

private:
    bool retire(iec104::EvnListener& listener) {
        listener.clear_snapshot();
        current.reset();
        query_ok = false;
        ++unavailable;
        client_.reset();
        if (clock_->failure() != ipc::ClockFailure::none || retries_ >= ipc_retry_limit) { return false; }
        next_ = Clock::now() + ipc_retry_delay * (1U << retries_);
        return true;
    }
    static ipc::QueryClientOptions options(const Json& settings, std::shared_ptr<const connector::TimeClock> clock) {
        const auto path = [&](std::string_view name) {
            const auto value = std::filesystem::path(settings.at(name).get<std::string>());
            require(value.is_absolute() && value.native().find('\0') == std::string::npos);
            return value;
        };
        return {path("endpoint_directory"), path("secret_key_file"), path("public_key_file"), path("server_key_file"),
            std::move(clock), false, ipc::ResourceProfile::low_memory_256_mib, true};
    }
    const std::shared_ptr<const connector::TimeClock> clock_;
    const ipc::QueryClientOptions options_;
    std::unique_ptr<ipc::QueryClient> client_;
    Clock::time_point next_{};
    unsigned retries_{};
};

bool emit(BoundedStdout& output, const Json& value) { return output.write_line(value.dump()); }

#ifdef SBK_EDGE_ENABLE_MQTT_DELIVERY
std::unique_ptr<connector::MqttDelivery> mqtt_delivery(const Json& settings) {
    require(settings.is_object() && settings.size() == 2);
    const auto& volume = settings.at("sd_data");
    const auto& destinations = settings.at("destinations");
    require(volume.is_object() && volume.size() == 2 && destinations.is_array() &&
        !destinations.empty() && destinations.size() <= 4);
    const platform::linux::VolumeLocation sd{volume.at("mount").get<std::string>(), volume.at("device").get<std::string>()};
    require(sd.mount != "/data");
    std::vector<connector::MqttDestination> values;
    values.reserve(destinations.size());
    for (const auto& item : destinations) {
        require(item.is_object() && item.size() == 9);
        mqtt::ClientConfig client{item.at("host").get<std::string>(),
            static_cast<std::uint16_t>(integer(item.at("port"), 1, UINT16_MAX)),
            item.at("client_id").get<std::string>(), item.at("ca_file").get<std::string>(),
            item.at("certificate_file").get<std::string>(), item.at("key_file").get<std::string>()};
        values.push_back({item.at("id").get<std::string>(), item.at("topic").get<std::string>(), std::move(client),
            static_cast<std::uint32_t>(integer(item.at("period_seconds"), 1, 3600))});
    }
    return std::make_unique<connector::MqttDelivery>(sd, std::move(values));
}
#endif

class ConnectorHealth final {
public:
    ConnectorHealth(bool enabled, iec104::EvnArchiveStation station, std::string profile, connector::TimeClient* time = nullptr)
        : enabled_(enabled), time_(time), station_(station), profile_(std::move(profile)) {}
    bool report(BoundedStdout& output, RuntimeTelemetry* telemetry, const iec104::EvnArchiveWorker& archive,
        const iec104::UtcSource& clock) {
        const auto now = Clock::now();
        if (!enabled_ || now < due_) { return true; }
        due_ = now + seconds(1);
        const auto health = northbound::telemetry_health(telemetry && telemetry->current ? &*telemetry->current : nullptr, now);
        const bool connected = telemetry && telemetry->query_ok && telemetry->last_response != Clock::time_point{} && now - telemetry->last_response <= seconds(2);
        std::string generation = "unavailable";
        Json scope_binding = Json::object();
        if (telemetry && telemetry->current) {
            const auto& scope = telemetry->current->capture.scope;
            generation = ipc::development::health_identity(scope.runtime_epoch.bytes) + ":" + std::to_string(scope.site_revision);
            scope_binding = {{"runtime_epoch", ipc::development::health_identity(scope.runtime_epoch.bytes)}, {"revision", scope.site_revision}};
        }
        if (time_) {
            if (const auto stamp = time_->view()) {
                scope_binding["time_epoch"] = stamp->epoch; scope_binding["time_generation"] = stamp->generation;
                generation += ":" + stamp->epoch + ":" + std::to_string(stamp->generation);
            }
        }
        // DB owner has validated the station/schema on open. No cursor, sample
        // or mutable database pointer crosses this health boundary.
        scope_binding["archive_schema"] = 1;
        scope_binding["archive_identity"] = ipc::development::health_identity(station_.identity);
        scope_binding["archive_address"] = station_.common_address;
        scope_binding["archive_profile"] = profile_;
        return emit(output, ipc::development::health_report("connector", sequence_, std::move(generation),
            {{"runtime_connected", connected}, {"telemetry_fresh", health.fresh}, {"telemetry_good", health.good},
             {"archive_ready", archive.report().faults == 0}, {"time_ready", clock().has_value()}}, std::move(scope_binding)));
    }
private:
    bool enabled_{};
    connector::TimeClient* time_{};
    iec104::EvnArchiveStation station_;
    std::string profile_;
    std::uint64_t sequence_{};
    Clock::time_point due_{};
};

bool poll_ipc(iec104::EvnListener& listener, BoundedStdout& output, RuntimeTelemetry* telemetry, connector::TimeClient* time) {
    if (time) {
        time->poll();
        if (time->recovery_exhausted()) {
            (void)emit(output, {{"event", "connector_ipc_failed"}, {"channel", "time"}});
            return false;
        }
    }
    if (telemetry && !telemetry->poll(listener)) {
        (void)emit(output, {{"event", "connector_ipc_failed"}, {"channel", "runtime"}, {"restarts", telemetry->restarts}});
        return false;
    }
    return true;
}

bool serve_feed(iec104::EvnListener& listener, const iec104::EvnArchiveWorker& archive, BoundedStdout& output,
    const ProcessSignalBridge& signals, RuntimeTelemetry* telemetry, ConnectorHealth& health, const iec104::UtcSource& clock,
    connector::TimeClient* time, FixtureClock* fixture_clock) {
    std::optional<northbound::EvnCapture> last;
    const auto dispatch = [&](std::string_view line) {
        try {
            const auto request = Json::parse(line);
            const auto mode = request.at("mode").get<std::string_view>();
            if (mode == "time_status") {
                return emit(output, {{"event", "connector_time_status"}, {"status", time ? time->status() : Json(nullptr)},
                    {"catalog", time ? time->archive_status() : Json(nullptr)}});
            }
            if (mode == "runtime_fixture_clock" && fixture_clock) {
                const auto state = request.at("state").get<std::string_view>();
                require(state == "unavailable" || state == "different_namespace" || state == "normal");
                fixture_clock->mode.store(state == "unavailable" ? FixtureClock::Mode::unavailable :
                    state == "different_namespace" ? FixtureClock::Mode::different_namespace : FixtureClock::Mode::normal);
                return emit(output, {{"event", "connector_fixture_clock"}});
            }
            if (mode == "publish") {
                require(telemetry == nullptr);
                const auto snapshot = read_projection(request.at("projection"));
                const auto& view = snapshot.capture;
                require(!last || northbound::newer_evn_capture(view, *last));
                listener.publish(snapshot);
                last = view;
                return emit(output, {{"event", "connector_published"}, {"sequence", view.sequence}});
            }
            if (mode == "iec104_stats") {
                const auto report = listener.report();
                return emit(output, {{"event", "iec104_stats"}, {"opened", report.opened}, {"closed", report.closed},
                    {"activated", report.activated}, {"deactivated", report.deactivated}, {"max_open", report.max_open},
                    {"interrogations", report.interrogations}, {"rejected", report.rejected},
                    {"periodic_batches", report.periodic_batches}, {"skipped_batches", report.skipped_batches},
                    {"ipc_updates", telemetry ? telemetry->updates : 0},
                    {"ipc_sequence", telemetry && telemetry->latest ? telemetry->latest->sequence : 0},
                    {"ipc_epoch_changes", telemetry ? telemetry->epoch_changes : 0},
                    {"ipc_unavailable", telemetry ? telemetry->unavailable : 0},
                    {"ipc_restarts", telemetry ? telemetry->restarts : 0},
                    {"ipc_restart_pending", telemetry && telemetry->restart_pending()}});
            }
            if (mode == "iec104_archive_stats") {
                const auto status = archive.report();
                return emit(output, {{"event", "iec104_archive_stats"}, {"cursor", status.state.cursor},
                    {"last_sequence", status.state.last_sequence}, {"records", status.state.records},
                    {"expired", status.state.expired}, {"faults", status.faults}, {"quota_observed", status.quota_observed},
                    {"record_limit_reached", status.record_limit_reached}, {"lineage", lineage_report(status.lineage)},
                    {"catalog", time ? time->archive_status() : Json(nullptr)}});
            }
        } catch (const Json::exception&) {
            return emit(output, {{"event", "connector_rejected"}});
        } catch (const std::invalid_argument&) {
            return emit(output, {{"event", "connector_rejected"}});
        }
        return emit(output, {{"event", "connector_rejected"}});
    };
    std::array<char, max_frame_bytes> frame{};
    std::array<char, 512> chunk{};
    std::size_t used{};
    while (!signals.cancellation().stop_requested()) {
        if (!poll_ipc(listener, output, telemetry, time)) { return false; }
        if (!health.report(output, telemetry, archive, clock)) { return false; }
        pollfd input{STDIN_FILENO, POLLIN, 0};
        const auto ready = ::poll(&input, 1, time && time->archive_pending() ? 10 : 100);
        if (ready < 0 && errno != EINTR) { return false; }
        if (ready <= 0) { continue; }
        const auto count = ::read(STDIN_FILENO, chunk.data(), chunk.size());
        if (count < 0 && errno == EINTR) { continue; }
        if (count <= 0) { return count == 0 && used == 0; }
        for (const char byte : std::span(chunk).first(static_cast<std::size_t>(count))) {
            if (byte == '\n') {
                const std::string_view line(frame.data(), used);
                if (line == "quit") { return true; }
                if (!dispatch(line)) { return false; }
                used = 0;
            } else {
                if (used == frame.size()) { return false; }
                frame[used++] = byte;
            }
        }
    }
    return signals.error_number() == 0;
}

bool run(const Json& config, const sbk::edge::config::StartupMetadata& startup, bool fixture, bool horus_loopback,
         BoundedStdout& output, ProcessSignalBridge& signals) {
    require(integer(config.at("schema_version"), 1, 1) == 1);
    const auto& listener_config = config.at("iec104");
    const auto& archive_config = listener_config.at("archive");
    auto host = listener_config.at("address").get<std::string>();
    const auto interface = listener_config.at("lan_interface").get<std::string_view>();
    require(!horus_loopback || (interface == "lo" && host == "127.0.0.1" && config.contains("archive_catalog")));
    require(on_interface(interface, host, fixture || horus_loopback));
    const auto profile = listener_config.at("profile").get<std::string_view>();
    require(profile == "evn.legacy-v1" || profile == "evn.2026-v1");
    const iec104::EvnArchiveStation station{identity(archive_config.at("identity")),
        static_cast<std::uint16_t>(integer(listener_config.at("common_address"), 1, UINT16_MAX - 1))};
    const auto offset = static_cast<std::int16_t>(integer(listener_config.at("utc_offset_minutes"), -840, 840));
    const auto path = std::filesystem::path(archive_config.at("path").get<std::string>());
    require(path.is_absolute() && path.native().find('\0') == std::string::npos && iec104::valid_evn_archive_station(station));
    Utc fixture_utc;
    if (config.contains("fixture_utc_ms")) {
        require(fixture);
        fixture_utc = static_cast<std::uint64_t>(integer(config.at("fixture_utc_ms"), utc_start, utc_end - 1));
    }
    std::atomic_bool synchronized{!fixture_utc && kernel_utc_synchronized()};
    const bool publish_archive = config.contains("archive_catalog");
    ipc::ProfileHash catalog_hardware{};
    if (publish_archive) {
        require(config.contains("time_ipc") && config.at("archive_catalog").is_object() && config.at("archive_catalog").size() == 1);
        const auto hardware = config.at("archive_catalog").at("hardware").get<std::string>();
        require(std::filesystem::path(hardware).is_absolute() && hardware.find('\0') == std::string::npos);
        const auto loaded = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(hardware);
        require(loaded.valid());
        require(!horus_loopback || (loaded.profile->inventory().environment == domain::Environment::lab &&
            loaded.profile->inventory().board.update_platform_id == "horus-r1-ota-bench"));
        for (std::size_t i = 0; i < catalog_hardware.size(); ++i) { catalog_hardware[i] = static_cast<std::uint8_t>(std::stoul(loaded.profile->sha256().substr(i * 2, 2), nullptr, 16)); }
    }
    std::optional<connector::TimeClient> time;
    if (config.contains("time_ipc")) { require(!fixture_utc); time.emplace(config.at("time_ipc"), publish_archive); }
    const iec104::UtcSource clock = time ? iec104::UtcSource{[&time] { return time->utc(); }} : utc_source(fixture_utc, synchronized);
    std::optional<RuntimeTelemetry> telemetry;
    std::shared_ptr<FixtureClock> fixture_clock;
    if (config.contains("runtime_ipc")) {
        if (fixture) { fixture_clock = std::make_shared<FixtureClock>(); }
        std::shared_ptr<const platform::linux::HostClockSource> source = fixture_clock;
        if (!source) { source = std::make_shared<platform::linux::LinuxHostClock>(); }
        telemetry.emplace(config.at("runtime_ipc"), std::move(source));
    }
    const auto records = static_cast<std::uint32_t>(integer(archive_config.at("max_records"), 1, 1'000'000));
    const auto pages = static_cast<std::uint32_t>(integer(archive_config.at("max_db_pages"), 16, 65'536));
    const auto retention = static_cast<std::uint64_t>(integer(archive_config.at("retention_ms"), 60'000, 864'000'000));
    const auto port = static_cast<std::uint16_t>(integer(listener_config.at("port"), 1, UINT16_MAX));
    const auto period = milliseconds{integer(listener_config.at("period_ms"), 100, 60'000)};
    const auto clients = static_cast<int>(integer(listener_config.at("max_clients"), 1, iec104::EvnListener::max_slots));
    auto peer = archive_config.at("replay_address").get<std::string>();
    require(!horus_loopback || peer == "127.0.0.1");
    in_addr replay_address{};
    require(peer.find('\0') == std::string::npos && ::inet_pton(AF_INET, peer.c_str(), &replay_address) == 1 &&
        replay_address.s_addr != INADDR_ANY);

    iec104::EvnArchiveWorker::Config worker{path, station, {records, pages}, clock, retention, offset};
    worker.lineage_source = std::make_shared<LinuxArchiveLineageSource>();
    if (publish_archive) { const auto producer = worker.lineage_source->create(); require(producer.has_value()); worker.catalog_producer = *producer; }
    if (archive_config.contains("fixture_capture_ms") || archive_config.contains("fixture_flush_ms")) {
        require(fixture);
        worker.capture_interval = milliseconds{integer(archive_config.at("fixture_capture_ms"), 20, 30'000)};
        worker.flush_interval = milliseconds{integer(archive_config.at("fixture_flush_ms"), 20, 120'000)};
    }
    iec104::EvnArchiveWorker archive(std::move(worker));
    struct DetachArchive { connector::TimeClient* client; ~DetachArchive() { if (client) { client->detach_archive(); } } } publication{time ? &*time : nullptr};
    if (publish_archive) { time->attach_archive(archive, catalog_hardware); }
    iec104::EvnListener listener({std::move(host), port, station.common_address,
        profile == "evn.2026-v1" ? iec104::EvnProfile::evn_2026_v1 : iec104::EvnProfile::legacy_v1,
        offset, period, clients, clock, {}, &archive, std::move(peer)});
    if (!emit(output, {{"event", "connector_ready"}, {"archive_faults", archive.report().faults},
        {"startup", {{"schema_id", startup.schema_id}, {"schema_version", startup.schema_version}, {"sha256", startup.sha256}}}})) { return false; }
    ConnectorHealth health{config.value("health_reporting", false), station, std::string(profile), time ? &*time : nullptr};
    auto* const runtime_client = telemetry ? &*telemetry : nullptr;
    auto* const time_client = time ? &*time : nullptr;
    if (config.contains("mqtt_delivery")) { require(!fixture && runtime_client != nullptr); }
#ifdef SBK_EDGE_ENABLE_MQTT_DELIVERY
    const auto delivery = config.contains("mqtt_delivery") ? mqtt_delivery(config.at("mqtt_delivery")) : nullptr;
    auto mqtt_report_due = Clock::now();
#else
    require(!config.contains("mqtt_delivery"));
#endif
    if (fixture) { return serve_feed(listener, archive, output, signals, runtime_client, health, clock, time_client, fixture_clock.get()); }
    auto clock_due = Clock::now();
    while (!signals.cancellation().stop_requested()) {
        const auto now = Clock::now();
        if (!poll_ipc(listener, output, runtime_client, time_client)) { return false; }
        if (now >= clock_due) { synchronized.store(kernel_utc_synchronized()); clock_due = now + seconds(1); }
#ifdef SBK_EDGE_ENABLE_MQTT_DELIVERY
        if (delivery && runtime_client && runtime_client->current) {
            if (const auto utc = clock()) { delivery->offer(*runtime_client->current, *utc); }
        }
        if (delivery && config.value("health_reporting", false) && now >= mqtt_report_due) {
            const auto status = delivery->status();
            if (!emit(output, {{"event", "mqtt_delivery"}, {"queued", status.queued}, {"broker_acked", status.broker_acked},
                {"unavailable", status.unavailable}, {"full", status.full}, {"dropped", status.dropped}, {"faults", status.faults}})) {
                return false;
            }
            mqtt_report_due = now + seconds(1);
        }
#endif
        if (!health.report(output, telemetry ? &*telemetry : nullptr, archive, clock)) { return false; }
        signals.wait_until(Clock::now() + milliseconds(time && time->archive_pending() ? 10 : 50));
    }
    return signals.error_number() == 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const bool fixture = argc == 3 && std::string_view(argv[2]) == "--fixture-stdin";
        const bool horus_loopback = argc == 3 && std::string_view(argv[2]) == "--horus-ota-loopback";
        require(argc == 2 || fixture || horus_loopback);
        const auto bytes = platform::read_regular_file(argv[1], max_config_bytes);
        require(bytes.successful());
        const auto config = Json::parse(bytes.bytes);
        const auto startup = sbk::edge::config::describe_startup(bytes.bytes, "sbk.connector.run-config",
            static_cast<std::uint32_t>(integer(config.at("schema_version"), 1, 1)));
        require(startup.has_value());
        ProcessSignalBridge signals;
        BoundedStdout output;
        if (!output.ready() || !run(config, *startup, fixture, horus_loopback, output, signals)) { return 1; }
        if (!emit(output, {{"event", "connector_stopped"}}) || !output.finish() || !signals.finish()) { return 1; }
        return 0;
    } catch (const std::exception&) {
        std::fputs("Connector startup or input failed\n", stderr);
        return 1;
    }
}
