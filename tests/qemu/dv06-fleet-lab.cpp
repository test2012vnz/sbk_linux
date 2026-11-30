#include <sbk_edge/domain/device_snapshot_slot.hpp>
#include <sbk_edge/modbus/tcp_pool.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/profiles/modbus_read_profile.hpp>
#include <sbk_edge/transport/transaction_scheduler.hpp>

#include "profiles/eh12_golden.hpp"
#include <modbus.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Json = nlohmann::json;
using modbus::ReadStatus;
using transport::Admission;
using transport::Completion;
namespace golden = fixtures::eh12;
constexpr domain::PointKey power{domain::PointId::battery_active_power};
constexpr unsigned max_unit = 247;
constexpr std::size_t max_devices = 300;
constexpr auto silent_deadline = 60ms;
constexpr auto poll_deadline = 1s;
constexpr unsigned measured_sweeps = 2;
static_assert(1000 + 3 * 256 + max_unit <= std::numeric_limits<std::uint16_t>::max());

void require(bool condition, const char* message) {
    if (!condition) { throw std::runtime_error(message); }
}

struct Config {
    std::vector<std::size_t> levels;
    std::vector<std::string> endpoints;
    std::size_t waiting_capacity;
    std::chrono::milliseconds period;
    std::chrono::milliseconds max_age;
};

Config load_config(const char* path) {
    const auto file = platform::read_regular_file(path, 4096);
    require(file.successful(), "unreadable fleet configuration");
    const auto doc = Json::parse(file.bytes);
    require(doc.is_object() && doc.size() == 7 && doc.at("workers") == 2, "invalid fleet policy");
    const auto number = [](const Json& node, std::size_t minimum, std::size_t maximum) {
        require(node.is_number_unsigned() && node >= minimum && node <= maximum, "fleet configuration number out of bounds");
        return node.get<std::size_t>();
    };
    Config config{{}, {}, number(doc.at("waiting_capacity"), 1, 16),
        std::chrono::milliseconds(static_cast<std::int64_t>(number(doc.at("sweep_period_ms"), 100, 1000))),
        std::chrono::milliseconds(static_cast<std::int64_t>(number(doc.at("max_age_ms"), 100, 2000)))};
    const auto& peers = doc.at("responsive_endpoints");
    require(peers.is_array() && peers.size() >= 2 && peers.size() <= 3, "invalid responsive endpoint count");
    config.endpoints.push_back(doc.at("silent_endpoint").get<std::string>());
    for (const auto& peer : peers) { config.endpoints.push_back(peer.get<std::string>()); }
    std::set<std::string_view> ids;
    for (const auto& id : config.endpoints) {
        require(!id.empty() && id.size() <= 32 && id.find('\0') == id.npos && ids.insert(id).second, "duplicate or invalid fleet endpoint ID");
    }
    const auto& levels = doc.at("levels");
    require(levels.is_array() && !levels.empty() && levels.size() <= 4, "invalid fleet levels");
    for (const auto& level : levels) {
        const auto count = number(level, 2, max_devices);
        require(count - 1 <= (config.endpoints.size() - 1) * max_unit && (config.levels.empty() || count > config.levels.back()),
            "fleet levels must increase within available Unit IDs");
        config.levels.push_back(count);
    }
    return config;
}

// Numeric device IDs are independent of the fleet level and fit in a raw telemetry word.
std::uint16_t device_id(std::size_t endpoint, std::uint8_t unit) {
    return static_cast<std::uint16_t>(1000 + 256 * endpoint + unit);
}

struct Socket {
    int fd{-1};
    ~Socket() { close(); }
    void close() { if (fd >= 0) { ::close(std::exchange(fd, -1)); } }
};

class Peer {
public:
    explicit Peer(std::size_t index) : index_(index) {
        listener_.fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(listener_.fd >= 0 && ::bind(listener_.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
            ::listen(listener_.fd, 1) == 0, "bind fleet peer");
        socklen_t length = sizeof(address);
        require(::getsockname(listener_.fd, reinterpret_cast<sockaddr*>(&address), &length) == 0, "fleet peer port");
        port = ntohs(address.sin_port);
        context_.reset(modbus_new_tcp("127.0.0.1", port));
        mapping_.reset(modbus_mapping_new_start_address(0, 0, 0, 0, 0, 0, golden::aggregate_address, golden::discharging.size()));
        require(context_ && mapping_ && modbus_set_indication_timeout(context_.get(), 0, 100000) == 0 &&
            modbus_set_byte_timeout(context_.get(), 0, 100000) == 0, "configure fleet peer");
        std::ranges::copy(golden::discharging, mapping_->tab_input_registers);
        server_ = std::jthread([this](std::stop_token stop) {
            try { serve(stop); } catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; failed = true; }
        });
    }

    std::uint16_t port{};
    std::atomic<unsigned> connections{}, requests{};
    std::atomic<bool> failed{};

private:
    void serve(std::stop_token stop) {
        Socket conn;
        std::array<std::uint8_t, MODBUS_TCP_MAX_ADU_LENGTH> request{};
        while (!stop.stop_requested()) {
            pollfd ready{conn.fd < 0 ? listener_.fd : conn.fd, POLLIN, 0};
            const auto event = ::poll(&ready, 1, 25);
            if (event == 0 || (event < 0 && errno == EINTR)) { continue; }
            require(event == 1, "poll fleet socket");
            if (conn.fd < 0) {
                conn.fd = ::accept4(listener_.fd, nullptr, nullptr, SOCK_CLOEXEC);
                require(conn.fd >= 0 && conn.fd < FD_SETSIZE && modbus_set_socket(context_.get(), conn.fd) == 0, "accept fleet connection");
                ++connections;
                continue;
            }
            const auto size = modbus_receive(context_.get(), request.data());
            if (size < 0 && errno == ECONNRESET) { conn.close(); continue; }
            require(size == 12 && request[7] == MODBUS_FC_READ_INPUT_REGISTERS && request[6] > 0 && request[6] <= max_unit &&
                request[8] == 0 && request[9] == golden::aggregate_address && request[10] == 0 &&
                request[11] == golden::discharging.size(), "unexpected fleet request");
            ++requests;
            if (index_ == 0) { continue; }
            mapping_->tab_input_registers[26] = device_id(index_, request[6]);
            require(modbus_reply(context_.get(), request.data(), size, mapping_.get()) > 0, "reply to fleet Unit ID");
        }
    }

    std::size_t index_;
    Socket listener_;
    std::unique_ptr<modbus_t, decltype(&modbus_free)> context_{nullptr, modbus_free};
    std::unique_ptr<modbus_mapping_t, decltype(&modbus_mapping_free)> mapping_{nullptr, modbus_mapping_free};
    std::jthread server_;
};

struct Device {
    Device(std::size_t peer, std::uint8_t address)
        : endpoint(peer), unit(address), binding{{{1}}, device_id(peer, address), 1, 1}, slot(binding) {}
    std::size_t endpoint;
    std::uint8_t unit;
    domain::DeviceSnapshotBinding binding;
    domain::DeviceSnapshotSlot slot;
    std::array<std::uint16_t, profiles::max_registers_per_block> words{};
    ReadStatus status{ReadStatus::invalid_request};
    platform::MonotonicClock::TimePoint sampled_at{};
    std::uint64_t sequence{};
    std::future<Completion> completion;
};

struct SweepStats {
    std::size_t accepted{}, busy{}, good{}, unavailable{}, timeouts{}, backoff{}, expired{}, stale_checked{};
    std::int64_t max_sample_age_us{}, elapsed_us{};
};

class Fleet {
public:
    Fleet(const Config& config, const profiles::ModbusReadProfile& profile) : config_(config), profile_(profile) {
        std::vector<modbus::TcpEndpoint> endpoints;
        std::vector<std::string_view> names;
        for (std::size_t i = 0; i < config.endpoints.size(); ++i) {
            auto peer = std::make_unique<Peer>(i);
            endpoints.push_back({config.endpoints[i], "127.0.0.1", peer->port});
            names.push_back(config.endpoints[i]);
            peers_.push_back(std::move(peer));
        }
        pool_ = std::make_unique<modbus::TcpPool>(clock_, endpoints, modbus::TcpPoolPolicy{endpoints.size(), 200ms});
        scheduler_ = std::make_unique<transport::TransactionScheduler>(clock_, names,
            transport::SchedulerPolicy{2, config.waiting_capacity, 1000ms});
    }

    void run(std::stop_token stop, bool repeat) {
        Devices devices;
        devices.reserve(config_.levels.back());
        for (const auto level : config_.levels) {
            if (stop.stop_requested()) { return; }
            const auto carried = devices.size();
            grow_to(devices, level);
            try {
                Json sweeps = Json::array();
                for (unsigned i = 0; i < measured_sweeps && !stop.stop_requested(); ++i) {
                    sweeps.push_back(sweep(devices, stop));
                }
                if (stop.stop_requested()) { return; }
                std::vector<std::size_t> units(peers_.size());
                for (const auto& device : devices) { ++units[device->endpoint]; }
                Json units_per_endpoint = Json::object();
                for (std::size_t i = 0; i < units.size(); ++i) { units_per_endpoint[config_.endpoints[i]] = units[i]; }
                {
                    const std::lock_guard lock(report_lock_);
                    results_.push_back({{"configured", level}, {"carried_devices", carried}, {"unit_bindings", level},
                        {"unit_ids_per_endpoint", std::move(units_per_endpoint)},
                        {"points_per_device", profile_.point_count()},
                        {"configured_points", level * profile_.point_count()}, {"sweeps", std::move(sweeps)}});
                }
                if (level == config_.levels.back() && repeat) {
                    while (!stop.stop_requested()) { (void)sweep(devices, stop); }
                }
            } catch (...) {
                // Submitted work can still access a device until all workers stop.
                scheduler_->shutdown();
                throw;
            }
        }
    }

    Json report(std::string_view event) {
        const std::lock_guard lock(report_lock_);
        Json connections = Json::object(), requests = Json::object();
        for (std::size_t i = 0; i < peers_.size(); ++i) {
            const auto& peer = peers_[i];
            require(!peer->failed, "fleet peer failed");
            connections[config_.endpoints[i]] = peer->connections.load();
            requests[config_.endpoints[i]] = peer->requests.load();
        }
        return {{"event", event}, {"levels", results_}, {"sweeps_completed", sweeps_completed_.load()},
            {"endpoints", peers_.size()}, {"workers", 2}, {"waiting_capacity", config_.waiting_capacity},
            {"waiting_high_watermark", scheduler_->waiting_high_watermark()}, {"period_ms", config_.period.count()},
            {"max_age_ms", config_.max_age.count()}, {"connections_accepted", std::move(connections)}, {"requests", std::move(requests)}};
    }

private:
    using Devices = std::vector<std::unique_ptr<Device>>;

    void grow_to(Devices& devices, std::size_t count) const {
        if (devices.empty()) { devices.push_back(std::make_unique<Device>(0, 1)); }
        const auto responsive = config_.endpoints.size() - 1;
        for (std::size_t index = devices.size() - 1; index < count - 1; ++index) {
            devices.push_back(std::make_unique<Device>(1 + index % responsive, static_cast<std::uint8_t>(1 + index / responsive)));
        }
        std::set<std::uint32_t> ids;
        for (const auto& device : devices) { require(ids.insert(device->binding.device_id).second, "duplicate fleet device ID"); }
    }

    void publish(Device& device, Completion completion, SweepStats& stats) {
        if (completion == Completion::cancelled) { return; }
        if (completion == Completion::expired) { ++stats.expired; }
        require(completion != Completion::failed, "fleet scheduler worker failed");
        const bool good = completion == Completion::completed && device.status == ReadStatus::ok;
        if (!good) {
            require(device.endpoint == 0 && (device.status == ReadStatus::timeout || device.status == ReadStatus::backoff ||
                completion == Completion::expired), "healthy fleet read failed");
            ++stats.unavailable;
            if (device.status == ReadStatus::timeout) { ++stats.timeouts; }
            if (device.status == ReadStatus::backoff) { ++stats.backoff; }
        } else { ++stats.good; }
        std::vector<domain::PointSample> samples(profile_.point_count());
        const auto words = std::span<const std::uint16_t>(device.words).first(profile_.blocks().front().count);
        const auto decoded = profile_.decode_block(0, good ? profiles::BlockRead::received : profiles::BlockRead::communication_error,
            words, device.sampled_at, samples);
        require(decoded == samples.size(), "fleet decode width");
        const auto now = clock_.now();
        auto snapshot = domain::build_device_snapshot({1, device.binding, ++device.sequence}, now, now, std::move(samples), profile_.point_count());
        require(device.slot.publish(std::move(snapshot.snapshot)) == domain::SnapshotPublication::published, "fleet snapshot publish");
    }

    Json sweep(const Devices& devices, std::stop_token stop) {
        const auto started = clock_.now();
        SweepStats stats;
        const auto pending_limit = config_.waiting_capacity + 2;
        std::vector<Device*> pending;
        pending.reserve(pending_limit);
        std::size_t next = 0;
        while ((!stop.stop_requested() && next < devices.size()) || !pending.empty()) {
            while (!stop.stop_requested() && next < devices.size() && pending.size() < pending_limit) {
                auto& device = *devices[next];
                const auto deadline = clock_.now() + (device.endpoint == 0 ? silent_deadline : poll_deadline);
                device.status = ReadStatus::invalid_request;
                const auto& block = profile_.blocks().front();
                auto submission = scheduler_->submit(config_.endpoints[device.endpoint], {clock_, deadline, stop},
                    [this, &device, address = block.address, count = block.count](const auto& operation) {
                        device.status = pool_->read_input(config_.endpoints[device.endpoint], device.unit, address,
                            std::span(device.words).first(count), operation);
                        device.sampled_at = operation.clock.now();
                    });
                if (submission.admission == Admission::busy) { ++stats.busy; break; }
                if (submission.admission == Admission::cancelled && stop.stop_requested()) { break; }
                require(submission.admission == Admission::accepted, "fleet request admission failed");
                device.completion = std::move(submission.completion);
                pending.push_back(&device);
                ++stats.accepted;
                ++next;
            }
            auto done = std::partition(pending.begin(), pending.end(), [](const auto* device) {
                return device->completion.wait_for(0ms) != std::future_status::ready;
            });
            for (auto current = done; current != pending.end(); ++current) { publish(**current, (*current)->completion.get(), stats); }
            pending.erase(done, pending.end());
            if (!pending.empty()) { std::this_thread::sleep_for(1ms); }
        }
        if (stop.stop_requested()) { return {}; }
        require(stats.good == devices.size() - 1 && stats.unavailable == 1 && stats.accepted == devices.size(), "fleet sweep coverage");
        const auto sampled = clock_.now();
        for (const auto& device : devices) {
            auto view = device->slot.acquire(device->binding);
            require(view && view->stamp().binding == device->binding, "fleet snapshot binding");
            const auto measured = view->read(power, sampled, config_.max_age);
            require(measured.has_value(), "missing fleet power sample");
            if (device->endpoint == 0) {
                require(measured->quality == domain::PointQuality::communication_error && !measured->value, "silent device has a value");
            } else {
                require(measured->quality == domain::PointQuality::good && measured->value == device->binding.device_id * 100.0 &&
                    measured->sampled_at, "fleet cross-Unit-ID or stale sample");
                const auto older = view->read(power, sampled + config_.max_age + 1ns, config_.max_age);
                require(older && older->quality == domain::PointQuality::stale && !older->value, "fleet stale value escaped");
                ++stats.stale_checked;
                stats.max_sample_age_us = std::max(stats.max_sample_age_us,
                    std::chrono::duration_cast<std::chrono::microseconds>(sampled - *measured->sampled_at).count());
            }
        }
        stats.elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(sampled - started).count();
        ++sweeps_completed_;
        std::this_thread::sleep_until(started + config_.period);
        return {{"accepted", stats.accepted}, {"busy", stats.busy}, {"good", stats.good}, {"unavailable", stats.unavailable},
            {"timeouts", stats.timeouts}, {"backoff", stats.backoff}, {"expired", stats.expired}, {"stale_checked", stats.stale_checked},
            {"elapsed_us", stats.elapsed_us}, {"max_sample_age_us", stats.max_sample_age_us}};
    }

    const Config& config_;
    const profiles::ModbusReadProfile& profile_;
    platform::SteadyClock clock_;
    std::vector<std::unique_ptr<Peer>> peers_;
    std::unique_ptr<modbus::TcpPool> pool_;
    std::unique_ptr<transport::TransactionScheduler> scheduler_;
    std::mutex report_lock_;
    Json results_ = Json::array();
    std::atomic<std::size_t> sweeps_completed_{};
};

void emit(const Json& message) { std::cout << message.dump() << '\n' << std::flush; }
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3 || argc == 4, "usage: dv06-fleet-lab validate CONFIG | measure|serve CONFIG PROFILE");
        const std::string_view mode = argv[1];
        const auto config = load_config(argv[2]);
        if (mode == "validate" && argc == 3) { return 0; }
        require(argc == 4 && (mode == "measure" || mode == "serve"), "invalid fleet mode");
        const auto loaded = profiles::load_modbus_read_profile_file(argv[3]);
        require(loaded.profile && loaded.profile->id() == "eh12.emu" && loaded.profile->transport() == profiles::ReadTransport::tcp &&
            loaded.profile->blocks().size() == 1 && loaded.profile->blocks().front().address == golden::aggregate_address &&
            loaded.profile->blocks().front().count == golden::discharging.size(), "invalid fleet Modbus profile");
        Fleet fleet(config, *loaded.profile);
        if (mode == "measure") { fleet.run({}, false); emit(fleet.report("fleet_stopped")); return 0; }

        std::atomic<bool> failed{};
        std::jthread worker([&](std::stop_token stop) {
            try { fleet.run(stop, true); } catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; failed = true; }
        });
        emit(fleet.report("fleet_ready"));
        std::string command;
        while (std::getline(std::cin, command) && command == "stats") {
            require(!failed, "fleet worker failed");
            emit(fleet.report("fleet_stats"));
        }
        require(command == "quit", "expected fleet quit");
        worker.request_stop();
        worker.join();
        const auto final = fleet.report("fleet_stopped");
        require(!failed && final.at("levels").size() == config.levels.size(), "incomplete fleet measurement");
        emit(final);
        return 0;
    } catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
}
