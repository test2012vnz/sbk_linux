#pragma once

#include <sbk_edge/ipc/codec.hpp>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace sbk::edge::ipc::development {

inline void require(bool condition) {
    if (!condition) { throw std::invalid_argument("invalid EVN input"); }
}

inline std::int64_t integer(const nlohmann::json& value, std::int64_t min, std::int64_t max) {
    require(value.is_number_integer());
    if (value.is_number_unsigned()) { require(value.get<std::uint64_t>() <= static_cast<std::uint64_t>(max)); }
    const auto result = value.get<std::int64_t>();
    require(result >= min && result <= max);
    return result;
}

inline std::array<std::uint8_t, 16> identity(const nlohmann::json& value) {
    require(value.is_array() && value.size() == 16);
    std::array<std::uint8_t, 16> result{};
    for (std::size_t i = 0; i < result.size(); ++i) { result[i] = static_cast<std::uint8_t>(integer(value[i], 0, 255)); }
    return result;
}

// Bounded textual input for development compositions. The on-device IPC
// payload follows the typed Protobuf contract instead of JSON.
inline TelemetrySnapshot read_projection(const nlohmann::json& input) {
    using namespace std::chrono;
    const auto positive = [](const nlohmann::json& value) {
        require(value.is_number_unsigned() && value.get<std::uint64_t>() > 0);
        return value.get<std::uint64_t>();
    };
    const auto point = [](const nlohmann::json& value) { return domain::MonotonicTime{nanoseconds{integer(value, 0, INT64_MAX)}}; };
    const auto read_field = [&](const nlohmann::json& data) {
        require(data.is_array() && data.size() == 4);
        northbound::EvnField field{};
        field.quality = static_cast<domain::PointQuality>(integer(data[0], 0, 9));
        if (!data[1].is_null()) { require(data[1].is_number()); field.value = data[1].get<float>(); }
        if (!data[2].is_null()) { field.oldest_sample_at = point(data[2]); }
        if (!data[3].is_null()) { field.newest_sample_at = point(data[3]); }
        return field;
    };
    TelemetrySnapshot result{};
    auto& capture = result.capture;
    capture = {{{identity(input.at("epoch"))}, positive(input.at("site_revision"))}, positive(input.at("sequence")),
        point(input.at("captured_ns")), milliseconds{integer(input.at("max_age_ms"), 1, 5000)},
        milliseconds{integer(input.at("max_skew_ms"), 0, 5000)}};
    const auto& fields = input.at("fields");
    require(fields.is_array() && fields.size() == result.fields.size());
    for (std::size_t i = 0; i < result.fields.size(); ++i) { result.fields[i] = read_field(fields[i]); }
    result.limit_applied_kw = read_field(input.at("limit"));
    result.device_status_fault = input.at("fault").get<bool>();
    result.enable_applied = input.at("enable_applied").get<bool>();
    require(telemetry_fresh_at(result, steady_clock::now()));
    return result;
}

}  // namespace sbk::edge::ipc::development
