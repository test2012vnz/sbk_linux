#include <sbk_edge/northbound/grid_limit.hpp>

#include <cmath>

namespace sbk::edge::northbound {

std::optional<std::int32_t> canonical_grid_import_w(GridWireLimit input,
    std::optional<std::uint64_t> capacity_w) noexcept {
    if (!std::isfinite(input.value)) { return std::nullopt; }
    double export_w = 0;
    switch (input.unit) {
        case GridLimitUnit::kw:
            export_w = static_cast<double>(input.value) * 1000.0;
            break;
        case GridLimitUnit::percent:
            if (!capacity_w || *capacity_w == 0 || std::abs(input.value) > 100.0F) { return std::nullopt; }
            export_w = static_cast<double>(*capacity_w) * static_cast<double>(input.value) / 100.0;
            break;
        default: return std::nullopt;
    }
    if (std::abs(export_w) > max_grid_target_w) { return std::nullopt; }
    return static_cast<std::int32_t>(-std::llround(export_w));
}

float evn_export_kw(std::int32_t import_w) noexcept {
    return static_cast<float>(-static_cast<double>(import_w) / 1000.0);
}

std::optional<float> evn_export_percent(std::int32_t import_w, std::optional<std::uint64_t> capacity_w) noexcept {
    if (!capacity_w || *capacity_w == 0) { return std::nullopt; }
    return static_cast<float>(-static_cast<double>(import_w) * 100.0 / static_cast<double>(*capacity_w));
}

}  // namespace sbk::edge::northbound
