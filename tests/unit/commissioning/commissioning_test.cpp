// OP06 + MX01: bounded scanner, binding validation, preflight/shadow gate và report hash.
#include <sbk_edge/commissioning/bounded_scanner.hpp>
#include <sbk_edge/commissioning/bus_owner_scan_adapter.hpp>
#include <sbk_edge/commissioning/commissioning_engine.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <functional>
#include <limits>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace sbk::edge::commissioning {
namespace {

using domain::PointQuality;
using json = nlohmann::json;

// ---------------------------------------------------------------- scanner fixtures

// Đồng hồ ảo: wait_until đẩy thời gian tới hạn ngay, có hook để mô phỏng cancel lúc chờ.
class FakeClock final : public ScanClock {
public:
    std::uint64_t now_ms() override { return now_; }
    bool wait_until_ms(std::uint64_t deadline_ms, std::stop_token stop) override {
        ++waits_;
        if (on_wait_) on_wait_(waits_);
        if (stop.stop_requested()) return false;
        if (deadline_ms > now_) now_ = deadline_ms;
        return true;
    }
    void advance(std::uint64_t ms) { now_ += ms; }

    std::uint64_t now_{1000};
    int waits_{0};
    std::function<void(int)> on_wait_;
};

class FakeBackend final : public ScanProbeBackend {
public:
    explicit FakeBackend(FakeClock& clock) : clock_(clock) {}
    ProbeResult probe(const Endpoint& endpoint, std::uint32_t timeout_ms, std::stop_token) override {
        starts_.push_back(clock_.now_ms());
        timeouts_.push_back(timeout_ms);
        probed_.push_back(endpoint);
        if (on_probe_) on_probe_(starts_.size());
        clock_.advance(probe_cost_ms_);
        ProbeResult result;
        if (reachable_.contains(endpoint_key(endpoint))) {
            result.reachable = true;
            result.model_hint = "dpm380";
            result.firmware_hint = "1.2";
            result.rtt_ms = rtt_ms_;
        } else {
            result.error_code = "no_response";
        }
        return result;
    }

    FakeClock& clock_;
    std::set<std::string> reachable_;
    std::vector<std::uint64_t> starts_;
    std::vector<std::uint32_t> timeouts_;
    std::vector<Endpoint> probed_;
    std::function<void(std::size_t)> on_probe_;
    std::uint64_t probe_cost_ms_{5};
    std::uint32_t rtt_ms_{5};
};

Endpoint rtu(const std::string& bus, std::uint16_t unit) {
    return Endpoint{EndpointTransport::rs485, bus, {}, 0, unit};
}
Endpoint tcp(const std::string& host, std::uint16_t port, std::uint16_t unit) {
    return Endpoint{EndpointTransport::modbus_tcp, {}, host, port, unit};
}

ScanLimits scan_limits() {
    return ScanLimits{.max_targets = 16, .max_probes_per_sec = 4, .per_probe_timeout_ms = 200,
                      .max_duration_ms = 60000};
}

// ---------------------------------------------------------------- engine fixtures

CommissioningLimits engine_limits() {
    CommissioningLimits limits;
    limits.max_devices = 4;
    limits.max_devices_per_rs485_bus = 2;
    limits.allowed_bus_ids = {"rs485_1", "rs485_2"};
    limits.max_rtt_ms = 500;
    limits.min_consecutive_good_cycles = 3;
    limits.power_tolerance_ratio = 0.1;
    return limits;
}

DeviceBinding meter(const std::string& id = "meter-1", std::uint16_t unit = 1) {
    return DeviceBinding{.device_id = id, .role = DeviceRole::pcc_meter, .profile_id = "mikro.dpm380",
                         .profile_version = "1", .transport = EndpointTransport::rs485,
                         .bus_id = "rs485_1", .host = {}, .port = 0, .unit_id = unit, .rated_kw = 100.0};
}
DeviceBinding inverter(const std::string& id = "pv-1", std::uint16_t unit = 2) {
    return DeviceBinding{.device_id = id, .role = DeviceRole::pv_inverter, .profile_id = "sungrow.string",
                         .profile_version = "3", .transport = EndpointTransport::rs485,
                         .bus_id = "rs485_1", .host = {}, .port = 0, .unit_id = unit, .rated_kw = 50.0};
}
DeviceBinding tcp_pcs(const std::string& id = "pcs-1") {
    return DeviceBinding{.device_id = id, .role = DeviceRole::bess_pcs, .profile_id = "sungrow.pcs",
                         .profile_version = "2", .transport = EndpointTransport::modbus_tcp,
                         .bus_id = {}, .host = "10.0.0.20", .port = 502, .unit_id = 1, .rated_kw = 30.0};
}

const std::string kHardwareHash(64, 'a');

PreflightSample good_preflight() {
    return PreflightSample{.quality = PointQuality::good, .stale = false, .unit_and_sign_verified = true,
                           .read_rtt_ms = 40};
}

ShadowObservation shadow_obs(const std::vector<DeviceBinding>& bindings, double pv_kw = 20.0) {
    ShadowObservation obs;
    for (const DeviceBinding& b : bindings) {
        ShadowDeviceSample s{.device_id = b.device_id, .quality = PointQuality::good, .stale = false,
                             .communication_error = false, .active_power_kw = std::nullopt};
        if (b.role == DeviceRole::pv_inverter) s.active_power_kw = pv_kw;
        if (b.role == DeviceRole::pcc_meter) s.active_power_kw = -pv_kw;
        if (b.role == DeviceRole::bess_pcs) s.active_power_kw = 0.0;
        obs.devices.push_back(std::move(s));
    }
    return obs;
}

// Đưa engine tới full gate trên bindings.
void commission_fully(CommissioningEngine& engine, const std::vector<DeviceBinding>& bindings) {
    const BindingResult bound = engine.set_bindings(kHardwareHash, bindings, 10);
    ASSERT_TRUE(bound.ok) << binding_error_name(bound.error);
    for (const DeviceBinding& b : bindings) {
        ASSERT_EQ(engine.record_preflight_sample(b.device_id, good_preflight(), 20), PreflightOutcome::passed);
    }
    for (int i = 0; i < 3; ++i) {
        ASSERT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 30U + static_cast<unsigned>(i)),
                  ShadowOutcome::good_cycle);
    }
    ASSERT_TRUE(engine.control_enable_eligible());
}

// ---------------------------------------------------------------- 1. scanner

TEST(Op06Scanner, BoundedScanRateLimitCancelAndBounds) {
    // Rate-limit: 4 probe/giây -> cách nhau >= 250 ms theo đồng hồ monotonic.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        backend.reachable_ = {endpoint_key(rtu("rs485_1", 2)), endpoint_key(tcp("10.0.0.20", 502, 1))};
        BoundedScanner scanner(backend, clock);
        const std::vector<Endpoint> targets = {rtu("rs485_1", 1), rtu("rs485_1", 2), tcp("10.0.0.20", 502, 1),
                                               rtu("rs485_2", 3), rtu("rs485_2", 4)};
        const ScanResult result = scanner.scan(targets, scan_limits(), std::stop_token{});
        ASSERT_EQ(result.status, ScanStatus::completed);
        EXPECT_EQ(result.probed_count, 5U);
        EXPECT_EQ(result.found_count, 2U);
        ASSERT_EQ(backend.starts_.size(), 5U);
        for (std::size_t i = 1; i < backend.starts_.size(); ++i) {
            EXPECT_GE(backend.starts_[i] - backend.starts_[i - 1], 250U) << "probe " << i;
        }
        EXPECT_GE(result.elapsed_ms, 4U * 250U);
        ASSERT_EQ(result.endpoints.size(), 5U);
        EXPECT_TRUE(result.endpoints[1].reachable);
        EXPECT_EQ(result.endpoints[1].model_hint, "dpm380");
        EXPECT_EQ(result.endpoints[1].firmware_hint, "1.2");
        EXPECT_EQ(result.endpoints[1].rtt_ms, 5U);
        EXPECT_FALSE(result.endpoints[0].reachable);
        EXPECT_EQ(result.endpoints[0].error_code, "no_response");
        for (const auto timeout : backend.timeouts_) EXPECT_EQ(timeout, 200U);
    }
    // Cancel giữa vòng scan: dừng ngay, trả kết quả đã thu được.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        backend.reachable_ = {endpoint_key(rtu("rs485_1", 1))};
        std::stop_source source;
        backend.on_probe_ = [&](std::size_t n) {
            if (n == 3) source.request_stop();
        };
        BoundedScanner scanner(backend, clock);
        const std::vector<Endpoint> targets = {rtu("rs485_1", 1), rtu("rs485_1", 2), rtu("rs485_1", 3),
                                               rtu("rs485_1", 4), rtu("rs485_1", 5)};
        const ScanResult result = scanner.scan(targets, scan_limits(), source.get_token());
        EXPECT_EQ(result.status, ScanStatus::cancelled);
        // B5: probe đang chạy khi hủy bị loại bỏ (không tính vào kết quả); không probe sau khi cancel.
        EXPECT_EQ(result.probed_count, 2U);
        EXPECT_EQ(result.found_count, 1U);
        EXPECT_EQ(result.endpoints.size(), 2U);
        EXPECT_EQ(backend.starts_.size(), 3U);
    }
    // Cancel trong lúc chờ rate-limit.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        std::stop_source source;
        clock.on_wait_ = [&](int n) {
            if (n == 2) source.request_stop();
        };
        BoundedScanner scanner(backend, clock);
        const ScanResult result =
            scanner.scan({rtu("rs485_1", 1), rtu("rs485_1", 2), rtu("rs485_1", 3)}, scan_limits(), source.get_token());
        EXPECT_EQ(result.status, ScanStatus::cancelled);
        EXPECT_EQ(result.probed_count, 2U);
    }
    // Đã cancel từ trước: không probe nào.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        std::stop_source source;
        source.request_stop();
        BoundedScanner scanner(backend, clock);
        const ScanResult result = scanner.scan({rtu("rs485_1", 1)}, scan_limits(), source.get_token());
        EXPECT_EQ(result.status, ScanStatus::cancelled);
        EXPECT_EQ(result.probed_count, 0U);
        EXPECT_TRUE(backend.starts_.empty());
    }
    // Giới hạn thời lượng tổng: dừng với duration_exceeded, giữ kết quả đã có.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        ScanLimits limits = scan_limits();
        limits.max_duration_ms = 600;  // chỉ đủ probe ở 0, 250, 500
        BoundedScanner scanner(backend, clock);
        std::vector<Endpoint> targets;
        for (std::uint16_t u = 1; u <= 8; ++u) targets.push_back(rtu("rs485_1", u));
        const ScanResult result = scanner.scan(targets, limits, std::stop_token{});
        EXPECT_EQ(result.status, ScanStatus::duration_exceeded);
        EXPECT_LT(result.probed_count, targets.size());
        EXPECT_GE(result.probed_count, 1U);
        EXPECT_LE(result.elapsed_ms, 600U);
    }
    // Phản hồi trễ quá timeout không được tính là tìm thấy.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        backend.reachable_ = {endpoint_key(rtu("rs485_1", 1))};
        backend.rtt_ms_ = 900;
        BoundedScanner scanner(backend, clock);
        const ScanResult result = scanner.scan({rtu("rs485_1", 1)}, scan_limits(), std::stop_token{});
        EXPECT_EQ(result.found_count, 0U);
        EXPECT_EQ(result.endpoints[0].error_code, "probe_timeout");
    }
    // Chặn: vượt max_targets, danh sách rỗng, trùng đích, endpoint sai, limits sai.
    {
        FakeClock clock;
        FakeBackend backend(clock);
        BoundedScanner scanner(backend, clock);
        ScanLimits limits = scan_limits();
        limits.max_targets = 2;
        EXPECT_EQ(scanner.scan({rtu("rs485_1", 1), rtu("rs485_1", 2), rtu("rs485_1", 3)}, limits, {}).error_code,
                  "too_many_targets");
        EXPECT_EQ(scanner.scan({}, scan_limits(), {}).error_code, "empty_targets");
        const ScanResult dup = scanner.scan({rtu("rs485_1", 1), tcp("h", 502, 1), rtu("rs485_1", 1)}, scan_limits(), {});
        EXPECT_EQ(dup.status, ScanStatus::invalid_request);
        EXPECT_EQ(dup.error_code, "duplicate_endpoint");
        EXPECT_EQ(scanner.scan({rtu("rs485_1", 0)}, scan_limits(), {}).error_code, "invalid_endpoint");
        EXPECT_EQ(scanner.scan({rtu("", 1)}, scan_limits(), {}).error_code, "invalid_endpoint");
        EXPECT_EQ(scanner.scan({tcp("h", 0, 1)}, scan_limits(), {}).error_code, "invalid_endpoint");
        limits = scan_limits();
        limits.max_probes_per_sec = 0;
        EXPECT_EQ(scanner.scan({rtu("rs485_1", 1)}, limits, {}).error_code, "invalid_limits");
        EXPECT_TRUE(backend.starts_.empty());  // yêu cầu không hợp lệ không chạm bus
    }
}

// ---------------------------------------------------------------- 2. binding validation

// B5 ca 5a: phản hồi đến sau hạn (51 ms > 50 ms) không bị kẹp về 50 ms và không được báo tìm thấy.
class SlowBusOwner final : public RegisterBusOwner {
public:
    explicit SlowBusOwner(FakeClock& clock) : clock_(clock) {}
    bool owns_bus(std::string_view) const noexcept override { return true; }
    bool bus_quarantined(std::string_view) const noexcept override { return false; }
    BusReadOutcome read_registers(std::string_view, RegisterBank, std::uint8_t, std::uint16_t,
                                  std::span<std::uint16_t> output, std::uint32_t, std::stop_token) override {
        clock_.advance(cost_ms_);
        if (on_read_) on_read_();
        for (auto& word : output) word = 1;
        BusReadOutcome out;
        out.error = BusReadError::none;
        return out;
    }
    FakeClock& clock_;
    std::uint64_t cost_ms_{51};
    std::function<void()> on_read_;
};

TEST(Op06Scanner, LateResponseIsNotClampedAndNeverReportedAsFound) {
    FakeClock clock;
    SlowBusOwner owner(clock);
    BusOwnerScanAdapter adapter(owner, {ProbeSignature{"dpm380", RegisterBank::holding, 0, 1, std::nullopt}}, clock);
    const auto late = adapter.probe(rtu("rs485_1", 1), 50, std::stop_token{});
    EXPECT_FALSE(late.reachable);
    EXPECT_EQ(late.error_code, "timeout");
    EXPECT_EQ(late.rtt_ms, 51U) << "rtt phải giữ thời gian đo thật, không kẹp về 50";
    owner.cost_ms_ = 50;  // đúng hạn thì vẫn tìm thấy
    const auto on_time = adapter.probe(rtu("rs485_1", 1), 50, std::stop_token{});
    EXPECT_TRUE(on_time.reachable);
    EXPECT_EQ(on_time.rtt_ms, 50U);

    owner.cost_ms_ = 51;
    BoundedScanner scanner(adapter, clock);
    ScanLimits limits = scan_limits();
    limits.per_probe_timeout_ms = 50;
    const ScanResult result = scanner.scan({rtu("rs485_1", 1)}, limits, std::stop_token{});
    EXPECT_EQ(result.status, ScanStatus::completed);
    EXPECT_EQ(result.found_count, 0U);
    ASSERT_EQ(result.endpoints.size(), 1U);
    EXPECT_FALSE(result.endpoints[0].reachable);
    EXPECT_GE(result.endpoints[0].rtt_ms, 51U);
}

TEST(Op06Scanner, ScannerRejectsBackendThatUnderReportsRtt) {
    // Backend tự khai rtt 5 ms nhưng đồng hồ scanner đo 300 ms > hạn 200 ms: không được tính là tìm thấy.
    FakeClock clock;
    FakeBackend backend(clock);
    backend.reachable_ = {endpoint_key(rtu("rs485_1", 1))};
    backend.probe_cost_ms_ = 300;
    backend.rtt_ms_ = 5;
    BoundedScanner scanner(backend, clock);
    const ScanResult result = scanner.scan({rtu("rs485_1", 1)}, scan_limits(), std::stop_token{});
    EXPECT_EQ(result.found_count, 0U);
    ASSERT_EQ(result.endpoints.size(), 1U);
    EXPECT_FALSE(result.endpoints[0].reachable);
    EXPECT_EQ(result.endpoints[0].error_code, "probe_timeout");
    EXPECT_GE(result.endpoints[0].rtt_ms, 300U);
}

// B5 ca 5b: hủy đúng lúc probe cuối cùng trả về => cancelled, không phải completed.
TEST(Op06Scanner, CancelDuringLastProbeReportsCancelled) {
    {
        FakeClock clock;
        FakeBackend backend(clock);
        backend.reachable_ = {endpoint_key(rtu("rs485_1", 1))};
        std::stop_source source;
        backend.on_probe_ = [&](std::size_t) { source.request_stop(); };
        BoundedScanner scanner(backend, clock);
        const ScanResult result = scanner.scan({rtu("rs485_1", 1)}, scan_limits(), source.get_token());
        EXPECT_EQ(result.status, ScanStatus::cancelled);
    }
    {
        // Qua adapter: bus owner thấy stop trong lúc đọc, probe cuối trả "cancelled".
        FakeClock clock;
        SlowBusOwner owner(clock);
        owner.cost_ms_ = 5;
        std::stop_source source;
        owner.on_read_ = [&] { source.request_stop(); };
        BusOwnerScanAdapter adapter(owner, {ProbeSignature{"dpm380", RegisterBank::holding, 0, 1, std::nullopt}}, clock);
        BoundedScanner scanner(adapter, clock);
        const ScanResult result = scanner.scan({rtu("rs485_1", 1), rtu("rs485_1", 2)}, scan_limits(), source.get_token());
        EXPECT_EQ(result.status, ScanStatus::cancelled);
        EXPECT_EQ(result.found_count, 0U);
    }
}

TEST(Mx01Binding, BindingValidationRejectsDuplicateIdEndpointUnknownBusAndCapacity) {
    CommissioningEngine engine(engine_limits());
    const auto expect_error = [&](std::vector<DeviceBinding> bindings, BindingError error) {
        const BindingResult r = engine.set_bindings(kHardwareHash, std::move(bindings), 1);
        EXPECT_FALSE(r.ok);
        EXPECT_EQ(r.error, error) << binding_error_name(r.error);
        EXPECT_TRUE(r.binding_digest.empty());
    };
    expect_error({meter("a", 1), inverter("a", 2)}, BindingError::duplicate_device_id);
    expect_error({meter("a", 1), inverter("b", 1)}, BindingError::duplicate_endpoint);  // cùng bus + unit
    {
        DeviceBinding t1 = tcp_pcs("t1");
        DeviceBinding t2 = tcp_pcs("t2");
        expect_error({t1, t2}, BindingError::duplicate_endpoint);  // cùng host/port/unit
        t2.unit_id = 2;
        EXPECT_TRUE(engine.set_bindings(kHardwareHash, {t1, t2}, 1).ok);  // khác unit thì hợp lệ
    }
    {
        DeviceBinding other_bus = inverter("b", 1);
        other_bus.bus_id = "rs485_2";  // cùng unit nhưng khác bus: hợp lệ
        EXPECT_TRUE(engine.set_bindings(kHardwareHash, {meter("a", 1), other_bus}, 1).ok);
    }
    {
        DeviceBinding bad_bus = meter("a", 1);
        bad_bus.bus_id = "rs485_9";
        expect_error({bad_bus}, BindingError::unknown_bus_id);
    }
    expect_error({meter("a", 1), inverter("b", 2), inverter("c", 3)}, BindingError::max_devices_per_bus_exceeded);
    {
        DeviceBinding d = inverter("d", 4);
        d.bus_id = "rs485_2";
        DeviceBinding e = inverter("e", 5);
        e.bus_id = "rs485_2";
        expect_error({meter("a", 1), inverter("b", 2), d, e, tcp_pcs("t")}, BindingError::max_devices_exceeded);
    }
    {
        DeviceBinding no_profile = meter("a", 1);
        no_profile.profile_id.clear();
        expect_error({no_profile}, BindingError::empty_profile_id);
        DeviceBinding no_id = meter("", 1);
        expect_error({no_id}, BindingError::empty_device_id);
        DeviceBinding no_version = meter("a", 1);
        no_version.profile_version.clear();
        expect_error({no_version}, BindingError::invalid_field);
        DeviceBinding bad_kw = meter("a", 1);
        bad_kw.rated_kw = -1.0;
        expect_error({bad_kw}, BindingError::invalid_rated_kw);
        DeviceBinding mixed = meter("a", 1);
        mixed.host = "10.0.0.1";  // rs485 không được kèm host
        expect_error({mixed}, BindingError::invalid_endpoint);
    }
    expect_error({}, BindingError::empty_bindings);
    {
        const BindingResult r = engine.set_bindings("", {meter()}, 1);
        EXPECT_EQ(r.error, BindingError::invalid_hardware_profile_hash);
    }
    {
        CommissioningLimits zero = engine_limits();
        zero.max_devices = 0;
        CommissioningEngine broken(zero);
        EXPECT_EQ(broken.set_bindings(kHardwareHash, {meter()}, 1).error, BindingError::invalid_limits);
    }
    // Từ chối là giao dịch: trạng thái đang chạy không bị đổi.
    CommissioningEngine live(engine_limits());
    commission_fully(live, {meter("a", 1), inverter("b", 2)});
    const std::string digest = live.status().binding_digest;
    EXPECT_FALSE(live.set_bindings(kHardwareHash, {meter("a", 1), meter("a", 2)}, 99).ok);
    EXPECT_EQ(live.status().binding_digest, digest);
    EXPECT_TRUE(live.control_enable_eligible());
}

// ---------------------------------------------------------------- 3. preflight + shadow

TEST(Mx01Gates, PreflightAndShadowGateRequireGoodQualityAndConsecutiveCycles) {
    CommissioningEngine engine(engine_limits());
    const std::vector<DeviceBinding> bindings = {meter("meter-1", 1), inverter("pv-1", 2)};
    const BindingResult bound = engine.set_bindings(kHardwareHash, bindings, 10);
    ASSERT_TRUE(bound.ok);
    ASSERT_EQ(bound.binding_digest.size(), 64U);
    EXPECT_EQ(bound.binding_digest.find_first_not_of("0123456789abcdef"), std::string::npos);
    EXPECT_FALSE(bound.digest_changed);  // lần bind đầu không có gate nào để vô hiệu
    EXPECT_EQ(engine.status().inventory, GateStatus::passed);
    EXPECT_EQ(engine.status().preflight, GateStatus::pending);

    EXPECT_EQ(engine.record_preflight_sample("nope", good_preflight(), 11), PreflightOutcome::unknown_device);

    // Không bao giờ chấp nhận stale/invalid/unavailable thành GOOD.
    for (const PointQuality q : {PointQuality::stale, PointQuality::invalid_value, PointQuality::unknown,
                                 PointQuality::communication_error, PointQuality::disabled}) {
        PreflightSample s = good_preflight();
        s.quality = q;
        EXPECT_EQ(engine.record_preflight_sample("meter-1", s, 12), PreflightOutcome::rejected_quality);
    }
    PreflightSample stale = good_preflight();
    stale.stale = true;
    EXPECT_EQ(engine.record_preflight_sample("meter-1", stale, 12), PreflightOutcome::rejected_stale);
    PreflightSample unverified = good_preflight();
    unverified.unit_and_sign_verified = false;
    EXPECT_EQ(engine.record_preflight_sample("meter-1", unverified, 12),
              PreflightOutcome::rejected_unit_sign_unverified);
    PreflightSample slow = good_preflight();
    slow.read_rtt_ms = 501;
    EXPECT_EQ(engine.record_preflight_sample("meter-1", slow, 12), PreflightOutcome::rejected_rtt);
    EXPECT_EQ(engine.status().preflight, GateStatus::pending);

    // Cổng preflight chỉ đạt khi tất cả thiết bị đạt.
    EXPECT_EQ(engine.record_preflight_sample("meter-1", good_preflight(), 13), PreflightOutcome::passed);
    EXPECT_EQ(engine.status().preflight, GateStatus::pending);
    // Shadow bị chặn khi preflight chưa đạt.
    EXPECT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 14), ShadowOutcome::preflight_not_passed);
    EXPECT_EQ(engine.record_preflight_sample("pv-1", good_preflight(), 15), PreflightOutcome::passed);
    EXPECT_EQ(engine.status().preflight, GateStatus::passed);
    EXPECT_FALSE(engine.control_enable_eligible());

    // Hai chu kỳ tốt, một chu kỳ xấu -> bộ đếm về 0, phải đủ 3 chu kỳ liên tiếp lại.
    EXPECT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 16), ShadowOutcome::good_cycle);
    EXPECT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 17), ShadowOutcome::good_cycle);
    ShadowObservation bad = shadow_obs(bindings);
    bad.devices[1].stale = true;
    EXPECT_EQ(engine.record_shadow_cycle(bad, 18), ShadowOutcome::bad_cycle_reset);
    EXPECT_EQ(engine.status().consecutive_good_cycles, 0U);
    EXPECT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 19), ShadowOutcome::good_cycle);
    EXPECT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 20), ShadowOutcome::good_cycle);
    EXPECT_FALSE(engine.control_enable_eligible());
    EXPECT_EQ(engine.record_shadow_cycle(shadow_obs(bindings), 21), ShadowOutcome::good_cycle);
    EXPECT_TRUE(engine.control_enable_eligible());
    const CommissioningStatus done = engine.status();
    EXPECT_EQ(done.inventory, GateStatus::passed);
    EXPECT_EQ(done.preflight, GateStatus::passed);
    EXPECT_EQ(done.shadow, GateStatus::passed);

    // Các dạng chu kỳ xấu khác: lỗi truyền thông, thiếu giá trị, dấu/độ lớn phi lý, thiếu/thừa thiết bị.
    const auto reset_ok = [&](ShadowObservation obs) {
        const ShadowOutcome outcome = engine.record_shadow_cycle(obs, 30);
        const bool reset = outcome == ShadowOutcome::bad_cycle_reset && engine.status().consecutive_good_cycles == 0;
        // Khôi phục: 3 chu kỳ tốt.
        for (int i = 0; i < 3; ++i) (void)engine.record_shadow_cycle(shadow_obs(bindings), 31);
        return reset;
    };
    {
        ShadowObservation o = shadow_obs(bindings);
        o.devices[0].communication_error = true;
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings);
        o.devices[1].active_power_kw.reset();
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings);
        o.devices[1].quality = PointQuality::invalid_value;
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings, -20.0);  // PV hút công suất: sai dấu
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings, 80.0);  // vượt định mức PV 50 kW (+10 %)
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings);
        o.devices.pop_back();
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings);
        o.devices[1].device_id = "meter-1";  // trùng thiết bị, thiếu pv-1
        EXPECT_TRUE(reset_ok(o));
        o = shadow_obs(bindings);
        o.devices[1].active_power_kw = std::numeric_limits<double>::quiet_NaN();
        EXPECT_TRUE(reset_ok(o));
    }
    // Mẫu preflight xấu mới làm mất điều kiện đủ gate (fail-closed).
    EXPECT_TRUE(engine.control_enable_eligible());
    EXPECT_EQ(engine.record_preflight_sample("pv-1", stale, 40), PreflightOutcome::rejected_stale);
    EXPECT_FALSE(engine.control_enable_eligible());
}

// ---------------------------------------------------------------- 4. đổi binding

TEST(Mx01Binding, ChangingBindingInvalidatesPreflightAndShadowGates) {
    const std::vector<DeviceBinding> base = {meter("meter-1", 1), inverter("pv-1", 2)};

    const auto mutate_and_check = [&](const std::string& what, const std::function<void(std::vector<DeviceBinding>&)>& change,
                                      const std::string& hardware_hash = kHardwareHash) {
        CommissioningEngine engine(engine_limits());
        commission_fully(engine, base);
        const std::string before = engine.status().binding_digest;
        std::vector<DeviceBinding> next = base;
        change(next);
        const BindingResult r = engine.set_bindings(hardware_hash, next, 100);
        ASSERT_TRUE(r.ok) << what << ": " << binding_error_name(r.error);
        EXPECT_NE(r.binding_digest, before) << what;
        EXPECT_TRUE(r.digest_changed) << what;
        const CommissioningStatus s = engine.status();
        EXPECT_EQ(s.preflight, GateStatus::invalidated) << what;
        EXPECT_EQ(s.shadow, GateStatus::invalidated) << what;
        EXPECT_EQ(s.invalidation_reason, "binding_changed") << what;
        EXPECT_EQ(s.consecutive_good_cycles, 0U) << what;
        EXPECT_FALSE(s.control_enable_eligible) << what;
        EXPECT_FALSE(engine.control_enable_eligible()) << what;
        // Báo cáo phản ánh đúng trạng thái đã vô hiệu.
        const auto report = engine.export_report_json("site-1", "rep-1", "2026-12-25T00:00:00Z");
        ASSERT_TRUE(report.has_value());
        const json doc = json::parse(*report);
        EXPECT_FALSE(doc.at("control_enable_eligible").get<bool>());
        EXPECT_EQ(doc.at("gates").at("preflight").at("status"), "invalidated");
        EXPECT_EQ(doc.at("gates").at("shadow").at("reason"), "binding_changed");
    };
    mutate_and_check("unit_id", [](auto& b) { b[1].unit_id = 7; });
    mutate_and_check("bus_id", [](auto& b) { b[1].bus_id = "rs485_2"; });
    mutate_and_check("profile_version", [](auto& b) { b[1].profile_version = "4"; });
    mutate_and_check("profile_id", [](auto& b) { b[1].profile_id = "other.profile"; });
    mutate_and_check("role", [](auto& b) { b[1].role = DeviceRole::bess_pcs; });
    mutate_and_check("rated_kw", [](auto& b) { b[1].rated_kw = 60.0; });
    mutate_and_check("transport/host/port", [](auto& b) {
        b[1].transport = EndpointTransport::modbus_tcp;
        b[1].bus_id.clear();
        b[1].host = "10.0.0.9";
        b[1].port = 502;
    });
    mutate_and_check("add device", [](auto& b) { b.push_back(tcp_pcs("pcs-1")); });
    mutate_and_check("remove device", [](auto& b) { b.pop_back(); });
    mutate_and_check("hardware_profile_hash", [](auto&) {}, std::string(64, 'b'));

    // Cùng nội dung (kể cả đổi thứ tự) không vô hiệu hóa gì.
    CommissioningEngine engine(engine_limits());
    commission_fully(engine, base);
    const std::string digest = engine.status().binding_digest;
    const BindingResult same = engine.set_bindings(kHardwareHash, {base[1], base[0]}, 200);
    ASSERT_TRUE(same.ok);
    EXPECT_EQ(same.binding_digest, digest);
    EXPECT_FALSE(same.digest_changed);
    EXPECT_TRUE(engine.control_enable_eligible());

    // Sau khi đổi binding phải chạy lại preflight + shadow trên binding mới.
    std::vector<DeviceBinding> next = base;
    next[1].unit_id = 9;
    ASSERT_TRUE(engine.set_bindings(kHardwareHash, next, 300).digest_changed);
    EXPECT_FALSE(engine.control_enable_eligible());
    for (const DeviceBinding& b : next) {
        EXPECT_EQ(engine.record_preflight_sample(b.device_id, good_preflight(), 310), PreflightOutcome::passed);
    }
    EXPECT_EQ(engine.status().preflight, GateStatus::passed);
    EXPECT_EQ(engine.status().shadow, GateStatus::invalidated);  // shadow chưa chạy lại
    EXPECT_FALSE(engine.control_enable_eligible());
    for (int i = 0; i < 3; ++i) (void)engine.record_shadow_cycle(shadow_obs(next), 320);
    EXPECT_EQ(engine.status().shadow, GateStatus::passed);
    EXPECT_TRUE(engine.control_enable_eligible());
    EXPECT_TRUE(engine.status().invalidation_reason.empty());
}

// ---------------------------------------------------------------- 5. report hash

TEST(Mx01Report, ReportHashVerifiesAndDetectsSingleByteTampering) {
    CommissioningEngine engine(engine_limits());
    commission_fully(engine, {meter("meter-1", 1), inverter("pv-1", 2), tcp_pcs("pcs-1")});
    const auto report = engine.export_report_json("site-vinfast-01", "rep-0001", "2026-12-25T08:30:00Z");
    ASSERT_TRUE(report.has_value());

    const json doc = json::parse(*report);
    EXPECT_EQ(doc.at("schema_version"), 1);
    EXPECT_EQ(doc.at("report_id"), "rep-0001");
    EXPECT_EQ(doc.at("site_id"), "site-vinfast-01");
    EXPECT_EQ(doc.at("generated_at_utc"), "2026-12-25T08:30:00Z");
    EXPECT_EQ(doc.at("hardware_profile_hash"), kHardwareHash);
    EXPECT_EQ(doc.at("binding_digest"), engine.status().binding_digest);
    EXPECT_TRUE(doc.at("control_enable_eligible").get<bool>());
    EXPECT_EQ(doc.at("gates").at("inventory").at("status"), "passed");
    EXPECT_EQ(doc.at("gates").at("preflight").at("status"), "passed");
    EXPECT_EQ(doc.at("gates").at("shadow").at("status"), "passed");
    EXPECT_EQ(doc.at("devices").size(), 3U);
    const std::string hash = doc.at("report_sha256").get<std::string>();
    EXPECT_EQ(hash.size(), 64U);
    EXPECT_EQ(hash.find_first_not_of("0123456789abcdef"), std::string::npos);

    EXPECT_TRUE(verify_commissioning_report_hash(*report));

    // Sửa bất kỳ 1 byte nào cũng làm verify thất bại (quét toàn bộ vị trí).
    std::size_t tampered_rejected = 0;
    for (std::size_t i = 0; i < report->size(); ++i) {
        std::string copy = *report;
        copy[i] = static_cast<char>(copy[i] ^ 0x01);
        if (!verify_commissioning_report_hash(copy)) ++tampered_rejected;
    }
    EXPECT_EQ(tampered_rejected, report->size());

    // Thay giá trị có chủ đích (vd bật eligible) cũng bị phát hiện.
    json forged = doc;
    forged["control_enable_eligible"] = false;
    EXPECT_FALSE(verify_commissioning_report_hash(forged.dump()));
    // Thiếu trường / JSON lỗi / rỗng / hash sai định dạng.
    json missing = doc;
    missing.erase("report_sha256");
    EXPECT_FALSE(verify_commissioning_report_hash(missing.dump()));
    json no_schema = doc;
    no_schema.erase("schema_version");
    EXPECT_FALSE(verify_commissioning_report_hash(no_schema.dump()));
    json upper = doc;
    std::string upper_hash = hash;
    for (char& c : upper_hash) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    upper["report_sha256"] = upper_hash;
    EXPECT_FALSE(verify_commissioning_report_hash(upper.dump()));
    EXPECT_FALSE(verify_commissioning_report_hash("{not json"));
    EXPECT_FALSE(verify_commissioning_report_hash(""));
    EXPECT_FALSE(verify_commissioning_report_hash("[]"));
    EXPECT_FALSE(verify_commissioning_report_hash(std::string(2U << 20, 'x')));

    // Xuất lại cùng trạng thái cho cùng hash (canonical, xác định).
    EXPECT_EQ(engine.export_report_json("site-vinfast-01", "rep-0001", "2026-12-25T08:30:00Z"), report);
    EXPECT_NE(engine.export_report_json("site-vinfast-01", "rep-0002", "2026-12-25T08:30:00Z"), report);

    // Không chứa secret/credential/token.
    std::string lowered = *report;
    for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* word : {"password", "secret", "token", "credential", "private_key", "bearer"}) {
        EXPECT_EQ(lowered.find(word), std::string::npos) << word;
    }
    // Đối số không hợp lệ bị từ chối thay vì xuất báo cáo.
    EXPECT_FALSE(engine.export_report_json("", "r", "2026-12-25T08:30:00Z").has_value());
    EXPECT_FALSE(engine.export_report_json("s", "", "2026-12-25T08:30:00Z").has_value());
    EXPECT_FALSE(engine.export_report_json("s", "r", "2026-12-25T08:30:00+07:00").has_value());
}

// ---------------------------------------------------------------- 6. concurrency

TEST(Mx01Concurrency, ConcurrentReadsAndGateUpdatesAreRaceFree) {
    CommissioningEngine engine(engine_limits());
    const std::vector<DeviceBinding> a = {meter("meter-1", 1), inverter("pv-1", 2)};
    std::vector<DeviceBinding> b = a;
    b[1].unit_id = 9;
    ASSERT_TRUE(engine.set_bindings(kHardwareHash, a, 1).ok);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_reports{0};
    std::atomic<std::size_t> reports{0};
    std::vector<std::jthread> threads;

    for (int t = 0; t < 2; ++t) {  // đọc trạng thái + xuất/verify report
        threads.emplace_back([&] {
            while (!stop.load()) {
                (void)engine.control_enable_eligible();
                const CommissioningStatus s = engine.status();
                if (s.control_enable_eligible &&
                    (s.preflight != GateStatus::passed || s.shadow != GateStatus::passed)) {
                    ++bad_reports;
                }
                const auto report = engine.export_report_json("site", "rep", "2026-12-25T00:00:00Z");
                if (!report || !verify_commissioning_report_hash(*report)) ++bad_reports;
                ++reports;
            }
        });
    }
    threads.emplace_back([&] {  // nạp mẫu preflight
        std::uint64_t now = 0;
        while (!stop.load()) {
            (void)engine.record_preflight_sample("meter-1", good_preflight(), ++now);
            (void)engine.record_preflight_sample("pv-1", good_preflight(), ++now);
        }
    });
    threads.emplace_back([&] {  // nạp chu kỳ shadow
        std::uint64_t now = 0;
        while (!stop.load()) (void)engine.record_shadow_cycle(shadow_obs(a), ++now);
    });
    threads.emplace_back([&] {  // đổi binding qua lại
        bool flip = false;
        std::uint64_t now = 0;
        while (!stop.load()) {
            (void)engine.set_bindings(kHardwareHash, flip ? a : b, ++now);
            flip = !flip;
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    stop.store(true);
    threads.clear();  // jthread join
    EXPECT_EQ(bad_reports.load(), 0U);
    EXPECT_GT(reports.load(), 0U);
}

}  // namespace
}  // namespace sbk::edge::commissioning
