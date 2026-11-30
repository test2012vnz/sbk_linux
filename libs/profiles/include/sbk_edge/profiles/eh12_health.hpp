#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace sbk::edge::profiles::eh12 {

inline constexpr std::uint16_t faulted_pcs_address = 203;
inline constexpr std::size_t faulted_pcs_words = 1;
inline constexpr std::uint16_t health_address = 218;
inline constexpr std::size_t health_words = 20;

// Pass an empty span when the corresponding FC04 response was unusable.
[[nodiscard]] domain::PointSample battery_fault(std::span<const std::uint16_t> faulted_pcs,
    std::span<const std::uint16_t> health, domain::DeviceSnapshot::TimePoint sampled_at) noexcept;

}  // namespace sbk::edge::profiles::eh12
