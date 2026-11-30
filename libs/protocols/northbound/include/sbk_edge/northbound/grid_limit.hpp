#pragma once

#include <cstdint>
#include <optional>

namespace sbk::edge::northbound {

inline constexpr std::int32_t max_grid_target_w = 1'000'000'000;

enum class GridLimitUnit { kw, percent };

struct GridWireLimit {
    GridLimitUnit unit;
    float value;
};

// EVN wire values are positive for export, canonical grid targets are positive
// for import. The percentage basis is trusted capacity for the current zone.
[[nodiscard]] std::optional<std::int32_t> canonical_grid_import_w(GridWireLimit,
    std::optional<std::uint64_t> controllable_capacity_w) noexcept;
[[nodiscard]] float evn_export_kw(std::int32_t import_w) noexcept;
[[nodiscard]] std::optional<float> evn_export_percent(std::int32_t import_w,
    std::optional<std::uint64_t> controllable_capacity_w) noexcept;

}  // namespace sbk::edge::northbound
