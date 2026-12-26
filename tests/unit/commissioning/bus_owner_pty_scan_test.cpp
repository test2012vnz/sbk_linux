// OP06 Đường 1 · Mục 2A: BoundedScanner -> BusOwnerScanAdapter -> bus owner PTY thật (openpty) với khung
// Modbus RTU FC03/FC04 + CRC-16 thật. Không dùng libmodbus.

#include <sbk_edge/commissioning/bus_owner_scan_adapter.hpp>
#include <sbk_edge/commissioning/bounded_scanner.hpp>
#include <sbk_edge/commissioning/commissioning_engine.hpp>

#include <gtest/gtest.h>

#include <poll.h>
#include <pty.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace sbk::edge::commissioning;
using Clock = std::chrono::steady_clock;

std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i) {
        crc = static_cast<std::uint16_t>(crc ^ data[i]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1U) != 0 ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001U) : static_cast<std::uint16_t>(crc >> 1);
        }
    }
    return crc;
}

void append_crc(std::vector<std::uint8_t>& frame, bool corrupt = false) {
    auto crc = crc16(frame.data(), frame.size());
    if (corrupt) { crc = static_cast<std::uint16_t>(crc ^ 0xFFFFU); }
    frame.push_back(static_cast<std::uint8_t>(crc & 0xFFU));
    frame.push_back(static_cast<std::uint8_t>(crc >> 8));
}

bool write_all(int fd, const std::vector<std::uint8_t>& data) {
    std::size_t done = 0;
    while (done < data.size()) {
        const auto n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) { continue; }
        if (n <= 0) { return false; }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

std::size_t open_fd_count() {
    std::size_t n = 0;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator("/proc/self/fd")) { ++n; }
    return n;
}

enum class SlaveMode { normal, silent, exception, bad_crc };
struct SlaveModel {
    SlaveMode mode{SlaveMode::silent};
    std::map<std::pair<std::uint8_t, std::uint16_t>, std::uint16_t> regs;  // (fc, addr) -> value
};

// Một cặp PTY: owner dùng đầu slave như cổng nối tiếp, responder thread đóng vai thiết bị trên đầu master.
class PtyBus {
public:
    explicit PtyBus(std::map<std::uint8_t, SlaveModel> slaves) : slaves_(std::move(slaves)) {
        EXPECT_EQ(::openpty(&master_, &slave_, nullptr, nullptr, nullptr), 0);
        termios tio{};
        ::tcgetattr(slave_, &tio);
        ::cfmakeraw(&tio);
        ::tcsetattr(slave_, TCSANOW, &tio);
        responder_ = std::thread([this] { run(); });
    }
    ~PtyBus() {
        quit_ = true;
        if (responder_.joinable()) { responder_.join(); }
        if (master_ >= 0) { ::close(master_); }
        if (slave_ >= 0) { ::close(slave_); }
    }
    PtyBus(const PtyBus&) = delete;
    PtyBus& operator=(const PtyBus&) = delete;

    int slave_fd() const { return slave_; }
    std::uint64_t bytes_received() const { return bytes_rx_.load(); }
    std::atomic<bool> quarantined{false};
    std::atomic<int> in_flight{0};
    std::atomic<int> max_in_flight{0};
    std::atomic<std::uint64_t> bytes_sent_by_owner{0};

private:
    void run() {
        std::vector<std::uint8_t> buf;
        while (!quit_) {
            pollfd p{master_, POLLIN, 0};
            if (::poll(&p, 1, 5) <= 0 || (p.revents & POLLIN) == 0) { continue; }
            std::uint8_t tmp[64];
            const auto n = ::read(master_, tmp, sizeof(tmp));
            if (n <= 0) { continue; }
            bytes_rx_ += static_cast<std::uint64_t>(n);
            buf.insert(buf.end(), tmp, tmp + n);
            while (buf.size() >= 8) {
                const auto crc = static_cast<std::uint16_t>(buf[6] | (buf[7] << 8));
                if (crc != crc16(buf.data(), 6)) { buf.erase(buf.begin()); continue; }
                handle({buf.begin(), buf.begin() + 8});
                buf.erase(buf.begin(), buf.begin() + 8);
            }
        }
    }
    void handle(const std::vector<std::uint8_t>& req) {
        const auto it = slaves_.find(req[0]);
        if (it == slaves_.end() || it->second.mode == SlaveMode::silent) { return; }
        const auto fc = req[1];
        const auto addr = static_cast<std::uint16_t>((req[2] << 8) | req[3]);
        const auto count = static_cast<std::uint16_t>((req[4] << 8) | req[5]);
        std::vector<std::uint8_t> rsp{req[0]};
        if (it->second.mode == SlaveMode::exception) {
            rsp.push_back(static_cast<std::uint8_t>(fc | 0x80U));
            rsp.push_back(2);
            append_crc(rsp);
        } else {
            rsp.push_back(fc);
            rsp.push_back(static_cast<std::uint8_t>(count * 2U));
            for (std::uint16_t i = 0; i < count; ++i) {
                const auto r = it->second.regs.find({fc, static_cast<std::uint16_t>(addr + i)});
                const std::uint16_t v = r == it->second.regs.end() ? 0 : r->second;
                rsp.push_back(static_cast<std::uint8_t>(v >> 8));
                rsp.push_back(static_cast<std::uint8_t>(v & 0xFFU));
            }
            append_crc(rsp, it->second.mode == SlaveMode::bad_crc);
        }
        (void)write_all(master_, rsp);
    }

    int master_{-1};
    int slave_{-1};
    std::map<std::uint8_t, SlaveModel> slaves_;  // bất biến sau khi responder chạy
    std::thread responder_;
    std::atomic<bool> quit_{false};
    std::atomic<std::uint64_t> bytes_rx_{0};
};

class PtyModbusRtuBusOwner final : public RegisterBusOwner {
public:
    PtyBus& add(const std::string& id, std::map<std::uint8_t, SlaveModel> slaves) {
        auto& slot = buses_[id];
        slot = std::make_unique<PtyBus>(std::move(slaves));
        return *slot;
    }
    PtyBus& bus(const std::string& id) { return *buses_.at(id); }
    int max_concurrent(const std::string& id) { return bus(id).max_in_flight.load(); }

    bool owns_bus(std::string_view id) const noexcept override { return buses_.find(id) != buses_.end(); }
    bool bus_quarantined(std::string_view id) const noexcept override {
        const auto it = buses_.find(id);
        return it != buses_.end() && it->second->quarantined.load();
    }

    BusReadOutcome read_registers(std::string_view id, RegisterBank bank, std::uint8_t unit, std::uint16_t start,
                                  std::span<std::uint16_t> out, std::uint32_t timeout_ms, std::stop_token stop) override {
        const auto it = buses_.find(id);
        if (it == buses_.end()) { return {BusReadError::unknown_bus, 0, 0}; }
        PtyBus& b = *it->second;
        if (b.quarantined.load()) { return {BusReadError::quarantined, 0, 0}; }
        const int now_in = ++b.in_flight;
        int seen = b.max_in_flight.load();
        while (now_in > seen && !b.max_in_flight.compare_exchange_weak(seen, now_in)) {}
        struct Done { PtyBus& b; ~Done() { --b.in_flight; } } done{b};

        const auto result = transact(b, bank, unit, start, out, timeout_ms, stop);
        if (after_read) { after_read(); }
        return result;
    }
    std::function<void()> after_read;

private:
    BusReadOutcome transact(PtyBus& b, RegisterBank bank, std::uint8_t unit, std::uint16_t start,
                            std::span<std::uint16_t> out, std::uint32_t timeout_ms, std::stop_token stop) {
        const auto t0 = Clock::now();
        const auto rtt = [&] {
            return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
        };
        const std::uint8_t fc = bank == RegisterBank::holding ? 3 : 4;
        std::vector<std::uint8_t> req{unit, fc, static_cast<std::uint8_t>(start >> 8), static_cast<std::uint8_t>(start & 0xFFU),
            static_cast<std::uint8_t>(out.size() >> 8), static_cast<std::uint8_t>(out.size() & 0xFFU)};
        append_crc(req);
        ::tcflush(b.slave_fd(), TCIOFLUSH);
        b.bytes_sent_by_owner += req.size();
        if (!write_all(b.slave_fd(), req)) { return {BusReadError::io_error, rtt(), 0}; }

        const auto deadline = t0 + std::chrono::milliseconds(timeout_ms);
        std::vector<std::uint8_t> rx;
        auto needed = [&]() -> std::size_t {
            if (rx.size() < 3) { return 5; }
            return (rx[1] & 0x80U) != 0 ? 5 : static_cast<std::size_t>(5U + rx[2]);
        };
        while (rx.size() < needed()) {
            if (stop.stop_requested()) { return {BusReadError::cancelled, rtt(), 0}; }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (left <= 0) { return {BusReadError::timeout, rtt(), 0}; }
            pollfd p{b.slave_fd(), POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(std::min<long long>(left, 5))) <= 0) { continue; }
            std::uint8_t tmp[64];
            const auto n = ::read(b.slave_fd(), tmp, sizeof(tmp));
            if (n <= 0) { return {BusReadError::io_error, rtt(), 0}; }
            rx.insert(rx.end(), tmp, tmp + n);
        }
        const auto len = rx.size();
        const auto crc = static_cast<std::uint16_t>(rx[len - 2] | (rx[len - 1] << 8));
        if (crc != crc16(rx.data(), len - 2)) { return {BusReadError::crc_error, rtt(), 0}; }
        if (rx[0] != unit || (rx[1] & 0x7FU) != fc) { return {BusReadError::io_error, rtt(), 0}; }
        if ((rx[1] & 0x80U) != 0) { return {BusReadError::exception_response, rtt(), rx[2]}; }
        if (rx[2] != out.size() * 2U) { return {BusReadError::io_error, rtt(), 0}; }
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = static_cast<std::uint16_t>((rx[3 + 2 * i] << 8) | rx[4 + 2 * i]);
        }
        return {BusReadError::none, rtt(), 0};
    }

    std::map<std::string, std::unique_ptr<PtyBus>, std::less<>> buses_;
};

SlaveModel meter_pm5300() {
    return SlaveModel{SlaveMode::normal, {{{3, 100}, 0x5300}}};
}
SlaveModel inverter_sg33cx() {
    return SlaveModel{SlaveMode::normal, {{{3, 100}, 0x1234}, {{4, 5000}, 0x3300}}};
}
SlaveModel generic_exception() { return SlaveModel{SlaveMode::exception, {}}; }
SlaveModel silent() { return SlaveModel{SlaveMode::silent, {}}; }

std::vector<ProbeSignature> signatures() {
    return {ProbeSignature{"PM5300", RegisterBank::holding, 100, 1, std::uint16_t{0x5300}},
            ProbeSignature{"SG33CX", RegisterBank::input, 5000, 1, std::uint16_t{0x3300}}};
}

Endpoint rtu(const std::string& bus, std::uint16_t unit) {
    return Endpoint{EndpointTransport::rs485, bus, {}, 0, unit};
}

ScanLimits limits(std::uint32_t per_probe_ms = 150) {
    return ScanLimits{.max_targets = 32, .max_probes_per_sec = 100, .per_probe_timeout_ms = per_probe_ms,
                      .max_duration_ms = 20000};
}

const DiscoveredEndpoint* find(const ScanResult& r, const std::string& bus, std::uint16_t unit) {
    for (const auto& e : r.endpoints) {
        if (e.endpoint.bus_id == bus && e.endpoint.unit_id == unit) { return &e; }
    }
    return nullptr;
}

TEST(Op06PtyScan, DiscoversMultipleRtuDevicesOverRealPty) {
    const auto fds_before = open_fd_count();
    {
        PtyModbusRtuBusOwner owner;
        owner.add("rs485-1", {{1, meter_pm5300()}, {2, inverter_sg33cx()}, {3, generic_exception()}, {4, silent()}});
        SteadyScanClock clock;
        BusOwnerScanAdapter adapter(owner, signatures(), clock);
        BoundedScanner scanner(adapter, clock);
        const auto timeout = limits().per_probe_timeout_ms;
        const auto r = scanner.scan({rtu("rs485-1", 1), rtu("rs485-1", 2), rtu("rs485-1", 3), rtu("rs485-1", 4)}, limits(),
                                    std::stop_token{});
        ASSERT_EQ(r.status, ScanStatus::completed);
        EXPECT_EQ(r.found_count, 3U);
        ASSERT_EQ(r.endpoints.size(), 4U);
        EXPECT_EQ(find(r, "rs485-1", 1)->model_hint, "PM5300");
        EXPECT_EQ(find(r, "rs485-1", 2)->model_hint, "SG33CX");
        EXPECT_EQ(find(r, "rs485-1", 3)->model_hint, "generic_modbus_rtu");
        for (std::uint16_t u = 1; u <= 3; ++u) {
            EXPECT_TRUE(find(r, "rs485-1", u)->reachable) << u;
            EXPECT_LE(find(r, "rs485-1", u)->rtt_ms, timeout) << u;
        }
        EXPECT_FALSE(find(r, "rs485-1", 4)->reachable);
        EXPECT_EQ(find(r, "rs485-1", 4)->error_code, "timeout");
        EXPECT_EQ(owner.max_concurrent("rs485-1"), 1);
        EXPECT_EQ(adapter.probe_count(), 4U);
    }
    EXPECT_EQ(open_fd_count(), fds_before);
}

TEST(Op06PtyScan, RejectsUnknownBusQuarantinedBusAndTcpEndpoint) {
    PtyModbusRtuBusOwner owner;
    owner.add("rs485-1", {{1, meter_pm5300()}});
    owner.add("rs485-q", {{1, meter_pm5300()}}).quarantined = true;
    SteadyScanClock clock;
    BusOwnerScanAdapter adapter(owner, signatures(), clock);
    BoundedScanner scanner(adapter, clock);
    const Endpoint tcp{EndpointTransport::modbus_tcp, {}, "10.0.0.20", 502, 1};
    const auto r = scanner.scan({rtu("rs485-9", 1), rtu("rs485-q", 1), tcp}, limits(), std::stop_token{});
    ASSERT_EQ(r.status, ScanStatus::completed);
    ASSERT_EQ(r.endpoints.size(), 3U);
    EXPECT_EQ(r.endpoints[0].error_code, "unknown_bus");
    EXPECT_EQ(r.endpoints[1].error_code, "bus_quarantined");
    EXPECT_EQ(r.endpoints[2].error_code, "unsupported_transport");
    EXPECT_EQ(r.found_count, 0U);
    EXPECT_EQ(owner.bus("rs485-q").bytes_sent_by_owner.load(), 0U);
    EXPECT_EQ(owner.bus("rs485-q").bytes_received(), 0U);
    EXPECT_EQ(owner.bus("rs485-1").bytes_received(), 0U);
    EXPECT_EQ(adapter.probe_count(), 0U);
}

TEST(Op06PtyScan, CorruptedCrcFrameHandledFailClosed) {
    PtyModbusRtuBusOwner owner;
    owner.add("rs485-1", {{5, SlaveModel{SlaveMode::bad_crc, {{{3, 100}, 0x5300}}}}, {6, meter_pm5300()}});
    SteadyScanClock clock;
    BusOwnerScanAdapter adapter(owner, signatures(), clock);
    BoundedScanner scanner(adapter, clock);
    const auto r = scanner.scan({rtu("rs485-1", 5), rtu("rs485-1", 6)}, limits(), std::stop_token{});
    ASSERT_EQ(r.endpoints.size(), 2U);
    EXPECT_FALSE(r.endpoints[0].reachable);
    EXPECT_EQ(r.endpoints[0].error_code, "crc_error");
    EXPECT_TRUE(r.endpoints[1].reachable);
    EXPECT_EQ(r.found_count, 1U);
}

TEST(Op06PtyScan, ImmediateCancelViaStopTokenMidScan) {
    PtyModbusRtuBusOwner owner;
    std::map<std::uint8_t, SlaveModel> slaves{{1, meter_pm5300()}, {2, meter_pm5300()}};
    for (std::uint8_t u = 3; u <= 10; ++u) { slaves[u] = silent(); }
    owner.add("rs485-1", slaves);
    SteadyScanClock clock;
    BusOwnerScanAdapter adapter(owner, signatures(), clock);
    BoundedScanner scanner(adapter, clock);
    std::stop_source source;
    std::atomic<int> reads{0};
    owner.after_read = [&] {
        if (++reads == 2) { source.request_stop(); }
    };
    std::vector<Endpoint> targets;
    for (std::uint16_t u = 1; u <= 10; ++u) { targets.push_back(rtu("rs485-1", u)); }
    const auto started = Clock::now();
    const auto r = scanner.scan(targets, limits(), source.get_token());
    EXPECT_EQ(r.status, ScanStatus::cancelled);
    // B5: hủy xảy ra trong lúc đọc unit 2 => unit 2 bị loại (cancelled), chỉ unit 1 được ghi nhận.
    EXPECT_EQ(r.found_count, 1U);
    EXPECT_EQ(r.probed_count, 1U);
    ASSERT_NE(find(r, "rs485-1", 1), nullptr);
    EXPECT_TRUE(find(r, "rs485-1", 1)->reachable);
    EXPECT_EQ(find(r, "rs485-1", 2), nullptr);
    EXPECT_LT(Clock::now() - started, std::chrono::milliseconds(1000));  // không chờ 8 unit im lặng
    EXPECT_EQ(reads.load(), 2);
}

TEST(Op06PtyScan, FeedScanResultsIntoCommissioningEngine) {
    PtyModbusRtuBusOwner owner;
    owner.add("rs485-1", {{1, meter_pm5300()}, {2, inverter_sg33cx()}, {3, generic_exception()}, {4, silent()}});
    SteadyScanClock clock;
    BusOwnerScanAdapter adapter(owner, signatures(), clock);
    BoundedScanner scanner(adapter, clock);
    const auto r = scanner.scan({rtu("rs485-1", 1), rtu("rs485-1", 2), rtu("rs485-1", 3), rtu("rs485-1", 4)}, limits(),
                                std::stop_token{});
    ASSERT_EQ(r.found_count, 3U);

    std::vector<DeviceBinding> bindings;
    for (const auto& found : r.endpoints) {
        if (!found.reachable) { continue; }
        DeviceBinding b;
        b.device_id = "dev-" + std::to_string(found.endpoint.unit_id);
        b.role = found.model_hint == "PM5300" ? DeviceRole::pcc_meter : DeviceRole::pv_inverter;
        b.profile_id = "lab." + found.model_hint;
        b.profile_version = "1";
        b.transport = found.endpoint.transport;
        b.bus_id = found.endpoint.bus_id;
        b.unit_id = found.endpoint.unit_id;
        b.rated_kw = 10.0;
        bindings.push_back(std::move(b));
    }
    CommissioningLimits cl;
    cl.max_devices = 8;
    cl.max_devices_per_rs485_bus = 4;
    cl.allowed_bus_ids = {"rs485-1"};
    cl.max_rtt_ms = 500;
    cl.min_consecutive_good_cycles = 3;
    CommissioningEngine engine(cl);
    const auto bound = engine.set_bindings(std::string(64, 'a'), bindings, 10);
    ASSERT_TRUE(bound.ok) << binding_error_name(bound.error) << " " << bound.detail;
    EXPECT_EQ(bound.binding_digest.size(), 64U);
    EXPECT_EQ(engine.status().inventory, GateStatus::passed);
}

TEST(Op06PtyScan, ConcurrentTwoPtyBusesTSan) {
    const auto fds_before = open_fd_count();
    {
        PtyModbusRtuBusOwner owner;
        owner.add("rs485-1", {{1, meter_pm5300()}, {2, inverter_sg33cx()}, {3, generic_exception()}});
        owner.add("rs485-2", {{1, meter_pm5300()}, {2, meter_pm5300()}, {3, silent()}});
        SteadyScanClock clock;
        BusOwnerScanAdapter adapter(owner, signatures(), clock);
        std::atomic<int> failures{0};
        const auto scan_bus = [&](const std::string& bus, std::size_t expect_found) {
            BoundedScanner scanner(adapter, clock);
            for (int round = 0; round < 5; ++round) {
                const auto r = scanner.scan({rtu(bus, 1), rtu(bus, 2), rtu(bus, 3)}, limits(100), std::stop_token{});
                if (r.status != ScanStatus::completed || r.found_count != expect_found) { ++failures; }
            }
        };
        std::thread a([&] { scan_bus("rs485-1", 3); });
        std::thread b([&] { scan_bus("rs485-2", 2); });
        std::thread c([&] { scan_bus("rs485-1", 3); });
        a.join(); b.join(); c.join();
        EXPECT_EQ(failures.load(), 0);
        EXPECT_EQ(owner.max_concurrent("rs485-1"), 1);
        EXPECT_EQ(owner.max_concurrent("rs485-2"), 1);
        EXPECT_EQ(adapter.probe_count(), 45U);
    }
    EXPECT_EQ(open_fd_count(), fds_before);
}

TEST(Op06PtyScan, ConstructorValidatesSignatures) {
    PtyModbusRtuBusOwner owner;
    SteadyScanClock clock;
    EXPECT_THROW(BusOwnerScanAdapter(owner, {}, clock), std::invalid_argument);
    EXPECT_THROW(BusOwnerScanAdapter(owner, {ProbeSignature{"", RegisterBank::holding, 0, 1, std::nullopt}}, clock),
                 std::invalid_argument);
    EXPECT_THROW(BusOwnerScanAdapter(owner, {ProbeSignature{"a\nb", RegisterBank::holding, 0, 1, std::nullopt}}, clock),
                 std::invalid_argument);
    EXPECT_THROW(BusOwnerScanAdapter(owner, {ProbeSignature{"x", RegisterBank::holding, 0, 0, std::nullopt}}, clock),
                 std::invalid_argument);
    EXPECT_THROW(BusOwnerScanAdapter(owner, {ProbeSignature{"x", RegisterBank::holding, 0, 17, std::nullopt}}, clock),
                 std::invalid_argument);
}

}  // namespace
