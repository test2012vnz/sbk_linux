#include <sbk_edge/iec104/evn_archive_worker.hpp>
#include <sbk_edge/iec104/evn_listener.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/development/evn_fixture_json.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>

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
constexpr std::size_t max_frame_bytes = 4096;
constexpr auto utc_start = 946'684'800'000ULL;  // 2000-01-01 UTC
constexpr auto utc_end = 4'102'444'800'000ULL;   // 2100-01-01 UTC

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
    return result >= TIME_OK && result < TIME_ERROR;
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

class RuntimeTelemetry final {
public:
    explicit RuntimeTelemetry(const Json& settings) : client_(options(settings)) {}

    void poll(iec104::EvnListener& listener) {
        const auto now = Clock::now();
        if (now < next_) { return; }
        const auto response = client_.query(ipc::Query::telemetry_snapshot, now + milliseconds(350));
        next_ = Clock::now() + milliseconds(250);
        if (!response.successful()) { ++unavailable; return; }
        const auto* sample = std::get_if<ipc::TelemetrySnapshot>(&response.message->payload);
        if (!sample) {
            const auto* error = std::get_if<ipc::ErrorPayload>(&response.message->payload);
            if (error && error->code == ipc::ErrorCode::view_unavailable) { listener.clear_snapshot(); }
            ++unavailable;
            return;
        }
        if (latest && !northbound::newer_evn_capture(sample->capture, *latest)) { return; }
        if (latest && sample->capture.scope.runtime_epoch != latest->scope.runtime_epoch) { ++epoch_changes; }
        listener.publish(*sample);
        latest = sample->capture;
        ++updates;
    }

    std::optional<northbound::EvnCapture> latest;
    std::uint64_t updates{}, unavailable{}, epoch_changes{};

private:
    static ipc::QueryClientOptions options(const Json& settings) {
        const auto path = [&](std::string_view name) {
            const auto value = std::filesystem::path(settings.at(name).get<std::string>());
            require(value.is_absolute() && value.native().find('\0') == std::string::npos);
            return value;
        };
        return {path("endpoint_directory"), path("secret_key_file"), path("public_key_file"), path("server_key_file"),
            {}, false, ipc::ResourceProfile::low_memory_256_mib, true};
    }
    ipc::QueryClient client_;
    Clock::time_point next_{};
};

bool emit(BoundedStdout& output, const Json& value) { return output.write_line(value.dump()); }

bool serve_feed(iec104::EvnListener& listener, const iec104::EvnArchiveWorker& archive, BoundedStdout& output,
    const ProcessSignalBridge& signals, RuntimeTelemetry* telemetry) {
    std::optional<northbound::EvnCapture> last;
    const auto dispatch = [&](std::string_view line) {
        try {
            const auto request = Json::parse(line);
            const auto mode = request.at("mode").get<std::string_view>();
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
                    {"ipc_unavailable", telemetry ? telemetry->unavailable : 0}});
            }
            if (mode == "iec104_archive_stats") {
                const auto status = archive.report();
                return emit(output, {{"event", "iec104_archive_stats"}, {"cursor", status.state.cursor},
                    {"last_sequence", status.state.last_sequence}, {"records", status.state.records},
                    {"expired", status.state.expired}, {"faults", status.faults}, {"quota_observed", status.quota_observed}});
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
        if (telemetry) { telemetry->poll(listener); }
        pollfd input{STDIN_FILENO, POLLIN, 0};
        const auto ready = ::poll(&input, 1, 100);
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

bool run(const Json& config, bool fixture, BoundedStdout& output, ProcessSignalBridge& signals) {
    require(integer(config.at("schema_version"), 1, 1) == 1);
    const auto& listener_config = config.at("iec104");
    const auto& archive_config = listener_config.at("archive");
    auto host = listener_config.at("address").get<std::string>();
    require(on_interface(listener_config.at("lan_interface").get<std::string_view>(), host, fixture));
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
    const auto clock = utc_source(fixture_utc, synchronized);
    std::optional<RuntimeTelemetry> telemetry;
    if (config.contains("runtime_ipc")) { telemetry.emplace(config.at("runtime_ipc")); }
    const auto records = static_cast<std::uint32_t>(integer(archive_config.at("max_records"), 1, 1'000'000));
    const auto pages = static_cast<std::uint32_t>(integer(archive_config.at("max_db_pages"), 16, 65'536));
    const auto retention = static_cast<std::uint64_t>(integer(archive_config.at("retention_ms"), 60'000, 864'000'000));
    const auto port = static_cast<std::uint16_t>(integer(listener_config.at("port"), 1, UINT16_MAX));
    const auto period = milliseconds{integer(listener_config.at("period_ms"), 100, 60'000)};
    const auto clients = static_cast<int>(integer(listener_config.at("max_clients"), 1, iec104::EvnListener::max_slots));
    auto peer = archive_config.at("replay_address").get<std::string>();
    in_addr replay_address{};
    require(peer.find('\0') == std::string::npos && ::inet_pton(AF_INET, peer.c_str(), &replay_address) == 1 &&
        replay_address.s_addr != INADDR_ANY);

    iec104::EvnArchiveWorker::Config worker{path, station, {records, pages}, clock, retention, offset};
    if (archive_config.contains("fixture_capture_ms") || archive_config.contains("fixture_flush_ms")) {
        require(fixture);
        worker.capture_interval = milliseconds{integer(archive_config.at("fixture_capture_ms"), 20, 30'000)};
        worker.flush_interval = milliseconds{integer(archive_config.at("fixture_flush_ms"), 20, 120'000)};
    }
    iec104::EvnArchiveWorker archive(std::move(worker));
    iec104::EvnListener listener({std::move(host), port, station.common_address,
        profile == "evn.2026-v1" ? iec104::EvnProfile::evn_2026_v1 : iec104::EvnProfile::legacy_v1,
        offset, period, clients, clock, {}, &archive, std::move(peer)});
    if (!emit(output, {{"event", "connector_ready"}, {"archive_faults", archive.report().faults}})) { return false; }
    if (fixture) { return serve_feed(listener, archive, output, signals, telemetry ? &*telemetry : nullptr); }
    auto clock_due = Clock::now();
    while (!signals.cancellation().stop_requested()) {
        const auto now = Clock::now();
        if (now >= clock_due) { synchronized.store(kernel_utc_synchronized()); clock_due = now + seconds(1); }
        if (telemetry) { telemetry->poll(listener); }
        signals.wait_until(Clock::now() + milliseconds(50));
    }
    return signals.error_number() == 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const bool fixture = argc == 3 && std::string_view(argv[2]) == "--fixture-stdin";
        require(argc == 2 || fixture);
        const auto bytes = platform::read_regular_file(argv[1], max_config_bytes);
        require(bytes.successful());
        const auto config = Json::parse(bytes.bytes);
        ProcessSignalBridge signals;
        BoundedStdout output;
        if (!output.ready() || !run(config, fixture, output, signals)) { return 1; }
        if (!emit(output, {{"event", "connector_stopped"}}) || !output.finish() || !signals.finish()) { return 1; }
        return 0;
    } catch (const std::exception&) {
        std::fputs("Connector startup or input failed\n", stderr);
        return 1;
    }
}
