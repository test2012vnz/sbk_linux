#pragma once

#include "device-snapshot-lab.hpp"

#include <nlohmann/json.hpp>

#include <span>

namespace sbk::edge::lab {

inline constexpr domain::PointId grid_projection_points[]{domain::PointId::voltage_l1_n, domain::PointId::frequency};
inline constexpr domain::PointId solarbk_meter_points[]{domain::PointId::voltage_l1_n, domain::PointId::frequency,
    domain::PointId::active_energy_imported, domain::PointId::active_energy_exported};
inline constexpr domain::PointId solarbk_inverter_points[]{domain::PointId::voltage_l1_n, domain::PointId::frequency,
    domain::PointId::reactive_power_total,
    domain::PointId::daily_energy_generated, domain::PointId::total_energy_generated};

inline nlohmann::json project_site_power(const DeviceSnapshotProbe::Latest& latest, domain::PointId point,
    std::span<const domain::PointId> extra_points = {}) {
    using namespace std::chrono;
    const auto view = latest.load();
    if (!view) { return nullptr; }
    const auto power = view->read({point, 0}, view->received_at(), domain::DeviceSnapshot::Duration::max());
    if (!power) { return nullptr; }
    const auto& stamp = view->stamp();
    const auto& binding = stamp.binding;
    const auto nanos = [](auto at) { return duration_cast<nanoseconds>(at.time_since_epoch()).count(); };
    nlohmann::json result{
        {"id", binding.device_id}, {"epoch", binding.runtime_epoch.bytes},
        {"config_revision", binding.config_revision}, {"identity_generation", binding.identity_generation},
        {"sequence", stamp.sequence}, {"point", domain::find_point_definition(point)->key},
        {"received_ns", nanos(view->received_at())},
        {"sampled_ns", power->sampled_at ? nlohmann::json(nanos(*power->sampled_at)) : nlohmann::json(nullptr)},
        {"quality", static_cast<unsigned>(power->quality)},
        {"watts", power->value ? nlohmann::json(*power->value) : nlohmann::json(nullptr)},
    };
    if (!extra_points.empty()) {
        auto extras = nlohmann::json::array();
        for (const auto id : extra_points) {
            const auto reading = view->read({id}, view->received_at(), domain::DeviceSnapshot::Duration::max());
            if (!reading) { continue; }
            extras.push_back({{"point", domain::find_point_definition(id)->key},
                {"quality", static_cast<unsigned>(reading->quality)},
                {"sampled_ns", reading->sampled_at ? nlohmann::json(nanos(*reading->sampled_at)) : nlohmann::json(nullptr)},
                {"watts", reading->value ? nlohmann::json(*reading->value) : nlohmann::json(nullptr)}});
        }
        result["extra_points"] = std::move(extras);
    }
    return result;
}

}  // namespace sbk::edge::lab
