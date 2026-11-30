#include <sbk_edge/iec104/evn_archive.hpp>
#include <sbk_edge/iec104/evn_monitoring.hpp>

#include <cs101_information_objects.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

namespace sbk::edge::iec104 {
namespace {

using namespace std::chrono;
using Quality = domain::PointQuality;

constexpr std::int16_t timezone_limit_minutes = 14 * 60;
constexpr std::uint64_t ms_per_minute = 60'000;
constexpr auto wire_start_ms = static_cast<std::uint64_t>(
    duration_cast<milliseconds>(sys_days{2000y / January / 1}.time_since_epoch()).count());
constexpr auto wire_end_ms = static_cast<std::uint64_t>(
    duration_cast<milliseconds>(sys_days{2100y / January / 1}.time_since_epoch()).count());

bool valid_common_address(std::uint16_t common_address) noexcept {
    return common_address != 0 && common_address != UINT16_MAX;
}

std::optional<std::uint64_t> local_time_ms(EvnStationTime clock) noexcept {
    if (clock.offset_minutes < -timezone_limit_minutes || clock.offset_minutes > timezone_limit_minutes ||
        !clock.utc_milliseconds || *clock.utc_milliseconds == 0 ||
        *clock.utc_milliseconds >= wire_end_ms + timezone_limit_minutes * ms_per_minute) { return std::nullopt; }
    const auto utc = *clock.utc_milliseconds;
    const auto delta = static_cast<std::uint64_t>(std::abs(clock.offset_minutes)) * ms_per_minute;
    if (clock.offset_minutes < 0 && utc < delta) { return std::nullopt; }
    const auto local = clock.offset_minutes < 0 ? utc - delta : utc + delta;
    if (local < wire_start_ms || local >= wire_end_ms) { return std::nullopt; }
    return local;
}

bool good(const northbound::EvnField& field) noexcept {
    return field.quality == Quality::good && field.value && std::isfinite(*field.value);
}

bool encode_measurements(CS101_ASDU asdu, const northbound::EvnProjection& capture, bool extended) noexcept {
    // Reuse one library object. addInformationObject encodes a copy in the ASDU.
    const std::unique_ptr<sMeasuredValueShort, decltype(&MeasuredValueShort_destroy)> object{
        MeasuredValueShort_create(nullptr, 0, 0.0F, IEC60870_QUALITY_INVALID), MeasuredValueShort_destroy};
    if (!object) { return false; }
    const auto add = [&](int ioa, const northbound::EvnField& field) {
        const bool valid = good(field);
        const auto point = MeasuredValueShort_create(object.get(), ioa,
            valid ? *field.value : 0.0F, valid ? IEC60870_QUALITY_GOOD : IEC60870_QUALITY_INVALID);
        return point && CS101_ASDU_addInformationObject(asdu, reinterpret_cast<InformationObject>(point));
    };
    for (std::size_t i = 0; i < capture.fields.size(); ++i) {
        if (!add(evn_first_telemetry_ioa + static_cast<int>(i), capture.fields[i])) { return false; }
    }
    return !extended || add(evn_export_limit_ioa, capture.limit_applied_kw);
}

bool encode_status(CS101_ASDU asdu, const northbound::EvnProjection& capture, EvnStationTime clock) noexcept {
    const auto local = local_time_ms(clock);
    sCP56Time2a timestamp_storage{};
    const auto stamp = CP56Time2a_createFromMsTimestamp(&timestamp_storage, local.value_or(0));
    if (!stamp) { return false; }
    CP56Time2a_setInvalid(stamp, !local);
    const std::unique_ptr<sSinglePointWithCP56Time2a, decltype(&SinglePointWithCP56Time2a_destroy)> object{
        SinglePointWithCP56Time2a_create(nullptr, evn_enable_applied_ioa, capture.enable_applied, IEC60870_QUALITY_GOOD, stamp),
        SinglePointWithCP56Time2a_destroy};
    if (!object || !CS101_ASDU_addInformationObject(asdu, reinterpret_cast<InformationObject>(object.get()))) { return false; }
    const auto point = SinglePointWithCP56Time2a_create(object.get(),
        evn_device_status_ioa, capture.device_status_fault, IEC60870_QUALITY_GOOD, stamp);
    return point && CS101_ASDU_addInformationObject(asdu, reinterpret_cast<InformationObject>(point));
}

}  // namespace

bool valid_evn_archive_station(EvnArchiveStation station) noexcept {
    return valid_common_address(station.common_address) &&
        std::ranges::any_of(station.identity, [](std::uint8_t value) { return value != 0; });
}

bool EvnMonitoringAsdus::encode(EvnProfile profile, MonitoringCause cause, std::uint16_t common_address,
    const northbound::EvnProjection& capture, EvnStationTime clock) noexcept {
    measurements_ = nullptr;
    status_ = nullptr;
    const bool extended = profile == EvnProfile::evn_2026_v1;
    if ((!extended && profile != EvnProfile::legacy_v1) || !valid_common_address(common_address) ||
        (extended && (clock.offset_minutes < -timezone_limit_minutes || clock.offset_minutes > timezone_limit_minutes))) {
        return false;
    }
    CS101_CauseOfTransmission cot;
    switch (cause) {
        case MonitoringCause::periodic: cot = CS101_COT_PERIODIC; break;
        case MonitoringCause::station_interrogation: cot = CS101_COT_INTERROGATED_BY_STATION; break;
        default: return false;
    }
    const auto samples = CS101_ASDU_initializeStatic(&measurement_storage_, &parameters_, false, cot, 0,
        common_address, false, false);
    if (!samples || !encode_measurements(samples, capture, extended)) { return false; }
    if (extended) {
        const auto states = CS101_ASDU_initializeStatic(&status_storage_, &parameters_, false, cot, 0,
            common_address, false, false);
        if (!states || !encode_status(states, capture, clock)) { return false; }
        status_ = states;
    }
    measurements_ = samples;
    return true;
}

std::optional<EvnArchiveSample> capture_evn_archive(EvnArchiveStation station, std::uint64_t sequence,
    const northbound::EvnProjection& projection, EvnStationTime clock) noexcept {
    if (!valid_evn_archive_station(station) || sequence == 0 || !local_time_ms(clock)) { return std::nullopt; }
    EvnArchiveSample sample{station, sequence, *clock.utc_milliseconds, clock.offset_minutes};
    for (std::size_t i = 0; i < projection.fields.size(); ++i) {
        const auto& field = projection.fields[i];
        if (!good(field)) { continue; }
        sample.values[i] = *field.value;
        sample.valid_bitmap |= static_cast<std::uint16_t>(1U << i);
    }
    return sample;
}

bool valid_evn_archive_sample(const EvnArchiveSample& sample, EvnArchiveStation expected) noexcept {
    constexpr auto used_quality_bits = static_cast<std::uint16_t>((1U << northbound::evn_metric_count) - 1U);
    if (!valid_evn_archive_station(expected) || sample.station != expected || sample.sequence == 0 ||
        (sample.valid_bitmap & ~used_quality_bits) != 0) { return false; }
    for (std::size_t i = 0; i < sample.values.size(); ++i) {
        if ((sample.valid_bitmap & (1U << i)) != 0 && !std::isfinite(sample.values[i])) { return false; }
    }
    return local_time_ms({sample.utc_milliseconds, sample.offset_minutes}).has_value();
}

CS101_ASDU EvnArchiveAsdu::encode(const EvnArchiveSample& sample, EvnArchiveStation expected) noexcept {
    if (!valid_evn_archive_sample(sample, expected)) { return nullptr; }
    const auto time_ms = local_time_ms({sample.utc_milliseconds, sample.offset_minutes});
    if (!time_ms) { return nullptr; }
    sCP56Time2a time{};
    const auto stamp = CP56Time2a_createFromMsTimestamp(&time, *time_ms);
    if (!stamp) { return nullptr; }
    const auto asdu = CS101_ASDU_initializeStatic(&storage_, &parameters_, false, CS101_COT_PERIODIC, 0,
        sample.station.common_address, false, false);
    if (!asdu) { return nullptr; }
    const std::unique_ptr<sMeasuredValueShortWithCP56Time2a, decltype(&MeasuredValueShortWithCP56Time2a_destroy)> object{
        MeasuredValueShortWithCP56Time2a_create(nullptr, 0, 0.0F, IEC60870_QUALITY_INVALID, stamp),
        MeasuredValueShortWithCP56Time2a_destroy};
    if (!object) { return nullptr; }
    for (std::size_t i = 0; i < sample.values.size(); ++i) {
        const bool valid = (sample.valid_bitmap & (1U << i)) != 0;
        const auto point = MeasuredValueShortWithCP56Time2a_create(object.get(), evn_first_telemetry_ioa + static_cast<int>(i),
            valid ? sample.values[i] : 0.0F, valid ? IEC60870_QUALITY_GOOD : IEC60870_QUALITY_INVALID, stamp);
        if (!point || !CS101_ASDU_addInformationObject(asdu, reinterpret_cast<InformationObject>(point))) { return nullptr; }
    }
    return asdu;
}

}  // namespace sbk::edge::iec104
