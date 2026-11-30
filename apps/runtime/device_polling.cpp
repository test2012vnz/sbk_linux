#include <sbk_edge/runtime/device_polling.hpp>
#include <sbk_edge/config/polling_config.hpp>

#include <sbk_edge/modbus/pty_rtu_pool.hpp>
#include <sbk_edge/modbus/tcp_pool.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/profiles/modbus_read_profile.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <vector>

namespace sbk::edge::runtime {
namespace {
using Json = nlohmann::json;
using namespace std::chrono;
using namespace std::chrono_literals;
using domain::DeviceSnapshot;
constexpr std::size_t max_devices = 32;
constexpr std::size_t max_tcp_endpoints = 16;
constexpr std::size_t max_config_bytes = 32 * 1024;

void require(bool value) {
    if (!value) { throw std::invalid_argument("invalid_runtime_polling_config"); }
}

std::uint64_t number(const Json& value, std::uint64_t minimum, std::uint64_t maximum) {
    require(value.is_number_unsigned() || (value.is_number_integer() && value.get<std::int64_t>() >= 0));
    const auto result = value.get<std::uint64_t>();
    require(result >= minimum && result <= maximum);
    return result;
}

void fields(const Json& value, std::initializer_list<std::string_view> names) {
    require(value.is_object() && value.size() == names.size());
    for (const auto name : names) { require(value.contains(name)); }
}

std::string text(const Json& value) {
    require(value.is_string());
    auto result = value.get<std::string>();
    require(!result.empty() && result.size() <= 256 && result.find('\0') == result.npos);
    return result;
}

Json parse_config(std::string_view bytes) {
    std::vector<std::set<std::string>> keys;
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 16);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { require(keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
}

struct Device {
    bool tcp{};
    std::string endpoint;
    std::uint8_t unit{};
    std::shared_ptr<const profiles::ModbusReadProfile> profile;
    domain::DeviceSnapshotBinding binding;
    northbound::EvnSourceRole role{};
    domain::PointKey power;
    bool inverted{};
    std::atomic<std::shared_ptr<const DeviceSnapshot>> latest;
    std::uint64_t sequence{};  // Written only by the owner of this device's transport.
};
}

class DevicePolling::Impl {
public:
    platform::SteadyClock clock;
    domain::RuntimeEpoch epoch;
    std::uint64_t revision{};
    milliseconds interval{}, max_age{}, max_skew{};
    std::vector<std::unique_ptr<Device>> devices;
    std::unique_ptr<modbus::PtyRtuPool> rtu;
    std::unique_ptr<modbus::TcpPool> tcp;
    std::atomic<std::uint64_t> reads{}, unsuccessful_reads{}, identity_rejections{}, captures{};
    std::atomic_bool failed{};
    std::mutex sleep_mutex;
    std::condition_variable_any wake;
    std::vector<std::jthread> workers;

    Impl(const domain::HardwareProfile& hardware, domain::RuntimeEpoch runtime_epoch, std::string_view bytes,
        const config::PollingProfileCatalog* catalog = nullptr)
        : epoch(runtime_epoch) {
        require(epoch.valid());
        require(bytes.size() <= max_config_bytes);
        const auto config = parse_config(bytes);
        fields(config, {"schema_version", "site_revision", "poll_interval_ms", "max_age_ms", "max_skew_ms",
            "rs485", "tcp_endpoints", "devices"});
        require(number(config.at("schema_version"), 1, 1) == 1);
        revision = number(config.at("site_revision"), 1, std::numeric_limits<std::uint64_t>::max());
        interval = milliseconds{number(config.at("poll_interval_ms"), 100, 1000)};
        max_age = milliseconds{number(config.at("max_age_ms"), 100, 5000)};
        max_skew = milliseconds{number(config.at("max_skew_ms"), 0, static_cast<std::uint64_t>(max_age.count()))};
        require(config.at("rs485").is_array() && config.at("rs485").size() == hardware.inventory().rs485_ports.size());
        std::vector<modbus::PtyBinding> serial;
        std::set<std::string> serial_ids, endpoint_ids;
        for (const auto& item : config.at("rs485")) {
            fields(item, {"port_id", "path"});
            auto id = text(item.at("port_id"));
            require(serial_ids.insert(id).second);
            require(std::ranges::any_of(hardware.inventory().rs485_ports, [&](const auto& port) { return port.id == id; }));
            serial.push_back({std::move(id), text(item.at("path"))});
        }
        require(config.at("tcp_endpoints").is_array() && config.at("tcp_endpoints").size() <= max_tcp_endpoints);
        std::vector<modbus::TcpEndpoint> endpoints;
        for (const auto& item : config.at("tcp_endpoints")) {
            fields(item, {"id", "address", "port"});
            auto id = text(item.at("id"));
            require(endpoint_ids.insert(id).second);
            endpoints.push_back({std::move(id), text(item.at("address")),
                static_cast<std::uint16_t>(number(item.at("port"), 1, UINT16_MAX))});
        }
        require(config.at("devices").is_array() && !config.at("devices").empty() && config.at("devices").size() <= max_devices);
        std::set<std::uint32_t> ids;
        std::set<std::tuple<bool, std::string, std::uint8_t>> stations;
        for (const auto& item : config.at("devices")) {
            fields(item, {"id", "role", "profile", "transport", "endpoint", "unit", "power_point", "inverted"});
            auto device = std::make_unique<Device>();
            const auto id = static_cast<std::uint32_t>(number(item.at("id"), 1, UINT32_MAX));
            require(ids.insert(id).second);
            const auto transport = text(item.at("transport"));
            require(transport == "rtu" || transport == "tcp");
            device->tcp = transport == "tcp";
            device->endpoint = text(item.at("endpoint"));
            require((device->tcp ? endpoint_ids : serial_ids).contains(device->endpoint));
            device->unit = static_cast<std::uint8_t>(number(item.at("unit"), 1, 247));
            require(stations.emplace(device->tcp, device->endpoint, device->unit).second);
            if (catalog) {
                const auto& reference = item.at("profile");
                fields(reference, {"id", "revision"});
                device->profile = catalog->find(text(reference.at("id")),
                    static_cast<std::uint32_t>(number(reference.at("revision"), 1, UINT32_MAX))).profile;
            } else {
                const auto profile_path = std::filesystem::path(text(item.at("profile")));
                require(profile_path.is_absolute());
                auto loaded = profiles::load_modbus_read_profile_file(profile_path);
                require(loaded.profile != nullptr);
                device->profile = std::move(loaded.profile);
            }
            require(device->profile->transport() == (device->tcp ? profiles::ReadTransport::tcp : profiles::ReadTransport::rtu));
            const auto role = text(item.at("role"));
            require(role == "pcc" || role == "pv" || role == "pcs");
            device->role = role == "pcc" ? northbound::EvnSourceRole::pcc :
                role == "pv" ? northbound::EvnSourceRole::pv : northbound::EvnSourceRole::pcs;
            const auto* point = domain::find_point_definition(text(item.at("power_point")));
            require(point != nullptr);
            device->power = {point->id};
            require(std::ranges::any_of(device->profile->blocks(), [&](const auto& block) {
                return std::ranges::any_of(block.points, [&](const auto& value) { return value.key == device->power; });
            }));
            device->inverted = item.at("inverted").get<bool>();
            device->binding = {epoch, id, revision, 1};
            devices.push_back(std::move(device));
        }
        require(project().value.has_value());  // Validate role/point semantics before opening a transport.
        if (!serial.empty()) { rtu = std::make_unique<modbus::PtyRtuPool>(hardware, serial); }
        if (!endpoints.empty()) { tcp = std::make_unique<modbus::TcpPool>(clock, endpoints, modbus::TcpPoolPolicy{max_tcp_endpoints, 100ms}); }
        try {
            for (const auto& id : serial_ids) { launch(false, id); }
            for (const auto& id : endpoint_ids) { launch(true, id); }
        } catch (...) { stop(); throw; }
    }

    ~Impl() { stop(); }

    void stop() noexcept {
        for (auto& worker : workers) { worker.request_stop(); }
        wake.notify_all();
        workers.clear();
    }

    modbus::ReadStatus read(Device& device, bool input, std::uint16_t address, std::span<std::uint16_t> words,
        const platform::ResourceOperation& operation) {
        const auto result = device.tcp
            ? (input ? tcp->read_input(device.endpoint, device.unit, address, words, operation)
                     : tcp->read_holding(device.endpoint, device.unit, address, words, operation))
            : (input ? rtu->read_input(device.endpoint, device.unit, address, words, operation)
                     : rtu->read_holding(device.endpoint, device.unit, address, words, operation));
        ++reads;
        if (result != modbus::ReadStatus::ok) { ++unsuccessful_reads; }
        return result;
    }

    void poll(Device& device, std::stop_token stop) {
        const platform::ResourceOperation operation{clock, clock.now() + 700ms, stop};
        std::array<std::uint16_t, profiles::max_registers_per_block> buffer{};
        const auto input = device.profile->function() == profiles::ReadFunction::input_registers;
        bool identity_ok = true;
        if (const auto probe = device.profile->identity()) {
            auto words = std::span(buffer).first(probe->count);
            identity_ok = read(device, input, probe->address, words, operation) == modbus::ReadStatus::ok &&
                device.profile->matches_device(words);
            if (!identity_ok) { ++identity_rejections; }
        }
        std::vector<domain::PointSample> samples(device.profile->point_count());
        std::size_t decoded{};
        for (std::size_t index = 0; index < device.profile->blocks().size() && !stop.stop_requested(); ++index) {
            const auto& block = device.profile->blocks()[index];
            auto words = std::span(buffer).first(block.count);
            const auto status = identity_ok ? read(device, input, block.address, words, operation) : modbus::ReadStatus::exception;
            const auto kind = status == modbus::ReadStatus::ok ? profiles::BlockRead::received :
                status == modbus::ReadStatus::exception ? profiles::BlockRead::configuration_error : profiles::BlockRead::communication_error;
            const auto count = device.profile->decode_block(index, kind, words, clock.now(), std::span(samples).subspan(decoded));
            if (!count) { throw std::runtime_error("runtime_polling_decode"); }
            decoded += *count;
        }
        if (stop.stop_requested()) { return; }
        const auto now = clock.now();
        auto snapshot = domain::build_device_snapshot({1, device.binding, ++device.sequence}, now, now,
            std::move(samples), device.profile->point_count());
        if (!snapshot.snapshot) { throw std::runtime_error("runtime_polling_snapshot"); }
        device.latest.store(std::move(snapshot.snapshot));
    }

    void launch(bool is_tcp, const std::string& id) {
        if (std::ranges::none_of(devices, [&](const auto& device) { return device->tcp == is_tcp && device->endpoint == id; })) { return; }
        workers.emplace_back([this, is_tcp, id](std::stop_token stop) {
            try {
                while (!stop.stop_requested()) {
                    const auto due = clock.now() + interval;
                    for (const auto& device : devices) {
                        if (device->tcp == is_tcp && device->endpoint == id && !stop.stop_requested()) { poll(*device, stop); }
                    }
                    std::unique_lock lock(sleep_mutex);
                    wake.wait_until(lock, stop, due, [] { return false; });
                }
            } catch (...) { failed.store(true); }
        });
    }

    northbound::EvnProjectionResult project() {
        std::array<std::shared_ptr<const DeviceSnapshot>, max_devices> views;
        std::array<northbound::EvnPowerSource, max_devices> sources;
        for (std::size_t index = 0; index < devices.size(); ++index) {
            const auto& device = *devices[index];
            views[index] = device.latest.load();
            sources[index] = {device.binding, device.role, device.power, device.inverted, views[index].get()};
        }
        return northbound::project_evn_telemetry({{epoch, revision}, captures.load() + 1, clock.now(), max_age, max_skew},
            std::span(sources).first(devices.size()));
    }
};

DevicePolling::DevicePolling(const domain::HardwareProfile& hardware, domain::RuntimeEpoch epoch, const std::filesystem::path& config)
    : impl_([&] {
        const auto input = platform::read_regular_file(config, max_config_bytes);
        require(input.successful());
        return std::make_unique<Impl>(hardware, epoch, input.bytes);
    }()) {}
DevicePolling::DevicePolling(const domain::HardwareProfile& hardware, domain::RuntimeEpoch epoch, std::string_view bytes,
    const config::PollingProfileCatalog& catalog) : impl_(std::make_unique<Impl>(hardware, epoch, bytes, &catalog)) {}
DevicePolling::~DevicePolling() = default;
bool DevicePolling::capture(EvnTelemetrySlot& slot) {
    if (impl_->failed.load()) { slot.clear(); return false; }
    auto result = impl_->project();
    if (!result.value || !slot.publish(std::move(*result.value))) { return false; }
    ++impl_->captures;
    return true;
}
DevicePolling::Report DevicePolling::report() const noexcept {
    return {impl_->devices.size(), impl_->reads.load(), impl_->unsuccessful_reads.load(), impl_->identity_rejections.load(),
        impl_->captures.load(), impl_->failed.load()};
}
}  // namespace sbk::edge::runtime
