#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/modbus/pty_rtu_pool.hpp>
#include <sbk_edge/profiles/modbus_read_profile.hpp>

#include "device-snapshot-lab.hpp"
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
#include <vector>
#include <fcntl.h>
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

    void reply(bool exception = false) {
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
            words[16] = invalid_inverter_values ? 0xffff : solar::telemetry[16];
            words[28] = invalid_inverter_values ? 0xffff : solar::telemetry[28];
            words[29] = invalid_inverter_values ? 0xffff : solar::telemetry[29];
            if (dynamic_power && !invalid_inverter_values) {
                const auto watts = static_cast<std::uint32_t>(active_power_w.load());
                words[28] = static_cast<std::uint16_t>(watts);
                words[29] = static_cast<std::uint16_t>(watts >> 16U);
            }
            invalid_inverter_values = !invalid_inverter_values;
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

    explicit Fixture(const domain::HardwareProfile& profile, bool meter = false, bool inverter = false, bool dynamic = false) {
        for (const auto& port : profile.inventory().rs485_ports) {
            const auto kind = dynamic && port.id == branch_bus_id ? DeviceFixture::branch : meter && port.id == meter_bus_id ? DeviceFixture::meter :
                (inverter && port.id == inverter_bus_id ? DeviceFixture::inverter : DeviceFixture::mock);
            auto simulator = std::make_unique<Simulator>(simulators.size(), kind, dynamic);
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
    fixture.simulators.front()->reply();
    require(fixture.read(pool, 0, output) == ReadStatus::quarantined && output == untouched, "late response could be reused");
    emit({{"event", "rtu_check"}, {"buses", fixture.bindings.size()}, {"isolated_timeout", true}});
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

void serve_simulators(const Fixture& fixture) {
    std::atomic_bool failed{}, pcc_fault{}, pcc_silent{};
    std::vector<std::jthread> peers;
    for (std::size_t index = 0; index < fixture.bindings.size(); ++index) {
        peers.emplace_back([&, index](std::stop_token stop) {
            try {
                auto& simulator = *fixture.simulators[index];
                while (!stop.stop_requested()) {
                    if (simulator.receive() && !(is_meter(simulator.kind) && pcc_silent.load())) {
                        simulator.reply(is_meter(simulator.kind) && pcc_fault.load());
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
        require(command == "pcc-fault" || command == "pcc-restore" || command == "pcc-silence", "invalid simulator command");
        pcc_fault = command == "pcc-fault";
        pcc_silent = command == "pcc-silence";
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
        const bool dynamic = mode == "serve-control-limits";
        const bool site_power = mode == "serve-site-power" || dynamic;
        const bool use_inverter = mode == "serve-profiles" || mode == "serve-simulators" || site_power;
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
        const Fixture fixture(*profile.profile, use_meter, use_inverter, dynamic);
        if (mode == "check") { check(*profile.profile, fixture); }
        else if (mode == "serve-simulators") { serve_simulators(fixture); }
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
