#include <sbk_edge/iec104/evn_archive.hpp>
#include <sbk_edge/iec104/evn_monitoring.hpp>

#include <cs104_connection.h>
#include <cs104_slave.h>
#include <cs101_information_objects.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <span>

namespace sbk::edge::iec104 {
namespace {

using namespace std::chrono;
using namespace std::chrono_literals;
using domain::PointId;
using domain::PointQuality;

constexpr auto utc_midnight_ms = static_cast<std::uint64_t>(
    duration_cast<milliseconds>(sys_days{2026y / September / 3}.time_since_epoch()).count());
constexpr std::uint16_t station_ca = 0x1234;
constexpr std::size_t measured_object_size = 8;
constexpr std::size_t status_object_size = 11;

std::span<const std::uint8_t> payload(CS101_ASDU asdu) {
    return {CS101_ASDU_getPayload(asdu), static_cast<std::size_t>(CS101_ASDU_getPayloadSize(asdu))};
}

void expect_header(CS101_ASDU asdu, int ca, CS101_CauseOfTransmission cause, TypeID type, int count) {
    ASSERT_NE(asdu, nullptr);
    EXPECT_EQ(CS101_ASDU_getTypeID(asdu), type);
    EXPECT_EQ(CS101_ASDU_getNumberOfElements(asdu), count);
    EXPECT_EQ(CS101_ASDU_getCA(asdu), ca);
    EXPECT_EQ(CS101_ASDU_getOA(asdu), 0);
    EXPECT_EQ(CS101_ASDU_getCOT(asdu), cause);
    EXPECT_FALSE(CS101_ASDU_isSequence(asdu));
    EXPECT_FALSE(CS101_ASDU_isTest(asdu));
    EXPECT_FALSE(CS101_ASDU_isNegative(asdu));
}

TEST(EvnIec104, BothProfilesKeepAsterTelemetryAndOnlyCurrentAddsLimit) {
    northbound::EvnProjection capture{};
    constexpr std::array points{6.0F, 25.0F, 321.0F, 1.5F, 230.0F, 232.0F, 234.0F, 1.0F, 3.0F, 5.0F, 50.0F, 0.125F};
    static_assert(points.size() == northbound::evn_metric_count);
    for (std::size_t i = 0; i < points.size(); ++i) {
        capture.fields[i] = {PointQuality::good, points[i], {}, {}};
    }
    capture.limit_applied_kw = {PointQuality::good, -12.5F, {}, {}};
    const std::array<std::uint8_t, 12 * measured_object_size> golden{
        1, 0, 0, 0, 0, 0xc0, 0x40, 0, 2, 0, 0, 0, 0, 0xc8, 0x41, 0,
        3, 0, 0, 0, 0x80, 0xa0, 0x43, 0, 4, 0, 0, 0, 0, 0xc0, 0x3f, 0,
        5, 0, 0, 0, 0, 0x66, 0x43, 0, 6, 0, 0, 0, 0, 0x68, 0x43, 0,
        7, 0, 0, 0, 0, 0x6a, 0x43, 0, 8, 0, 0, 0, 0, 0x80, 0x3f, 0,
        9, 0, 0, 0, 0, 0x40, 0x40, 0, 10, 0, 0, 0, 0, 0xa0, 0x40, 0,
        11, 0, 0, 0, 0, 0x48, 0x42, 0, 12, 0, 0, 0, 0, 0, 0x3e, 0,
    };
    EvnMonitoringAsdus asdus;
    ASSERT_TRUE(asdus.encode(EvnProfile::legacy_v1, MonitoringCause::periodic, station_ca, capture));
    ASSERT_NE(asdus.measurements(), nullptr);
    expect_header(asdus.measurements(), station_ca, CS101_COT_PERIODIC, M_ME_NC_1, 12);
    EXPECT_EQ(asdus.status(), nullptr);
    EXPECT_TRUE(std::ranges::equal(payload(asdus.measurements()), golden));

    ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::station_interrogation, station_ca, capture));
    ASSERT_NE(asdus.measurements(), nullptr);
    expect_header(asdus.measurements(), station_ca, CS101_COT_INTERROGATED_BY_STATION, M_ME_NC_1, 13);
    const auto extended = payload(asdus.measurements());
    ASSERT_EQ(extended.size(), golden.size() + measured_object_size);
    EXPECT_TRUE(std::ranges::equal(extended.first(golden.size()), golden));
    const std::array<std::uint8_t, measured_object_size> limit{0xf5, 0x01, 0, 0, 0, 0x48, 0xc1, 0};
    EXPECT_TRUE(std::ranges::equal(extended.last(measured_object_size), limit));
}

TEST(EvnIec104, ProjectionPreservesGoodZeroAndMarksStaleAndUnavailableInvalid) {
    constexpr northbound::EvnScope scope{{{1}}, 2};
    constexpr domain::DeviceSnapshotBinding binding{scope.runtime_epoch, 7, 2, 1};
    constexpr domain::DeviceSnapshot::TimePoint sampled_at{1s};
    constexpr northbound::EvnCapture stamp{scope, 3, sampled_at, 1s, 1s};
    const auto meter = domain::build_device_snapshot({1, binding, 1}, sampled_at, sampled_at,
        {{{PointId::active_power_total}, {PointQuality::good, 0.0, sampled_at}}}, 1);
    ASSERT_TRUE(meter.snapshot);
    const std::array sources{
        northbound::EvnPowerSource{binding, northbound::EvnSourceRole::pcc, {PointId::active_power_total}, false, meter.snapshot.get()},
    };
    const auto fresh = northbound::project_evn_telemetry(stamp, sources, {}, {},
        northbound::EvnExportPolicy{scope, -7500, false, true, sampled_at});
    ASSERT_TRUE(fresh.value);
    EvnMonitoringAsdus asdus;
    ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, station_ca, *fresh.value));
    auto bytes = payload(asdus.measurements());
    ASSERT_EQ(bytes.size(), 13 * measured_object_size);
    EXPECT_EQ(bytes[7], IEC60870_QUALITY_GOOD);
    EXPECT_EQ(bytes[2 * measured_object_size + 7], IEC60870_QUALITY_INVALID);
    EXPECT_EQ(bytes[12 * measured_object_size + 7], IEC60870_QUALITY_GOOD);
    EXPECT_TRUE(std::ranges::all_of(bytes.subspan(12 * measured_object_size + 3, 4), [](auto byte) { return byte == 0; }));

    auto expired = stamp;
    expired.captured_at += 1s + 1ns;
    const auto stale = northbound::project_evn_telemetry(expired, sources);
    ASSERT_TRUE(stale.value);
    EXPECT_EQ(stale.value->fields.front().quality, PointQuality::stale);
    ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, station_ca, *stale.value));
    bytes = payload(asdus.measurements());
    EXPECT_EQ(bytes[7], IEC60870_QUALITY_INVALID);
    EXPECT_EQ(bytes[12 * measured_object_size + 7], IEC60870_QUALITY_INVALID);
    EXPECT_TRUE(std::ranges::all_of(bytes.subspan(3, 4), [](auto byte) { return byte == 0; }));
    EXPECT_EQ(stale.value->fields.front().quality, PointQuality::stale);
}

TEST(EvnIec104, NonFiniteValuesCannotAppearOnTheWireAsGood) {
    northbound::EvnProjection capture{};
    capture.fields[0] = {PointQuality::good, std::numeric_limits<float>::infinity(), {}, {}};
    capture.fields[1] = {PointQuality::good, std::numeric_limits<float>::quiet_NaN(), {}, {}};
    EvnMonitoringAsdus asdus;
    ASSERT_TRUE(asdus.encode(EvnProfile::legacy_v1, MonitoringCause::periodic, station_ca, capture));
    const auto bytes = payload(asdus.measurements());
    ASSERT_EQ(bytes.size(), 12 * measured_object_size);
    for (std::size_t offset = 0; offset < bytes.size(); offset += measured_object_size) {
        EXPECT_TRUE(std::ranges::all_of(bytes.subspan(offset + 3, 4), [](auto byte) { return byte == 0; }));
        EXPECT_EQ(bytes[offset + 7], IEC60870_QUALITY_INVALID);
    }
}

TEST(EvnIec104, StatusCarriesBothBooleansAndAppliesStationOffsetOnce) {
    northbound::EvnProjection capture{};
    capture.enable_applied = true;
    EvnMonitoringAsdus asdus;
    ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::station_interrogation, station_ca,
        capture, {utc_midnight_ms + 123, 420}));
    ASSERT_NE(asdus.status(), nullptr);
    expect_header(asdus.status(), station_ca, CS101_COT_INTERROGATED_BY_STATION, M_SP_TB_1, 2);
    const std::array<std::uint8_t, 2 * status_object_size> golden{
        101, 0, 0, 1, 123, 0, 0, 7, 3, 9, 26,
        102, 0, 0, 0, 123, 0, 0, 7, 3, 9, 26,
    };
    EXPECT_TRUE(std::ranges::equal(payload(asdus.status()), golden));
    capture.enable_applied = false;
    capture.device_status_fault = true;
    ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, station_ca, capture,
        {utc_midnight_ms + 123, -30}));
    const std::array<std::uint8_t, status_object_size> previous_day{102, 0, 0, 1, 123, 0, 30, 23, 2, 9, 26};
    EXPECT_TRUE(std::ranges::equal(payload(asdus.status()).last(status_object_size), previous_day));
}

TEST(EvnIec104, InvalidUtcSetsTimestampIvWithoutChangingStatusQuality) {
    northbound::EvnProjection capture{};
    capture.device_status_fault = true;
    EvnMonitoringAsdus asdus;
    for (const EvnStationTime clock : {EvnStationTime{}, EvnStationTime{60'000, -720}, EvnStationTime{UINT64_MAX, 840}}) {
        ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, station_ca, capture, clock));
        const auto bytes = payload(asdus.status());
        ASSERT_EQ(bytes.size(), 2 * status_object_size);
        EXPECT_EQ(bytes[3], 0);
        EXPECT_EQ(bytes[status_object_size + 3], 1);
        EXPECT_NE(bytes[6] & 0x80, 0);
        EXPECT_NE(bytes[status_object_size + 6] & 0x80, 0);
    }
}

TEST(EvnIec104, InvalidSelectionClearsBothHandles) {
    const northbound::EvnProjection capture{};
    EvnMonitoringAsdus asdus;
    ASSERT_TRUE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, station_ca, capture));
    EXPECT_FALSE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, 0, capture));
    EXPECT_EQ(asdus.measurements(), nullptr);
    EXPECT_EQ(asdus.status(), nullptr);
    EXPECT_FALSE(asdus.encode(EvnProfile::legacy_v1, MonitoringCause::periodic, UINT16_MAX, capture));
    EXPECT_FALSE(asdus.encode(static_cast<EvnProfile>(99), MonitoringCause::periodic, station_ca, capture));
    EXPECT_FALSE(asdus.encode(EvnProfile::legacy_v1, static_cast<MonitoringCause>(99), station_ca, capture));
    EXPECT_FALSE(asdus.encode(EvnProfile::evn_2026_v1, MonitoringCause::periodic, station_ca, capture, {utc_midnight_ms, 841}));
    ASSERT_TRUE(asdus.encode(EvnProfile::legacy_v1, MonitoringCause::periodic, UINT16_MAX - 1, capture));
    EXPECT_EQ(asdus.status(), nullptr);
}

TEST(EvnIec104Archive, KeepsOnlyTwelveOriginalValuesAndClockContext) {
    northbound::EvnProjection projection{};
    projection.fields[0] = {PointQuality::good, 2.5F, {}, {}};
    projection.fields[1] = {PointQuality::stale, 28.0F, {}, {}};
    projection.fields[2] = {PointQuality::good, 0.0F, {}, {}};
    projection.fields[3] = {PointQuality::good, std::numeric_limits<float>::infinity(), {}, {}};
    projection.limit_applied_kw = {PointQuality::good, 10.0F, {}, {}};
    projection.enable_applied = true;
    constexpr EvnArchiveStation station{{1}, station_ca};
    const auto record = capture_evn_archive(station, 17, projection, {utc_midnight_ms + 123, 420});
    ASSERT_TRUE(record);
    EXPECT_EQ(record->utc_milliseconds, utc_midnight_ms + 123);
    EXPECT_EQ(record->offset_minutes, 420);
    EXPECT_EQ(record->sequence, 17U);
    EXPECT_EQ(record->valid_bitmap, 5U);

    projection.fields[0].value = 6.0F;
    EvnArchiveAsdu encoder;
    const auto asdu = encoder.encode(*record, station);
    ASSERT_NE(asdu, nullptr);
    expect_header(asdu, station_ca, CS101_COT_PERIODIC, M_ME_TF_1, 12);
    constexpr std::size_t record_words = measured_object_size + 7;
    const auto bytes = payload(asdu);
    ASSERT_EQ(bytes.size(), record_words * northbound::evn_metric_count);
    constexpr std::array<std::uint8_t, record_words> first_golden{1, 0, 0, 0, 0, 0x20, 0x40, 0, 123, 0, 0, 7, 3, 9, 26};
    EXPECT_TRUE(std::ranges::equal(bytes.first(record_words), first_golden));
    for (std::size_t i = 1; i < northbound::evn_metric_count; ++i) {
        const auto object = bytes.subspan(i * record_words, record_words);
        EXPECT_EQ(object[0], i + 1);
        EXPECT_TRUE(std::ranges::all_of(object.subspan(3, 4), [](auto byte) { return byte == 0; }));
        EXPECT_EQ(object[7], i == 2 ? IEC60870_QUALITY_GOOD : IEC60870_QUALITY_INVALID);
        EXPECT_TRUE(std::ranges::equal(object.last(7), std::span(first_golden).last(7)));
    }
}

TEST(EvnIec104Archive, RejectsMissingTimeWrongStationAndInvalidMetadata) {
    constexpr EvnArchiveStation station{{2}, station_ca};
    const northbound::EvnProjection projection{};
    EXPECT_FALSE(capture_evn_archive(station, 1, projection, {{}, 420}));
    EXPECT_FALSE(capture_evn_archive(station, 1, projection, {UINT64_MAX, 420}));
    EXPECT_FALSE(capture_evn_archive(station, 1, projection, {utc_midnight_ms, 841}));
    EXPECT_FALSE(capture_evn_archive(station, 0, projection, {utc_midnight_ms, 0}));
    EXPECT_FALSE(capture_evn_archive({{}, station_ca}, 1, projection, {utc_midnight_ms, 0}));

    EvnArchiveAsdu encoder;
    auto record = capture_evn_archive(station, 1, projection, {utc_midnight_ms, -30});
    ASSERT_TRUE(record);
    EXPECT_EQ(encoder.encode(*record, {{3}, station_ca}), nullptr);
    EXPECT_EQ(encoder.encode(*record, {{2}, station_ca + 1}), nullptr);
    ASSERT_NE(encoder.encode(*record, station), nullptr);
    record->valid_bitmap = 0x1000;
    EXPECT_EQ(encoder.encode(*record, station), nullptr);
}

TEST(EvnIec104, PinnedLibraryLinksLinuxServerAndMasterApis) {
    const std::unique_ptr<sCS104_Slave, decltype(&CS104_Slave_destroy)> slave{
        CS104_Slave_create(4, 2), CS104_Slave_destroy};
    const std::unique_ptr<sCS104_Connection, decltype(&CS104_Connection_destroy)> master{
        CS104_Connection_create("127.0.0.1", 2404), CS104_Connection_destroy};
    ASSERT_TRUE(slave);
    ASSERT_TRUE(master);
    const auto app = CS104_Slave_getAppLayerParameters(slave.get());
    ASSERT_NE(app, nullptr);
    EXPECT_EQ(app->sizeOfCOT, 2);
    EXPECT_EQ(app->sizeOfCA, 2);
    EXPECT_EQ(app->sizeOfIOA, 3);
}

}  // namespace
}  // namespace sbk::edge::iec104
