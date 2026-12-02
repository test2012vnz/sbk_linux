#include <sbk_edge/modbus/evn_registers.hpp>
#include <sbk_edge/modbus/evn_read_tcp.hpp>
#include <sbk_edge/northbound/telemetry_health.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <initializer_list>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace sbk::edge::northbound {
namespace {
using namespace std::chrono;
using namespace std::chrono_literals;
using domain::DeviceSnapshot;
using domain::DeviceSnapshotBinding;
using domain::PointId;
using domain::PointQuality;
using modbus::EvnProfile;
using modbus::EvnReadStatus;

constexpr EvnScope scope{{{1}}, 4};
constexpr DeviceSnapshot::TimePoint now{10s};
constexpr EvnCapture capture{scope, 17, now, 2s, 1s};
constexpr auto day = 2026y / September / 2;

TEST(TelemetryHealth, RejectsStaleInvalidFutureAndOldPointDespiteNewCapture) {
    EvnProjection sample;
    sample.capture = capture;
    auto& power = sample.fields[static_cast<std::size_t>(EvnMetric::active_out_kw)];
    power = {PointQuality::good, 2.5F, now - 100ms, now - 100ms};
    EXPECT_FALSE(telemetry_health(nullptr, now).good);
    EXPECT_TRUE(telemetry_health(&sample, now).good);
    EXPECT_FALSE(telemetry_health(&sample, now + 3s).fresh);
    EXPECT_FALSE(telemetry_health(&sample, now - 1ms).good);
    power.quality = PointQuality::communication_error;
    EXPECT_TRUE(telemetry_health(&sample, now).fresh);
    EXPECT_FALSE(telemetry_health(&sample, now).good);
    power.quality = PointQuality::good; power.oldest_sample_at = now - 3s;
    EXPECT_FALSE(telemetry_health(&sample, now).good);
    power.oldest_sample_at = now; power.newest_sample_at = now + 1ms;
    EXPECT_FALSE(telemetry_health(&sample, now).good);
    power.newest_sample_at = now; power.value = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(telemetry_health(&sample, now).good);
    power.value = 2.5F; sample.device_status_fault = true;
    EXPECT_FALSE(telemetry_health(&sample, now).good);
    sample.capture.captured_at = DeviceSnapshot::TimePoint::min();
    EXPECT_FALSE(telemetry_health(&sample, DeviceSnapshot::TimePoint::max()).good);
    sample.capture = capture; sample.device_status_fault = false;
    power.oldest_sample_at = DeviceSnapshot::TimePoint::min();
    EXPECT_FALSE(telemetry_health(&sample, now).good);
}
TEST(TelemetryHealth, ExplicitRequiredMetricsCannotBeSilentlyIgnored) {
    EvnProjection sample; sample.capture = capture;
    sample.fields[0] = {PointQuality::good, 2.5F, now, now};
    constexpr std::array required{EvnMetric::active_out_kw, EvnMetric::production_kw};
    EXPECT_FALSE(telemetry_health(&sample, now, required).good);
    sample.fields[1] = {PointQuality::good, 1.5F, now, now};
    EXPECT_TRUE(telemetry_health(&sample, now, required).good);
    constexpr std::array unknown{static_cast<EvnMetric>(999)};
    EXPECT_FALSE(telemetry_health(&sample, now, unknown).good);
}

DeviceSnapshotBinding binding(std::uint32_t id) { return {scope.runtime_epoch, id, 4, 1}; }

std::shared_ptr<const DeviceSnapshot> snapshot(std::uint32_t id, DeviceSnapshot::TimePoint sampled_at,
    std::initializer_list<std::pair<PointId, double>> readings) {
    std::vector<domain::PointSample> samples;
    for (const auto& [point, value] : readings) {
        samples.push_back({{point}, {PointQuality::good, value, sampled_at}});
    }
    auto result = domain::build_device_snapshot({1, binding(id), 1}, sampled_at, now, std::move(samples), readings.size());
    EXPECT_FALSE(result.error);
    return result.snapshot;
}

const EvnField& field(const EvnProjection& view, EvnMetric id) { return view.fields[static_cast<std::size_t>(id)]; }

TEST(EvnProjection, EncodesBothProfilesWordForWordWithAbcdAndPartialReads) {
    const auto meter1 = snapshot(1, now, {{PointId::active_power_total, -4000}, {PointId::reactive_power_total, -1000},
        {PointId::voltage_l1_n, 228}, {PointId::voltage_l2_n, 230}, {PointId::voltage_l3_n, 232},
        {PointId::current_l1, 2}, {PointId::current_l2, -1}, {PointId::current_l3, 4}, {PointId::frequency, 50}});
    const auto meter2 = snapshot(2, now, {{PointId::active_power_total, -2000}, {PointId::reactive_power_total, -500},
        {PointId::voltage_l1_n, 232}, {PointId::voltage_l2_n, 234}, {PointId::voltage_l3_n, 236},
        {PointId::current_l1, -1}, {PointId::current_l2, -2}, {PointId::current_l3, 1}, {PointId::frequency, 50}});
    const auto pv = snapshot(3, now, {{PointId::active_power_total, 26000}});
    const auto pcs = snapshot(4, now, {{PointId::battery_active_power, -1000}});
    const std::array sources{
        EvnPowerSource{binding(2), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter2.get()},
        EvnPowerSource{binding(3), EvnSourceRole::pv, {PointId::active_power_total}, false, pv.get()},
        EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter1.get()},
        EvnPowerSource{binding(4), EvnSourceRole::pcs, {PointId::battery_active_power}, false, pcs.get()},
    };
    const auto view = project_evn_telemetry(capture, sources, day, EvnDayEnergy{scope, day, 321000, now});
    ASSERT_TRUE(view.value);
    EXPECT_EQ(view.value->capture.scope, scope);
    EXPECT_EQ(view.value->capture.sequence, 17U);
    EXPECT_EQ(field(*view.value, EvnMetric::active_out_kw).oldest_sample_at, now);
    EXPECT_EQ(field(*view.value, EvnMetric::power_factor).newest_sample_at, now);
    constexpr std::array<std::uint16_t, 24> golden{
        0x40c0, 0, 0x41c8, 0, 0x43a0, 0x8000, 0x3fc0, 0, 0x4366, 0, 0x4368, 0,
        0x436a, 0, 0x3f80, 0, 0x4040, 0, 0x40a0, 0, 0x4248, 0, 0x3f78, 0x5b42,
    };
    for (const auto profile : {EvnProfile::legacy_v1, EvnProfile::evn_2026_v1}) {
        std::array<std::uint16_t, golden.size()> encoded;
        EXPECT_EQ(read_evn_input_registers(profile, *view.value, 1, encoded), EvnReadStatus::ok);
        EXPECT_EQ(encoded, golden);
        for (std::size_t offset = 0; offset < golden.size(); ++offset) {
            for (std::size_t length = 1; offset + length <= golden.size(); ++length) {
                const auto slice = std::span(encoded).first(length);
                EXPECT_EQ(read_evn_input_registers(profile, *view.value, static_cast<std::uint16_t>(offset + 1), slice),
                    EvnReadStatus::ok);
                EXPECT_TRUE(std::ranges::equal(slice, std::span(golden).subspan(offset, length)));
            }
        }
    }
}

TEST(EvnProjection, MatchesAsterImportDirectionAndPreservesReactiveSign) {
    const auto meter = snapshot(1, now, {{PointId::active_power_total, 10'230'248.0}, {PointId::reactive_power_total, 1523.0}});
    const std::array sources{EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.get()}};
    const auto view = project_evn_telemetry(capture, sources);
    ASSERT_TRUE(view.value);
    std::array<std::uint16_t, 2> output;
    EXPECT_EQ(read_evn_input_registers(EvnProfile::evn_2026_v1, *view.value, 1, output), EvnReadStatus::ok);
    EXPECT_EQ(output[0], 0xc61fU);
    EXPECT_EQ(output[1], 0xd8feU);
    EXPECT_EQ(field(*view.value, EvnMetric::reactive_out_kvar).value, -1.523F);
    EXPECT_LT(field(*view.value, EvnMetric::power_factor).value.value_or(0), 0.0F);
}

TEST(EvnProjection, KeepsGoodZeroDistinctFromUnavailableWireZero) {
    const auto meter = snapshot(1, now, {{PointId::active_power_total, 0}, {PointId::reactive_power_total, 0}});
    std::array sources{EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.get()}};
    const auto zero = project_evn_telemetry(capture, sources);
    ASSERT_TRUE(zero.value);
    EXPECT_EQ(field(*zero.value, EvnMetric::active_out_kw).quality, PointQuality::good);
    EXPECT_EQ(field(*zero.value, EvnMetric::active_out_kw).value, 0.0F);
    EXPECT_EQ(field(*zero.value, EvnMetric::power_factor).quality, PointQuality::invalid_value);
    EXPECT_FALSE(zero.value->device_status_fault);
    sources[0].snapshot = nullptr;
    const auto absent = project_evn_telemetry(capture, sources);
    ASSERT_TRUE(absent.value);
    EXPECT_EQ(field(*absent.value, EvnMetric::active_out_kw).quality, PointQuality::communication_error);
    EXPECT_FALSE(field(*absent.value, EvnMetric::active_out_kw).value);
    EXPECT_TRUE(absent.value->device_status_fault);
    for (const auto& view : {*zero.value, *absent.value}) {
        std::array<std::uint16_t, 2> encoded{0xffff, 0xffff};
        EXPECT_EQ(read_evn_input_registers(EvnProfile::legacy_v1, view, 1, encoded), EvnReadStatus::ok);
        EXPECT_EQ(encoded[0], 0U);
        EXPECT_EQ(encoded[1], 0U);
    }
}

TEST(EvnProjection, RequiresEveryMeterPointAndOneCoherentCapture) {
    const auto early = snapshot(1, now - 1500ms, {{PointId::active_power_total, -2000}, {PointId::voltage_l1_n, 230}});
    const auto fresh = snapshot(2, now, {{PointId::active_power_total, -500}, {PointId::frequency, 50}});
    std::array sources{
        EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, early.get()},
        EvnPowerSource{binding(2), EvnSourceRole::pcc, {PointId::active_power_total}, false, fresh.get()},
    };
    const auto incomplete = project_evn_telemetry(capture, sources);
    ASSERT_TRUE(incomplete.value);
    EXPECT_EQ(field(*incomplete.value, EvnMetric::active_out_kw).quality, PointQuality::stale);
    EXPECT_EQ(field(*incomplete.value, EvnMetric::voltage_l1_v).quality, PointQuality::unknown);
    EXPECT_FALSE(field(*incomplete.value, EvnMetric::frequency_hz).value);
    EXPECT_FALSE(incomplete.value->device_status_fault);
    auto late_capture = capture;
    late_capture.captured_at += 3s;
    const auto expired = project_evn_telemetry(late_capture, sources);
    ASSERT_TRUE(expired.value);
    EXPECT_EQ(field(*expired.value, EvnMetric::active_out_kw).quality, PointQuality::stale);
    EXPECT_TRUE(expired.value->device_status_fault);
    sources[0].binding.identity_generation++;
    const auto wrong_binding = project_evn_telemetry(capture, sources);
    ASSERT_TRUE(wrong_binding.value);
    EXPECT_EQ(field(*wrong_binding.value, EvnMetric::active_out_kw).quality, PointQuality::configuration_error);
}

TEST(EvnProjection, PublishesOnlyCommittedHistoryAndCurrentPolicyScope) {
    const auto meter = snapshot(1, now, {{PointId::active_power_total, 0}});
    const std::array sources{EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.get()}};
    const EvnScope obsolete{scope.runtime_epoch, 3};
    const auto old = project_evn_telemetry(capture, sources, day, EvnDayEnergy{obsolete, day, 1500, now},
        EvnExportPolicy{obsolete, -5000, true, true, now});
    ASSERT_TRUE(old.value);
    EXPECT_FALSE(field(*old.value, EvnMetric::previous_day_kwh).value);
    EXPECT_FALSE(old.value->enable_applied);
    EXPECT_FALSE(old.value->limit_applied_kw.value);

    const auto current = project_evn_telemetry(capture, sources, day, EvnDayEnergy{scope, day, 0, now - 1s},
        EvnExportPolicy{scope, -5000, true, false, now});
    ASSERT_TRUE(current.value);
    EXPECT_EQ(field(*current.value, EvnMetric::previous_day_kwh).value, 0);
    EXPECT_FALSE(current.value->enable_applied);
    EXPECT_EQ(current.value->limit_applied_kw.value, 5.0F);
    std::array<std::uint16_t, 2> words{};
    EXPECT_EQ(read_evn_input_registers(EvnProfile::legacy_v1, *current.value, 501, words), EvnReadStatus::illegal_address);
    EXPECT_EQ(read_evn_input_registers(EvnProfile::evn_2026_v1, *current.value, 501, words), EvnReadStatus::ok);
    EXPECT_EQ(words[0], 0x40a0U);
    EXPECT_EQ(words[1], 0U);
    const auto disabled = project_evn_telemetry(capture, sources, day, EvnDayEnergy{scope, day - months(1), 4, now},
        EvnExportPolicy{scope, -5000, false, true, now});
    ASSERT_TRUE(disabled.value);
    EXPECT_FALSE(disabled.value->enable_applied);
    EXPECT_EQ(disabled.value->limit_applied_kw.value, 0.0F);
    EXPECT_FALSE(field(*disabled.value, EvnMetric::previous_day_kwh).value);
}

TEST(EvnProjection, Applies2026DiscreteStatusToConfiguredGroups) {
    const auto meter = snapshot(1, now, {{PointId::active_power_total, 0}});
    const std::array sources{
        EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.get()},
        EvnPowerSource{binding(2), EvnSourceRole::pv, {PointId::active_power_total}, false, nullptr},
    };
    const auto view = project_evn_telemetry(capture, sources, {}, {}, EvnExportPolicy{scope, 0, true, true, now});
    ASSERT_TRUE(view.value);
    EXPECT_TRUE(view.value->device_status_fault);
    std::array<std::uint8_t, 2> bits{};
    EXPECT_EQ(read_evn_discrete_inputs(EvnProfile::legacy_v1, *view.value, 101, bits), EvnReadStatus::illegal_function);
    EXPECT_EQ(read_evn_discrete_inputs(EvnProfile::evn_2026_v1, *view.value, 101, bits), EvnReadStatus::ok);
    EXPECT_EQ(bits[0], 1U);
    EXPECT_EQ(bits[1], 1U);
    EXPECT_EQ(read_evn_discrete_inputs(EvnProfile::evn_2026_v1, *view.value, 102, bits), EvnReadStatus::illegal_address);
}

TEST(EvnProjection, RejectsInvalidTopologyWindowsAndOversizedMetrics) {
    const auto meter = snapshot(1, now, {{PointId::active_power_total, std::numeric_limits<double>::max()}});
    const auto source = EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.get()};
    const std::array duplicates{source, source};
    EXPECT_EQ(project_evn_telemetry(capture, duplicates).error, EvnProjectionError::duplicate_device);
    auto invalid = capture;
    invalid.sequence = 0;
    EXPECT_EQ(project_evn_telemetry(invalid, {}).error, EvnProjectionError::invalid_capture);
    const auto view = project_evn_telemetry(capture, std::span(&source, 1));
    ASSERT_TRUE(view.value);
    EXPECT_EQ(field(*view.value, EvnMetric::active_out_kw).quality, PointQuality::invalid_value);
    constexpr auto max = std::numeric_limits<std::uint16_t>::max();
    std::array<std::uint16_t, 2> words{max, max};
    EXPECT_EQ(read_evn_input_registers(EvnProfile::evn_2026_v1, *view.value, 24, words), EvnReadStatus::illegal_address);
    EXPECT_EQ(read_evn_input_registers(EvnProfile::evn_2026_v1, *view.value, 0, words), EvnReadStatus::illegal_address);
    EXPECT_EQ(read_evn_input_registers(EvnProfile::evn_2026_v1, *view.value, max, words), EvnReadStatus::illegal_address);
    EXPECT_EQ(read_evn_input_registers(EvnProfile::evn_2026_v1, *view.value, 501, {}), EvnReadStatus::illegal_address);
    EXPECT_EQ(read_evn_input_registers(static_cast<EvnProfile>(7), *view.value, 1, words), EvnReadStatus::unknown_profile);
    EXPECT_EQ(words[0], max);
    EXPECT_EQ(words[1], max);
}

TEST(EvnTcpRead, ChecksFramingAndKeepsTransactionAndUnit) {
    constexpr modbus::EvnUnitRoutes routes{101, 102};
    const auto meter = snapshot(1, now, {{PointId::active_power_total, -6000}});
    const std::array sources{EvnPowerSource{binding(1), EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.get()}};
    const auto view = project_evn_telemetry(capture, sources);
    ASSERT_TRUE(view.value);
    const std::array<std::uint8_t, 12> request{0x12, 0x34, 0, 0, 0, 6, 101, 4, 0, 1, 0, 2};
    EXPECT_EQ(modbus::evn_tcp_adu_size(std::span(request).first(6)), 12U);
    EXPECT_EQ(modbus::evn_tcp_adu_size(std::span(request).first(5)), 0U);
    const auto reply = modbus::read_evn_tcp_adu(request, routes, &*view.value);
    constexpr std::array<std::uint8_t, 13> golden{0x12, 0x34, 0, 0, 0, 7, 101, 4, 4, 0x40, 0xc0, 0, 0};
    EXPECT_EQ(reply.size, golden.size());
    EXPECT_TRUE(std::ranges::equal(std::span(reply.bytes).first(golden.size()), golden));
    for (std::size_t size = 0; size < request.size(); ++size) {
        EXPECT_EQ(modbus::read_evn_tcp_adu(std::span(request).first(size), routes, &*view.value).size, 0U);
    }
    auto invalid = request;
    invalid[3] = 1;
    EXPECT_EQ(modbus::read_evn_tcp_adu(invalid, routes, &*view.value).size, 0U);
    invalid = request;
    invalid[4] = 1;
    EXPECT_EQ(modbus::evn_tcp_adu_size(invalid), 0U);
}

TEST(EvnTcpRead, ReturnsDeterministicExceptionsWithoutOpeningWrites) {
    constexpr modbus::EvnUnitRoutes routes{101, 102};
    const auto view = project_evn_telemetry(capture, {});
    ASSERT_TRUE(view.value);
    std::array<std::uint8_t, 12> adu{0xab, 0xcd, 0, 0, 0, 6, 102, 4, 0, 1, 0, 2};
    const auto exception = [&](std::uint8_t code, const EvnProjection* projection = nullptr) {
        const auto reply = modbus::read_evn_tcp_adu(adu, routes, projection);
        EXPECT_EQ(reply.size, 9U);
        EXPECT_EQ(reply.bytes[0], 0xabU);
        EXPECT_EQ(reply.bytes[1], 0xcdU);
        EXPECT_EQ(reply.bytes[7], static_cast<unsigned>(adu[7]) | 0x80U);
        EXPECT_EQ(reply.bytes[8], code);
    };
    exception(4);
    adu[6] = 99;
    exception(11, &*view.value);
    adu[6] = 102;
    adu[11] = 126;
    exception(3, &*view.value);
    adu[11] = 2;
    adu[9] = 24;
    exception(2, &*view.value);
    adu[7] = 6;
    exception(1, &*view.value);
}
}  // namespace
}  // namespace sbk::edge::northbound
