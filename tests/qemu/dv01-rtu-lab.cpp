#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/modbus/pty_rtu_pool.hpp>
#include <sbk_edge/profiles/modbus_read_profile.hpp>

#include "device-snapshot-lab.hpp"
#include "profiles/mx02_golden.hpp"
#include "profiles/pm5300_golden.hpp"
#include "profiles/sg33cx_golden.hpp"
#include "site-power-projection-lab.hpp"
#include <modbus.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <sys/file.h>
#include <termios.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Json = nlohmann::json;
using modbus::ReadStatus;
namespace gold = fixtures::pm5300;
namespace solar = fixtures::sg33cx;
using Words = std::array<std::uint16_t, 2>;
constexpr Words untouched{0xaaaa, 0xbbbb};
constexpr std::uint8_t unit = 1;
constexpr std::string_view meter_bus_id = "rs485_1";
constexpr std::string_view inverter_bus_id = "rs485_2";
constexpr std::string_view branch_bus_id = "rs485_3";
constexpr auto missing_power = std::numeric_limits<std::int32_t>::min();
enum class DeviceFixture { mock, meter, inverter, branch };

bool is_meter(DeviceFixture kind) noexcept { return kind == DeviceFixture::meter || kind == DeviceFixture::branch; }

void require(bool condition, const char* message) {
    if (!condition) { throw std::runtime_error(message); }
}

void emit(const Json& event) { std::cout << event.dump() << '\n' << std::flush; }

struct Descriptor {
    int value{-1};
    ~Descriptor() { if (value >= 0) { ::close(value); } }
};

struct Simulator {
    Descriptor master, slave;
    std::filesystem::path path;
    Words registers;
    const DeviceFixture kind;
    const bool dynamic_power;
    std::atomic<std::int32_t> active_power_w;
    std::unique_ptr<modbus_t, decltype(&modbus_free)> context{nullptr, modbus_free};
    std::unique_ptr<modbus_mapping_t, decltype(&modbus_mapping_free)> values{nullptr, modbus_mapping_free};
    std::array<std::uint8_t, MODBUS_RTU_MAX_ADU_LENGTH> request{};
    bool fail_frequency{};
    bool wrong_identity{true};
    bool invalid_inverter_values{};

    Simulator(std::size_t index, DeviceFixture device, bool dynamic)
        : registers{static_cast<std::uint16_t>(100 + index), static_cast<std::uint16_t>(200 + index)}, kind(device),
          dynamic_power(dynamic), active_power_w(device == DeviceFixture::inverter ? 28000 :
              device == DeviceFixture::branch ? -2000 : -2500) {
        require(::openpty(&master.value, &slave.value, nullptr, nullptr, nullptr) == 0, "open simulator PTY");
        std::array<char, 128> name{};
        require(::ttyname_r(slave.value, name.data(), name.size()) == 0, "identify simulator slave");
        path = name.data();
        context.reset(modbus_new_rtu(path.c_str(), 9600, 'N', 8, 1));
        if (is_meter(kind)) {
            const auto count = gold::frequency_address - gold::energy_address + static_cast<int>(gold::frequency.size());
            values.reset(modbus_mapping_new_start_address(0, 0, 0, 0, gold::energy_address, static_cast<unsigned>(count), 0, 0));
        } else if (kind == DeviceFixture::inverter) {
            const auto count = solar::telemetry_address - solar::identity_address + static_cast<int>(solar::telemetry.size());
            values.reset(modbus_mapping_new_start_address(0, 0, 0, 0, 0, 0, solar::identity_address, static_cast<unsigned>(count)));
        } else {
            values.reset(modbus_mapping_new(0, 0, static_cast<int>(registers.size()), 0));
        }
        require(context && values, "allocate simulator state");
        if (is_meter(kind)) {
            std::ranges::copy(gold::energy, values->tab_registers);
            std::ranges::copy(gold::ac, values->tab_registers + (gold::ac_address - gold::energy_address));
            std::ranges::copy(gold::frequency, values->tab_registers + (gold::frequency_address - gold::energy_address));
        } else if (kind == DeviceFixture::inverter) {
            std::ranges::copy(solar::identity, values->tab_input_registers);
            std::ranges::copy(solar::telemetry, values->tab_input_registers + (solar::telemetry_address - solar::identity_address));
        } else {
            std::ranges::copy(registers, values->tab_registers);
        }
        require(modbus_set_socket(context.get(), master.value) == 0 && modbus_set_slave(context.get(), unit) == 0 &&
            modbus_set_indication_timeout(context.get(), 0, 400000) == 0, "configure simulator context");
    }

    bool receive() {
        const int size = modbus_receive(context.get(), request.data());
        if (size == -1 && errno == ETIMEDOUT) { return false; }
        const auto function = kind == DeviceFixture::inverter ? MODBUS_FC_READ_INPUT_REGISTERS : MODBUS_FC_READ_HOLDING_REGISTERS;
        require(size == 8 && request[0] == unit && request[1] == function, "unexpected simulator request");
        const auto address = request_address();
        const auto count = (static_cast<unsigned>(request[4]) << 8U) | request[5];
        if (is_meter(kind)) { require(count != 0 && gold::words_at(address).size() == count, "unexpected meter request span"); }
        else if (kind == DeviceFixture::inverter) {
            require(count != 0 && solar::words_at(address).size() == count, "unexpected inverter request span");
        }
        else { require((address == 0 && count == registers.size()) || (address == 2 && count == 1), "unexpected mock request span"); }
        return true;
    }

    std::uint16_t request_address() const noexcept {
        return static_cast<std::uint16_t>((static_cast<unsigned>(request[2]) << 8U) | request[3]);
    }

    void reply(bool exception = false, std::optional<bool> inverter_invalid = {}) {
        const auto address = request_address();
        if (is_meter(kind) && address == gold::frequency_address) {
            exception = fail_frequency;
            fail_frequency = !fail_frequency;
        } else if (is_meter(kind) && dynamic_power && address == gold::ac_address) {
            const auto watts = active_power_w.load();
            auto* const words = values->tab_registers + (gold::ac_address - gold::energy_address);
            const auto bits = watts == missing_power ? 0x7fc00000U : std::bit_cast<std::uint32_t>(static_cast<float>(watts) / 1000.0F);
            words[60] = static_cast<std::uint16_t>(bits >> 16U);
            words[61] = static_cast<std::uint16_t>(bits);
        } else if (kind == DeviceFixture::inverter && address == solar::identity_address) {
            values->tab_input_registers[10] = wrong_identity ? 0x2c02 : solar::device_code;
            wrong_identity = false;
        } else if (kind == DeviceFixture::inverter && address == solar::telemetry_address) {
            auto* const words = values->tab_input_registers + (solar::telemetry_address - solar::identity_address);
            const bool invalid = inverter_invalid.value_or(invalid_inverter_values);
            words[16] = invalid ? 0xffff : solar::telemetry[16];
            words[28] = invalid ? 0xffff : solar::telemetry[28];
            words[29] = invalid ? 0xffff : solar::telemetry[29];
            if (dynamic_power && !invalid) {
                const auto watts = static_cast<std::uint32_t>(active_power_w.load());
                words[28] = static_cast<std::uint16_t>(watts);
                words[29] = static_cast<std::uint16_t>(watts >> 16U);
            }
            if (!inverter_invalid) { invalid_inverter_values = !invalid_inverter_values; }
        }
        const int sent = exception ? modbus_reply_exception(context.get(), request.data(), MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS)
                                   : modbus_reply(context.get(), request.data(), 8, values.get());
        require(sent > 0, "send simulator reply");
    }
};

struct Fixture {
    std::vector<std::unique_ptr<Simulator>> simulators;
    std::vector<modbus::PtyBinding> bindings;
    platform::SteadyClock clock;

    explicit Fixture(const domain::HardwareProfile& profile, bool meter = false, bool inverter = false,
        bool dynamic = false, bool variable_pv = false) {
        for (const auto& port : profile.inventory().rs485_ports) {
            const auto kind = dynamic && port.id == branch_bus_id ? DeviceFixture::branch : meter && port.id == meter_bus_id ? DeviceFixture::meter :
                (inverter && port.id == inverter_bus_id ? DeviceFixture::inverter : DeviceFixture::mock);
            auto simulator = std::make_unique<Simulator>(simulators.size(), kind,
                dynamic || (variable_pv && kind == DeviceFixture::inverter));
            bindings.push_back({port.id, simulator->path});
            simulators.push_back(std::move(simulator));
        }
        require(!bindings.empty(), "DV01 fixture requires at least one bus");
        require(!meter || std::ranges::any_of(bindings, [](const auto& binding) { return binding.port_id == meter_bus_id; }),
            "PM5300 fixture requires its configured bus");
        require(!inverter || std::ranges::any_of(bindings, [](const auto& binding) { return binding.port_id == inverter_bus_id; }),
            "SG33CX fixture requires its configured bus");
        require(!dynamic || std::ranges::any_of(bindings, [](const auto& binding) { return binding.port_id == branch_bus_id; }),
            "CT03 fixture requires the branch meter bus");
    }

    ReadStatus read(modbus::PtyRtuPool& pool, std::size_t index, Words& words,
        std::chrono::milliseconds timeout = 700ms, std::stop_token cancellation = {}) const {
        return pool.read_holding(bindings[index].port_id, unit, 0, words, {clock, clock.now() + timeout, cancellation});
    }

    void reply_once(modbus::PtyRtuPool& pool, std::size_t index, bool exception = false) const {
        auto& simulator = *simulators[index];
        auto remote = std::async(std::launch::async, [&] {
            require(simulator.receive(), "simulator did not receive a read");
            simulator.reply(exception);
        });
        Words output = untouched;
        const auto status = read(pool, index, output);
        remote.get();
        require(status == (exception ? ReadStatus::exception : ReadStatus::ok), "unexpected RTU status");
        require(output == (exception ? untouched : simulator.registers), "RTU output mismatch");
    }
};

void check(const domain::HardwareProfile& profile, const Fixture& fixture) {
    auto invalid = fixture.bindings;
    invalid.back().endpoint = "/dev/null";
    try {
        modbus::PtyRtuPool rejected(profile, invalid);
        throw std::runtime_error("foreign endpoint accepted");
    } catch (const std::invalid_argument&) {}
    if (invalid.size() > 1) {
        invalid = fixture.bindings;
        invalid.back().endpoint = invalid.front().endpoint;
        try {
            modbus::PtyRtuPool rejected(profile, invalid);
            throw std::runtime_error("duplicate endpoint accepted");
        } catch (const std::invalid_argument&) {}
    }
    // Force a failure at the last bus to exercise cleanup of preceding owners.
    {
        Descriptor held{::open(fixture.bindings.back().endpoint.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC)};
        require(held.value >= 0 && ::flock(held.value, LOCK_EX | LOCK_NB) == 0, "hold last PTY");
        try {
            modbus::PtyRtuPool rejected(profile, fixture.bindings);
            throw std::runtime_error("concurrent owner accepted");
        } catch (const std::system_error& error) {
            require(error.code().value() == EWOULDBLOCK, "expected exclusive PTY ownership refusal");
        }
    }
    modbus::PtyRtuPool pool(profile, fixture.bindings);
    Words output = untouched;
    std::stop_source cancelled;
    cancelled.request_stop();
    require(fixture.read(pool, 0, output, 700ms, cancelled.get_token()) == ReadStatus::cancelled && output == untouched,
        "pre-cancelled read changed state");
    require(fixture.read(pool, 0, output, 0ms) == ReadStatus::timeout && output == untouched,
        "expired read changed state");
    require(fixture.read(pool, 0, output, 5ms) == ReadStatus::timeout && output == untouched &&
        !pool.quarantined(fixture.bindings.front().port_id), "insufficient wire time changed bus state");
    pollfd unsent{fixture.simulators.front()->master.value, POLLIN, 0};
    require(::poll(&unsent, 1, 0) == 0, "insufficient wire time transmitted a request");
    for (std::size_t index = 0; index < fixture.bindings.size(); ++index) {
        fixture.reply_once(pool, index);
        fixture.reply_once(pool, index, true);
        fixture.reply_once(pool, index);
    }

    auto blocked = std::async(std::launch::async, [&] { return fixture.read(pool, 0, output, 1500ms); });
    require(fixture.simulators.front()->receive(), "blackhole did not receive request");
    Words competing = untouched;
    require(fixture.read(pool, 0, competing) == ReadStatus::busy && competing == untouched, "same-bus contention was admitted");
    for (std::size_t index = 1; index < fixture.bindings.size(); ++index) {
        fixture.reply_once(pool, index);
        require(blocked.wait_for(0ms) == std::future_status::timeout, "healthy bus did not complete during silent bus read");
    }
    require(blocked.get() == ReadStatus::timeout && output == untouched, "silent bus did not time out safely");
    auto& old = *fixture.simulators.front();
    old.reply();
    require(fixture.read(pool, 0, output) == ReadStatus::quarantined && output == untouched, "late response could be reused");
    const auto& bus = fixture.bindings.front().port_id;
    auto recover = [&] { return pool.try_recover(bus, {fixture.clock, fixture.clock.now() + 100ms, {}}); };
    require(!recover() && pool.quarantined(bus), "recovery reopened the old live PTY");
    require(::close(std::exchange(old.master.value, -1)) == 0 &&
        ::close(std::exchange(old.slave.value, -1)) == 0, "close old simulator pair");
    std::this_thread::sleep_for(510ms);
    require(!recover() && pool.quarantined(bus), "missing replacement recovered the bus");
    require(!std::filesystem::exists(old.path), "old endpoint still present");
    Simulator fresh(50, DeviceFixture::mock, false);
    require(fresh.path == old.path, "fixture did not provision the same devpts endpoint");
    require(!recover() && pool.quarantined(bus), "recovery skipped its backoff");
    std::this_thread::sleep_for(510ms);
    require(recover() && !pool.quarantined(bus), "fresh PTY did not recover the bus");
    auto reply = std::async(std::launch::async, [&] {
        require(fresh.receive(), "replacement did not receive a request");
        fresh.reply();
    });
    require(fixture.read(pool, 0, output) == ReadStatus::ok && output == fresh.registers,
        "recovered bus did not return the replacement data");
    reply.get();
    emit({{"event", "rtu_check"}, {"buses", fixture.bindings.size()}, {"isolated_timeout", true},
        {"late_reply_blocked", true}, {"same_owner_fresh_pty", true}, {"short_budget_not_sent", true}});
}

struct FleetValues {
    std::uint32_t power_w;
    std::uint32_t daily_wh;
    std::uint32_t total_wh;
};

constexpr FleetValues fleet_values(std::uint8_t station, bool reopened) {
    const auto offset = static_cast<std::uint32_t>(station) + (reopened ? 100U : 0U);
    return {station == 1 ? 0U : 70'000U + 101U * offset, 100U * (12U + offset), 1'000U * (70'000U + 289U * offset)};
}

constexpr auto fleet_identity(std::uint8_t station) {
    auto identity = solar::identity;
    identity[5] = station;
    return identity;
}

// libmodbus's server receive filters a single slave. The PTY peer checks and
// routes the fixed FC04 query itself, then uses libmodbus to send the reply.
using FleetRequest = std::array<std::uint8_t, 8>;

std::uint16_t fleet_crc(std::span<const std::uint8_t> bytes) {
    std::uint16_t crc = 0xffff;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = static_cast<std::uint16_t>((crc >> 1U) ^ ((crc & 1U) != 0U ? 0xa001U : 0U));
        }
    }
    return crc;
}

class FleetPeer {
public:
    const std::filesystem::path& path() const noexcept { return serial_.path; }

    FleetRequest receive() const {
        FleetRequest request{};
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        std::size_t offset = 0;
        while (offset < request.size()) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            require(remaining > 0ms, "fleet request incomplete");
            pollfd ready{serial_.master.value, POLLIN, 0};
            const int events = ::poll(&ready, 1, static_cast<int>(remaining.count()));
            if (events < 0 && errno == EINTR) { continue; }
            require(events == 1 && (ready.revents & POLLIN) != 0, "fleet peer did not receive FC04 request");
            const auto count = ::read(serial_.master.value, request.data() + offset, request.size() - offset);
            if (count < 0 && errno == EINTR) { continue; }
            require(count > 0, "read fleet PTY request");
            offset += static_cast<std::size_t>(count);
        }
        const auto word = [&](std::size_t index) {
            return (static_cast<unsigned>(request[index]) << 8U) | request[index + 1];
        };
        const auto crc = static_cast<unsigned>(request[6]) | (static_cast<unsigned>(request[7]) << 8U);
        const auto address = static_cast<std::uint16_t>(word(2));
        require(crc == fleet_crc(std::span(request).first<6>()), "fleet request CRC");
        require(request[0] >= 1 && request[0] <= 60 && request[1] == MODBUS_FC_READ_INPUT_REGISTERS &&
            word(4) != 0 && word(4) == solar::words_at(address).size(), "fleet request unit or register range");
        return request;
    }

    FleetRequest receive(std::uint8_t station, std::uint16_t address) const {
        const auto request = receive();
        const auto requested_address = (static_cast<unsigned>(request[2]) << 8U) | request[3];
        require(request[0] == station && requested_address == address, "fleet request order");
        return request;
    }

    void reply(const FleetRequest& request, bool reopened, bool exception = false,
        std::optional<std::uint32_t> power_override = std::nullopt, bool invalid_power = false) {
        require(modbus_set_slave(serial_.context.get(), request[0]) == 0, "set fleet reply unit");
        if (exception) {
            require(modbus_reply_exception(serial_.context.get(), request.data(), MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS) > 0,
                "send fleet exception");
            return;
        }
        const auto address = (static_cast<unsigned>(request[2]) << 8U) | request[3];
        if (address == solar::identity_address) {
            std::ranges::copy(fleet_identity(request[0]), serial_.values->tab_input_registers);
        } else {
            auto words = solar::telemetry;
            const auto expected = fleet_values(request[0], reopened);
            const auto meter_units = expected.total_wh / 1'000U;
            words[0] = static_cast<std::uint16_t>(expected.daily_wh / 100U);
            words[1] = static_cast<std::uint16_t>(meter_units);
            words[2] = static_cast<std::uint16_t>(meter_units >> 16U);
            if (invalid_power) {
                words[16] = 0xffff;
                words[28] = 0xffff;
                words[29] = 0xffff;
            } else {
                const auto power = power_override.value_or(expected.power_w);
                words[28] = static_cast<std::uint16_t>(power);
                words[29] = static_cast<std::uint16_t>(power >> 16U);
            }
            std::ranges::copy(words, serial_.values->tab_input_registers + (solar::telemetry_address - solar::identity_address));
        }
        require(modbus_reply(serial_.context.get(), request.data(), static_cast<int>(request.size()), serial_.values.get()) > 0,
            "send fleet read reply");
    }

    bool reply_mx02(const FleetRequest& request, std::atomic_bool& wrong_identity) {
        require(request[0] == unit, "MX02 expected one inverter");
        const auto address = (static_cast<unsigned>(request[2]) << 8U) | request[3];
        const bool identity = address == solar::identity_address;
        auto code = solar::identity;
        if (identity && wrong_identity.exchange(false)) { code[10] = 1; }
        std::ranges::copy(code, serial_.values->tab_input_registers);
        std::ranges::copy(fixtures::mx02::telemetry,
            serial_.values->tab_input_registers + (solar::telemetry_address - solar::identity_address));
        require(modbus_set_slave(serial_.context.get(), unit) == 0 &&
            modbus_reply(serial_.context.get(), request.data(), static_cast<int>(request.size()), serial_.values.get()) > 0,
            "send MX02 simulator reply");
        return identity;
    }

    bool received_unexpected_request() const {
        pollfd ready{serial_.master.value, POLLIN, 0};
        const int events = ::poll(&ready, 1, 20);
        require(events >= 0, "check quarantined fleet bus");
        return events != 0;
    }

private:
    Simulator serial_{0, DeviceFixture::inverter, false};
};

void serve_mx02(const domain::HardwareProfile& hardware) {
    require(hardware.inventory().rs485_ports.size() == 1, "MX02 expects one lab RS485 bus");
    FleetPeer peer;
    std::atomic_bool wrong_identity{}, failed{};
    std::atomic<unsigned> identities{}, telemetry{};
    std::jthread worker([&](std::stop_token stop) {
        try {
            while (!stop.stop_requested()) {
                if (!peer.received_unexpected_request()) { continue; }
                if (peer.reply_mx02(peer.receive(), wrong_identity)) { ++identities; }
                else { ++telemetry; }
            }
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            failed = true;
        }
    });
    emit({{"event", "ready"}, {"pty", peer.path().string()}});
    for (std::string command; std::getline(std::cin, command);) {
        if (command == "quit") { break; }
        if (command == "wrong-identity") { wrong_identity = true; }
        else { require(command == "stats", "invalid MX02 simulator command"); }
        emit({{"event", "stats"}, {"identities", identities.load()}, {"telemetry", telemetry.load()}, {"failed", failed.load()}});
    }
    worker.request_stop();
    worker.join();
    require(!failed, "MX02 simulator failed");
}

void serve_fleet(const domain::HardwareProfile& hardware) {
    const auto& ports = hardware.inventory().rs485_ports;
    require(!ports.empty() && ports.size() <= 2, "fleet simulator needs one or two RS485 buses");
    std::array<FleetPeer, 2> peers;
    std::array<std::array<std::atomic<unsigned>, 60>, 2> telemetry{};
    std::array<std::atomic<std::int64_t>, 60> power_override{};
    for (auto& value : power_override) { value.store(-1); }
    std::array<std::atomic_bool, 60> invalid_override{};
    std::array<std::atomic_bool, 60> exception_override{};
    std::atomic_bool silent{}, send_late{}, failed{};
    std::atomic<unsigned> late_replies{}, suppressed{};
    std::vector<std::jthread> workers;
    Json bindings = Json::array();
    for (std::size_t bus = 0; bus < ports.size(); ++bus) {
        bindings.push_back({{"port_id", ports[bus].id}, {"path", peers[bus].path().string()}});
        workers.emplace_back([&, bus](std::stop_token stop) {
            try {
                std::optional<FleetRequest> withheld;
                while (!stop.stop_requested()) {
                    if (bus == 0 && withheld && send_late.exchange(false)) {
                        peers[bus].reply(*withheld, false);
                        withheld.reset();
                        ++late_replies;
                    }
                    if (!peers[bus].received_unexpected_request()) { continue; }
                    const auto request = peers[bus].receive();
                    if (bus == 0 && silent && request[0] == 30) {
                        withheld = request;
                        ++suppressed;
                        continue;
                    }
                    const auto slot = static_cast<std::size_t>(request[0] - 1);
                    const auto override_w = power_override[slot].load();
                    const auto address = (static_cast<unsigned>(request[2]) << 8U) | request[3];
                    const bool exc = address == solar::telemetry_address && exception_override[slot].load();
                    peers[bus].reply(request, false, exc,
                        override_w >= 0 ? std::optional{static_cast<std::uint32_t>(override_w)} : std::nullopt,
                        invalid_override[slot].load());
                    if (address == solar::telemetry_address) { ++telemetry[bus][slot]; }
                }
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                failed = true;
            }
        });
    }
    emit({{"event", "rtu_simulators_ready"}, {"bindings", bindings}});
    for (std::string command; std::getline(std::cin, command);) {
        if (command == "quit") { break; }
        if (command == "stats") {
            Json rows = Json::array();
            for (std::size_t bus = 0; bus < ports.size(); ++bus) {
                Json counts = Json::array();
                for (const auto& count : telemetry[bus]) { counts.push_back(count.load()); }
                rows.push_back({{"port_id", ports[bus].id}, {"telemetry_replies", std::move(counts)}});
            }
            emit({{"event", "fleet_simulator_stats"}, {"ports", std::move(rows)}, {"suppressed", suppressed.load()},
                {"late", late_replies.load()}, {"failed", failed.load()}});
        } else if (command.starts_with("unit-power ")) {
            const auto payload = Json::parse(std::string_view(command).substr(11));
            const auto station = payload.at("unit").get<std::uint64_t>();
            const auto watts = payload.at("watts").get<std::int64_t>();
            require(station >= 1 && station <= 60 && watts >= 0 && watts <= 100000, "invalid unit-power command");
            const auto slot = static_cast<std::size_t>(station - 1);
            power_override[slot].store(watts);
            invalid_override[slot].store(false);
            exception_override[slot].store(false);
            emit({{"event", "simulator_changed"}, {"unit", station}, {"watts", watts}});
        } else if (command.starts_with("unit-invalid ")) {
            const auto payload = Json::parse(std::string_view(command).substr(13));
            const auto station = payload.at("unit").get<std::uint64_t>();
            const auto active = payload.value("invalid", true);
            require(station >= 1 && station <= 60, "invalid unit-invalid command");
            const auto slot = static_cast<std::size_t>(station - 1);
            invalid_override[slot].store(active);
            if (active) { exception_override[slot].store(false); }
            emit({{"event", "simulator_changed"}, {"unit", station}, {"invalid", active}});
        } else if (command.starts_with("unit-exception ")) {
            const auto payload = Json::parse(std::string_view(command).substr(15));
            const auto station = payload.at("unit").get<std::uint64_t>();
            const auto active = payload.value("exception", true);
            require(station >= 1 && station <= 60, "invalid unit-exception command");
            const auto slot = static_cast<std::size_t>(station - 1);
            exception_override[slot].store(active);
            emit({{"event", "simulator_changed"}, {"unit", station}, {"exception", active}});
        } else {
            require(command == "silence" || command == "late" || command == "restore", "invalid fleet simulator command");
            if (command == "late") { send_late = true; }
            else { silent = command == "silence"; }
            emit({{"event", "simulator_changed"}});
        }
    }
    for (auto& worker : workers) { worker.request_stop(); }
    workers.clear();
    require(!failed, "fleet simulator failed");
    emit({{"event", "rtu_simulators_stopped"}});
}

std::shared_ptr<const domain::DeviceSnapshot> publish_fleet_block(const profiles::ModbusReadProfile& profile,
    lab::DeviceSnapshotProbe& probe, profiles::BlockRead result, std::span<const std::uint16_t> words,
    domain::DeviceSnapshot::TimePoint sampled_at) {
    std::vector<domain::PointSample> samples(profile.point_count());
    require(profile.decode_block(0, result, words, sampled_at, samples) == samples.size(), "decode fleet block");
    return probe.publish(sampled_at, std::move(samples));
}

domain::DeviceSnapshot::TimePoint poll_fleet_inverter(modbus::PtyRtuPool& pool, std::string_view bus,
    const platform::SteadyClock& clock, const profiles::ModbusReadProfile& profile, std::uint8_t station, bool reopened,
    lab::DeviceSnapshotProbe& probe) {
    const platform::ResourceOperation op{clock, clock.now() + 700ms, {}};
    const auto expected_identity = fleet_identity(station);
    std::array<std::uint16_t, solar::identity.size()> identity{};
    require(pool.read_input(bus, station, solar::identity_address, identity, op) == ReadStatus::ok &&
        profile.matches_device(identity) && identity == expected_identity, "fleet identity mismatch");
    std::array<std::uint16_t, solar::telemetry.size()> words{};
    require(pool.read_input(bus, station, solar::telemetry_address, words, op) == ReadStatus::ok, "fleet telemetry read failed");
    const auto sampled_at = clock.now();
    const auto view = publish_fleet_block(profile, probe, profiles::BlockRead::received, words, sampled_at);
    const auto expected = fleet_values(station, reopened);
    const auto expect = [&](domain::PointId id, double value) {
        const auto actual = view->read({id, 0}, sampled_at, 1s);
        require(actual && actual->quality == domain::PointQuality::good && actual->value == value &&
            actual->sampled_at == sampled_at, "fleet decoded value, timestamp or quality mismatch");
    };
    expect(domain::PointId::active_power_total, expected.power_w);
    expect(domain::PointId::daily_energy_generated, expected.daily_wh);
    expect(domain::PointId::total_energy_generated, expected.total_wh);
    require(view->stamp().binding.device_id == station && view->quality(sampled_at, 1s) == domain::SnapshotQuality::good,
        "fleet snapshot binding or quality");
    const auto stale = view->read({domain::PointId::active_power_total, 0}, sampled_at + 2s, 1s);
    require(stale && stale->quality == domain::PointQuality::stale && !stale->value && stale->sampled_at == sampled_at,
        "fleet expired value was usable");
    return sampled_at;
}

void sweep_fleet(FleetPeer& peer, modbus::PtyRtuPool& pool, std::string_view bus, const platform::SteadyClock& clock,
    const profiles::ModbusReadProfile& profile, std::uint8_t size, bool reopened = false) {
    constexpr unsigned measured_sweeps = 5;
    auto server = std::async(std::launch::async, [&] {
        for (unsigned sweep = 0; sweep <= measured_sweeps; ++sweep) {
            for (std::uint8_t station = 1; station <= size; ++station) {
                peer.reply(peer.receive(station, solar::identity_address), reopened);
                peer.reply(peer.receive(station, solar::telemetry_address), reopened);
            }
        }
    });
    std::vector<std::unique_ptr<lab::DeviceSnapshotProbe>> probes;
    for (std::uint8_t station = 1; station <= size; ++station) {
        probes.push_back(std::make_unique<lab::DeviceSnapshotProbe>(station));
    }
    std::vector<domain::DeviceSnapshot::TimePoint> previous(size);
    using Microseconds = std::chrono::microseconds;
    const auto elapsed_us = [](auto duration) { return std::chrono::duration_cast<Microseconds>(duration).count(); };
    std::vector<Microseconds::rep> sweep_times, observation_intervals;
    for (unsigned sweep = 0; sweep <= measured_sweeps; ++sweep) {
        const auto start = clock.now();
        for (std::uint8_t station = 1; station <= size; ++station) {
            const auto index = static_cast<std::size_t>(station - 1);
            const auto sampled_at = poll_fleet_inverter(pool, bus, clock, profile, station, reopened, *probes[index]);
            if (sweep != 0) { observation_intervals.push_back(elapsed_us(sampled_at - previous[index])); }
            previous[index] = sampled_at;
        }
        if (sweep != 0) { sweep_times.push_back(elapsed_us(clock.now() - start)); }
    }
    server.get();
    Json readings = Json::array();
    for (std::uint8_t station = 1; station <= size; ++station) {
        const auto expected = fleet_values(station, reopened);
        readings.push_back({{"unit_id", station}, {"active_power_w", expected.power_w},
            {"generated_daily_wh", expected.daily_wh}, {"generated_total_wh", expected.total_wh}});
    }
    std::ranges::sort(observation_intervals);
    const auto nearest_rank = [&](std::size_t percent) {
        return observation_intervals[(observation_intervals.size() * percent + 99) / 100 - 1];
    };
    emit({{"event", "rtu_fleet_sweeps"}, {"devices", size}, {"reopened", reopened}, {"warmup_sweeps", 1},
        {"measured_sweeps", measured_sweeps}, {"passed_reads", 2U * size * (measured_sweeps + 1)},
        {"sweep_us", sweep_times}, {"observation_interval_samples", observation_intervals.size()},
        {"interval_p50_us", nearest_rank(50)}, {"interval_p95_us", nearest_rank(95)},
        {"interval_max_us", observation_intervals.back()}, {"verified_readings", readings}});
}

void check_fleet_faults(FleetPeer& peer, modbus::PtyRtuPool& pool, std::string_view bus, const platform::SteadyClock& clock,
    const profiles::ModbusReadProfile& profile) {
    constexpr std::uint8_t fault_station = 30;
    constexpr std::uint8_t next_station = fault_station + 1;
    static constexpr std::uint16_t untouched_word = 0xaaaa;
    auto test_failed_read = [&](ReadStatus expected, profiles::BlockRead result, domain::PointQuality quality) {
        std::array<std::uint16_t, solar::telemetry.size()> words;
        words.fill(untouched_word);
        require(pool.read_input(bus, fault_station, solar::telemetry_address, words, {clock, clock.now() + 700ms, {}}) == expected &&
            std::ranges::all_of(words, [](auto word) { return word == untouched_word; }), "fleet failed read changed output");
        lab::DeviceSnapshotProbe probe(fault_station);
        const auto now = clock.now();
        const auto view = publish_fleet_block(profile, probe, result, words, now);
        const auto power = view->read({domain::PointId::active_power_total, 0}, now, 1s);
        require(power && power->quality == quality && !power->value &&
            view->quality(now, 1s) == domain::SnapshotQuality::unavailable, "fleet failed read produced usable data");
    };

    auto healthy_after_exception = std::async(std::launch::async, [&] {
        peer.reply(peer.receive(fault_station, solar::telemetry_address), false, true);
        peer.reply(peer.receive(next_station, solar::identity_address), false);
        peer.reply(peer.receive(next_station, solar::telemetry_address), false);
    });
    test_failed_read(ReadStatus::exception, profiles::BlockRead::configuration_error, domain::PointQuality::configuration_error);
    lab::DeviceSnapshotProbe next(next_station);
    (void)poll_fleet_inverter(pool, bus, clock, profile, next_station, false, next);
    healthy_after_exception.get();

    std::promise<void> timed_out;
    auto release = timed_out.get_future();
    auto late_reply = std::async(std::launch::async, [&] {
        const auto request = peer.receive(fault_station, solar::telemetry_address);
        require(release.wait_for(2s) == std::future_status::ready, "fleet timeout was not observed");
        peer.reply(request, false);
    });
    const auto timeout_start = clock.now();
    test_failed_read(ReadStatus::timeout, profiles::BlockRead::communication_error, domain::PointQuality::communication_error);
    const auto timeout_ms = std::chrono::duration_cast<std::chrono::milliseconds>(clock.now() - timeout_start).count();
    timed_out.set_value();
    late_reply.get();
    std::array<std::uint16_t, solar::identity.size()> words;
    words.fill(untouched_word);
    require(pool.read_input(bus, next_station, solar::identity_address, words, {clock, clock.now() + 700ms, {}}) == ReadStatus::quarantined &&
        std::ranges::all_of(words, [](auto word) { return word == untouched_word; }) && !peer.received_unexpected_request(),
        "late fleet response allowed a transaction on a quarantined bus");
    emit({{"event", "rtu_fleet_faults"}, {"exception_unit", fault_station}, {"good_after_exception_unit", next_station},
        {"timeout_unit", fault_station}, {"timeout_ms", timeout_ms}, {"late_reply_sent", true}, {"quarantine_blocked_tx", true}});
}

void check_fleet(const domain::HardwareProfile& hardware, const profiles::ModbusReadProfile& profile) {
    const auto& ports = hardware.inventory().rs485_ports;
    require(ports.size() == 1, "fleet fixture needs one RS485 bus");
    const auto& bus = ports.front().id;
    const auto identity = profile.identity();
    require(profile.function() == profiles::ReadFunction::input_registers && profile.transport() == profiles::ReadTransport::rtu &&
        profile.id() == "sungrow.string-inverter" && profile.variant() == "sg33cx" &&
        identity && identity->address == solar::identity_address && identity->count == solar::identity.size() &&
        profile.blocks().size() == 1 && profile.blocks().front().address == solar::telemetry_address &&
        profile.blocks().front().count == solar::telemetry.size() && profile.point_count() == 5, "invalid fleet SG33CX profile");

    platform::SteadyClock clock;
    FleetPeer peer;
    const std::array bindings{modbus::PtyBinding{bus, peer.path()}};
    {
        modbus::PtyRtuPool pool(hardware, bindings);
        for (const auto size : std::array<std::uint8_t, 4>{1, 32, 33, 60}) {
            sweep_fleet(peer, pool, bus, clock, profile, size);
        }
        check_fleet_faults(peer, pool, bus, clock, profile);
    }
    {
        Descriptor released{::open(peer.path().c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC)};
        require(released.value >= 0 && ::flock(released.value, LOCK_EX | LOCK_NB) == 0, "fleet owner did not release the old PTY");
    }
    FleetPeer reopened;
    require(reopened.path() != peer.path(), "fleet did not open a fresh PTY");
    const std::array new_binding{modbus::PtyBinding{bus, reopened.path()}};
    modbus::PtyRtuPool new_pool(hardware, new_binding);
    sweep_fleet(reopened, new_pool, bus, clock, profile, 60, true);
    emit({{"event", "rtu_fleet_recovered"}, {"old_owner_released", true}, {"fresh_pty", true}, {"devices", 60}});
}

void verify_inverter_identity(const Fixture& fixture, modbus::PtyRtuPool& pool, std::size_t index,
    const profiles::ModbusReadProfile& profile, std::stop_token stop) {
    const auto identity = profile.identity();
    require(identity.has_value(), "SG33CX profile requires a device code probe");
    std::array<std::uint16_t, profiles::max_registers_per_block> input{};
    const auto words = std::span(input).first(identity->count);
    for (const bool correct : {false, true}) {
        const auto status = pool.read_input(fixture.bindings[index].port_id, unit, identity->address, words,
            {fixture.clock, fixture.clock.now() + 700ms, stop});
        if (stop.stop_requested()) { return; }
        require(status == ReadStatus::ok && profile.matches_device(words) == correct, "SG33CX identity check failed");
    }
}

std::optional<domain::SnapshotQuality> poll_profile(const Fixture& fixture, modbus::PtyRtuPool& pool, std::size_t index,
    const profiles::ModbusReadProfile& profile, lab::DeviceSnapshotProbe& snapshot, std::stop_token stop) {
    using domain::PointId;
    using domain::PointQuality;
    using profiles::BlockRead;
    const platform::ResourceOperation operation{fixture.clock, fixture.clock.now() + 700ms, stop};
    const bool inverter = profile.function() == profiles::ReadFunction::input_registers;
    const auto read = inverter ? &modbus::PtyRtuPool::read_input : &modbus::PtyRtuPool::read_holding;
    std::vector<domain::PointSample> samples(profile.point_count());
    std::array<std::uint16_t, profiles::max_registers_per_block> input{};
    std::size_t decoded = 0;
    bool missing_frequency = false;
    for (std::size_t block_index = 0; block_index < profile.blocks().size(); ++block_index) {
        const auto& block = profile.blocks()[block_index];
        const auto words = std::span(input).first(block.count);
        const auto status = (pool.*read)(fixture.bindings[index].port_id, unit, block.address, words, operation);
        if (stop.stop_requested()) { return std::nullopt; }
        require(status == ReadStatus::ok || (!inverter && status == ReadStatus::exception && block.address == gold::frequency_address),
            "unexpected profile transport status");
        missing_frequency |= status == ReadStatus::exception;
        const auto count = profile.decode_block(block_index, status == ReadStatus::ok ? BlockRead::received : BlockRead::configuration_error,
            words, fixture.clock.now(), std::span(samples).subspan(decoded));
        require(count.has_value(), "profile decode dimensions");
        decoded += *count;
    }
    require(decoded == 5U, "profile decoded point count");
    const auto now = fixture.clock.now();
    const auto view = snapshot.publish(now, std::move(samples));
    const auto expect = [&](PointId id, std::optional<double> value, PointQuality quality) {
        const auto observed = view->read({id, 0}, now, 1s);
        require(observed && observed->quality == quality && observed->value == value, "profile golden value or quality mismatch");
    };
    bool partial = missing_frequency;
    auto stable_point = PointId::active_energy_imported;
    if (inverter) {
        stable_point = PointId::daily_energy_generated;
        const auto voltage = view->read({PointId::voltage_l1_n, 0}, now, 1s);
        partial = voltage && voltage->quality == PointQuality::invalid_value;
        expect(PointId::daily_energy_generated, solar::generated_daily_wh, PointQuality::good);
        expect(PointId::total_energy_generated, solar::generated_total_wh, PointQuality::good);
        expect(PointId::voltage_l1_n, partial ? std::nullopt : std::optional(solar::voltage_v),
            partial ? PointQuality::invalid_value : PointQuality::good);
        if (!fixture.simulators[index]->dynamic_power || partial) {
            expect(PointId::active_power_total, partial ? std::nullopt : std::optional(solar::active_power_w),
                partial ? PointQuality::invalid_value : PointQuality::good);
        } else {
            const auto power = view->read({PointId::active_power_total, 0}, now, 1s);
            require(power && power->quality == PointQuality::good && power->value, "missing SG33CX power observation");
        }
        expect(PointId::frequency, solar::frequency_hz, PointQuality::good);
    } else {
        expect(PointId::active_energy_imported, gold::imported_wh, PointQuality::good);
        expect(PointId::active_energy_exported, gold::exported_wh, PointQuality::good);
        expect(PointId::voltage_l1_n, gold::voltage_v, PointQuality::good);
        if (fixture.simulators[index]->dynamic_power) {
            const auto power = view->read({PointId::active_power_total, 0}, now, 1s);
            require(power && (power->quality == PointQuality::good ||
                (fixture.simulators[index]->kind == DeviceFixture::branch && power->quality == PointQuality::invalid_value)),
                "unexpected CT03 meter quality");
            partial |= power->quality == PointQuality::invalid_value;
        } else {
            expect(PointId::active_power_total, gold::active_power_w, PointQuality::good);
        }
        if (missing_frequency) { expect(PointId::frequency, {}, PointQuality::configuration_error); }
        else { expect(PointId::frequency, gold::frequency_hz, PointQuality::good); }
    }
    const auto expired = view->read({stable_point, 0}, now + 2s, 1s);
    require(expired && expired->quality == PointQuality::stale && !expired->value, "profile stale value exposed");
    const auto quality = view->quality(now, 1s);
    require(quality == (partial ? domain::SnapshotQuality::partial : domain::SnapshotQuality::good), "profile snapshot quality");
    return quality;
}

void serve_simulators(const Fixture& fixture, bool alarm_mode) {
    std::atomic_bool failed{}, pcc_fault{}, pcc_silent{}, pv_invalid{};
    std::atomic_bool pcc_slow{};
    std::atomic_uint slow_replies{};
    if (alarm_mode) {
        for (const auto& simulator : fixture.simulators) { simulator->wrong_identity = false; }
    }
    std::vector<std::jthread> peers;
    for (std::size_t index = 0; index < fixture.bindings.size(); ++index) {
        peers.emplace_back([&, index](std::stop_token stop) {
            try {
                auto& simulator = *fixture.simulators[index];
                while (!stop.stop_requested()) {
                    if (simulator.receive() && !(is_meter(simulator.kind) && pcc_silent.load())) {
                        const bool slow = simulator.kind == DeviceFixture::meter && pcc_slow.load();
                        if (slow) { std::this_thread::sleep_for(325ms); }
                        simulator.reply(is_meter(simulator.kind) && pcc_fault.load(),
                            alarm_mode ? std::optional{pv_invalid.load()} : std::nullopt);
                        if (slow) { ++slow_replies; }
                    }
                }
            } catch (const std::exception& error) { std::cerr << error.what() << '\n'; failed = true; }
        });
    }
    Json bindings = Json::array();
    for (const auto& binding : fixture.bindings) { bindings.push_back({{"port_id", binding.port_id}, {"path", binding.endpoint.string()}}); }
    emit({{"event", "rtu_simulators_ready"}, {"bindings", bindings}});
    for (std::string command; std::getline(std::cin, command);) {
        if (command == "quit") { break; }
        if (command == "pcc-slow" || command == "pcc-timing") {
            if (command == "pcc-slow") { pcc_slow = true; }
            emit({{"event", "simulator_timing"}, {"slow_replies", slow_replies.load()}});
            continue;
        }
        if (alarm_mode && command.starts_with("pv-load ")) {
            const auto value = Json::parse(command.substr(8));
            require(value.is_number_integer() && value >= 0 && value <= 100000, "invalid PV watts");
            for (const auto& simulator : fixture.simulators) {
                if (simulator->kind == DeviceFixture::inverter) { simulator->active_power_w = value.get<std::int32_t>(); }
            }
            emit({{"event", "simulator_changed"}, {"pv_w", value}});
            continue;
        }
        if (alarm_mode && (command == "pv-invalid" || command == "pv-restore")) {
            pv_invalid = command == "pv-invalid";
            emit({{"event", "simulator_changed"}, {"pv_invalid", pv_invalid.load()}});
            continue;
        }
        require(command == "pcc-fault" || command == "pcc-restore" || command == "pcc-silence", "invalid simulator command");
        pcc_fault = command == "pcc-fault";
        pcc_silent = command == "pcc-silence";
        pcc_slow = false;
        emit({{"event", "simulator_changed"}, {"pcc_fault", pcc_fault.load()}, {"pcc_silent", pcc_silent.load()}});
    }
    for (auto& peer : peers) { peer.request_stop(); }
    peers.clear();
    require(!failed, "RTU simulator failed");
    emit({{"event", "rtu_simulators_stopped"}});
}

void serve(const domain::HardwareProfile& profile, const Fixture& fixture, bool snapshots,
    const profiles::ModbusReadProfile* meter, const profiles::ModbusReadProfile* inverter, bool site_power, bool dynamic) {
    modbus::PtyRtuPool pool(profile, fixture.bindings);
    std::vector<std::atomic<unsigned>> counts(fixture.bindings.size());
    std::atomic<bool> failed{};
    struct ProfileCounts { std::atomic<unsigned> good{}, partial{}; };
    ProfileCounts meter_counts, inverter_counts, branch_counts;
    lab::DeviceSnapshotProbe::Latest meter_power, inverter_power, branch_power;
    std::vector<std::jthread> peers, readers;
    for (std::size_t index = 0; index < fixture.bindings.size(); ++index) {
        peers.emplace_back([&, index](std::stop_token stop) {
            try {
                auto& simulator = *fixture.simulators[index];
                while (!stop.stop_requested() && !failed) {
                    if (simulator.receive()) { simulator.reply(); }
                }
            } catch (const std::exception& error) { std::cerr << error.what() << '\n'; failed = true; }
        });
        readers.emplace_back([&, index](std::stop_token stop) {
            try {
                const auto kind = fixture.simulators[index]->kind;
                std::optional<lab::DeviceSnapshotProbe> snapshot;
                if (snapshots) {
                    const auto& id = fixture.bindings[index].port_id;
                    require(id == "rs485_1" || id == "rs485_2" || id == "rs485_3", "no snapshot fixture mapping for RS485 ID");
                    lab::DeviceSnapshotProbe::Latest* latest = nullptr;
                    if (site_power && kind != DeviceFixture::mock) {
                        latest = kind == DeviceFixture::inverter ? &inverter_power :
                            kind == DeviceFixture::branch ? &branch_power : &meter_power;
                    }
                    snapshot.emplace(id == "rs485_1" ? 101U : (id == "rs485_2" ? 102U : 103U), latest);
                }
                if (kind == DeviceFixture::inverter) { verify_inverter_identity(fixture, pool, index, *inverter, stop); }
                while (!stop.stop_requested() && !failed) {
                    if (kind != DeviceFixture::mock) {
                        auto& observed = kind == DeviceFixture::inverter ? inverter_counts :
                            kind == DeviceFixture::branch ? branch_counts : meter_counts;
                        const auto& device = kind == DeviceFixture::inverter ? *inverter : *meter;
                        const auto quality = poll_profile(fixture, pool, index, device, *snapshot, stop);
                        if (!quality) { return; }
                        if (*quality == domain::SnapshotQuality::good) { ++observed.good; }
                        else { ++observed.partial; }
                    } else {
                        Words output = untouched;
                        const auto status = fixture.read(pool, index, output, 700ms, stop);
                        if (status == ReadStatus::cancelled && stop.stop_requested()) { return; }
                        require(status == ReadStatus::ok && output == fixture.simulators[index]->registers, "steady RTU read failed");
                        if (snapshot) {
                            const auto sampled_at = fixture.clock.now();
                            std::array<std::uint16_t, 1> absent{0xbeef};
                            const auto optional_status = pool.read_holding(fixture.bindings[index].port_id, unit, 2, absent,
                                {fixture.clock, fixture.clock.now() + 700ms, stop});
                            if (optional_status == ReadStatus::cancelled && stop.stop_requested()) { return; }
                            require(optional_status == ReadStatus::exception && absent[0] == 0xbeef, "optional RTU register should be absent");
                            snapshot->observe(sampled_at, fixture.clock.now(), output, true);
                        }
                    }
                    ++counts[index];
                    std::this_thread::sleep_for(125ms);
                }
            } catch (const std::exception& error) { std::cerr << error.what() << '\n'; failed = true; }
        });
    }
    const auto deadline = fixture.clock.now() + 3s;
    while (!failed && fixture.clock.now() < deadline &&
        std::any_of(counts.begin(), counts.end(), [](const auto& count) { return count.load() == 0; })) {
        std::this_thread::sleep_for(10ms);
    }
    require(!failed && std::all_of(counts.begin(), counts.end(), [](const auto& count) { return count.load() > 0; }),
        "RTU workload did not start");
    emit({{"event", "rtu_ready"}, {"buses", fixture.bindings.size()}});
    const auto emit_counts = [&](std::string_view event) {
        Json reads = Json::object();
        for (std::size_t index = 0; index < fixture.bindings.size(); ++index) {
            reads[fixture.bindings[index].port_id] = counts[index].load();
        }
        Json result{{"event", event}, {"reads", std::move(reads)}, {"snapshot_probe", snapshots}};
        const auto report = [](const profiles::ModbusReadProfile& device, std::string_view bus, const ProfileCounts& counts) {
            return Json{{"bus", bus}, {"profile_id", device.id()}, {"profile_revision", device.revision()},
                {"good", counts.good.load()}, {"partial", counts.partial.load()}};
        };
        if (meter) { result["meter"] = report(*meter, meter_bus_id, meter_counts); }
        if (inverter) {
            result["inverter"] = report(*inverter, inverter_bus_id, inverter_counts);
            result["inverter"]["identity_verified"] = inverter_counts.good + inverter_counts.partial > 0;
        }
        if (dynamic) { result["branch"] = report(*meter, branch_bus_id, branch_counts); }
        emit(result);
    };
    std::string command;
    while (std::getline(std::cin, command) && command != "quit") {
        require(!failed, "RTU fixture failed before stats");
        if (site_power && (command == "site-power" || command == "evn-power" || command == "solarbk-power")) {
            constexpr auto point = domain::PointId::active_power_total;
            using Points = std::span<const domain::PointId>;
            const bool solarbk = command == "solarbk-power";
            const auto meter_points = solarbk ? Points(lab::solarbk_meter_points) :
                command == "evn-power" ? Points(lab::grid_projection_points) : Points{};
            auto samples = Json::array({
                lab::project_site_power(meter_power, point, meter_points),
                lab::project_site_power(inverter_power, point, solarbk ? Points(lab::solarbk_inverter_points) : Points{})});
            if (dynamic) { samples.push_back(lab::project_site_power(branch_power, point, solarbk ? meter_points : Points{})); }
            emit({{"event", "rtu_power"}, {"samples", std::move(samples)}});
        } else if (dynamic && command.starts_with("load ") && command.size() <= 160) {
            const auto load = Json::parse(std::string_view(command).substr(5));
            const auto watts = [&](std::string_view name, std::int32_t minimum) {
                const auto& value = load.at(name);
                require(value.is_number_integer(), "load power must be integer W");
                const auto reading = value.get<std::int64_t>();
                require(reading >= minimum && reading <= 100000, "load power outside lab range");
                return static_cast<std::int32_t>(reading);
            };
            const auto pcc = watts("pcc", -100000);
            const auto pv = watts("pv", 0);
            const auto branch = load.at("branch").is_null() ? missing_power : watts("branch", -100000);
            for (const auto& simulator : fixture.simulators) {
                if (simulator->kind != DeviceFixture::mock) {
                    simulator->active_power_w.store(simulator->kind == DeviceFixture::inverter ? pv :
                        simulator->kind == DeviceFixture::branch ? branch : pcc);
                }
            }
            const auto applied = std::chrono::duration_cast<std::chrono::nanoseconds>(fixture.clock.now().time_since_epoch());
            emit({{"event", "load_set"}, {"at_ns", applied.count()}});
        } else {
            require(command == "stats", "expected read counts from an active workload");
            emit_counts("rtu_stats");
        }
    }
    require(command == "quit", "expected workload shutdown");
    for (auto& reader : readers) { reader.request_stop(); }
    readers.clear();
    peers.clear();
    require(!failed, "RTU workload failed before shutdown");
    if (snapshots) {
        require(std::all_of(counts.begin(), counts.end(), [](const auto& count) { return count.load() >= 4; }),
            "RTU snapshot did not publish a new epoch");
    }
    if (meter) { require(meter_counts.good > 0 && meter_counts.partial > 0, "PM5300 fixture did not cover both qualities"); }
    if (inverter) { require(inverter_counts.good > 0 && inverter_counts.partial > 0, "SG33CX fixture did not cover both qualities"); }
    emit_counts("rtu_stopped");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 3, "usage: sbk-edge-dv01-rtu-lab MODE HARDWARE_JSON [METER_PROFILE [INVERTER_PROFILE]]");
        const std::string_view mode = argv[1];
        if (mode == "serve-fleet" || mode == "serve-mx02") {
            require(argc == 3, "usage: sbk-edge-dv01-rtu-lab serve-fleet HARDWARE_JSON");
            const auto hardware = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(argv[2]);
            require(hardware.valid(), "invalid fleet hardware profile");
            if (mode == "serve-mx02") { serve_mx02(*hardware.profile); }
            else { serve_fleet(*hardware.profile); }
            return 0;
        }
        if (mode == "check-fleet") {
            require(argc == 4, "usage: sbk-edge-dv01-rtu-lab check-fleet HARDWARE_JSON INVERTER_PROFILE");
            const auto hardware = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(argv[2]);
            const auto inverter = profiles::load_modbus_read_profile_file(argv[3]);
            require(hardware.valid() && inverter.profile, "invalid fleet hardware or inverter profile");
            check_fleet(*hardware.profile, *inverter.profile);
            return 0;
        }
        const bool dynamic = mode == "serve-control-limits";
        const bool site_power = mode == "serve-site-power" || dynamic;
        const bool alarm_mode = mode == "serve-alarm-simulators";
        const bool use_inverter = mode == "serve-profiles" || mode == "serve-simulators" || alarm_mode || site_power;
        const bool use_meter = mode == "serve-meter" || use_inverter;
        require(argc == 3 + static_cast<int>(use_meter) + static_cast<int>(use_inverter), "unexpected DV01 fixture arguments");
        const auto profile = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(argv[2]);
        require(profile.valid(), "invalid DV01 hardware profile");
        const auto meter = use_meter ? profiles::load_modbus_read_profile_file(argv[3]) : profiles::ReadProfileLoad{};
        require(!use_meter || (meter.profile && meter.profile->id() == "schneider.pm5300" &&
            meter.profile->function() == profiles::ReadFunction::holding_registers), "invalid PM5300 profile");
        const auto inverter = use_inverter ? profiles::load_modbus_read_profile_file(argv[4]) : profiles::ReadProfileLoad{};
        require(!use_inverter || (inverter.profile && inverter.profile->id() == "sungrow.string-inverter" &&
            inverter.profile->variant() == "sg33cx" && inverter.profile->function() == profiles::ReadFunction::input_registers),
            "invalid SG33CX profile");
        const Fixture fixture(*profile.profile, use_meter, use_inverter, dynamic, alarm_mode);
        if (mode == "check") { check(*profile.profile, fixture); }
        else if (mode == "serve-simulators" || alarm_mode) { serve_simulators(fixture, alarm_mode); }
        else if (mode == "serve" || mode == "serve-snapshot" || use_meter) {
            serve(*profile.profile, fixture, mode != "serve", meter.profile.get(), inverter.profile.get(), site_power, dynamic);
        }
        else { throw std::runtime_error("unknown DV01 fixture mode"); }
        return 0;
    } catch (const std::exception& error) {
        emit({{"event", "lab_failure"}, {"reason", error.what()}});
        return 1;
    }
}
