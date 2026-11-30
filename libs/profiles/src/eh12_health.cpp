#include <sbk_edge/profiles/eh12_health.hpp>

#include <algorithm>

namespace sbk::edge::profiles::eh12 {

domain::PointSample battery_fault(std::span<const std::uint16_t> faulted_pcs,
    std::span<const std::uint16_t> health, domain::DeviceSnapshot::TimePoint sampled_at) noexcept {
    constexpr domain::PointKey key{domain::PointId::battery_fault};
    if (faulted_pcs.size() != faulted_pcs_words || health.size() != health_words) {
        return {key, {domain::PointQuality::communication_error, {}, {}}};
    }
    constexpr std::size_t alarm_offset = 10;
    const bool faulted = faulted_pcs.front() != 0 || std::ranges::any_of(health.subspan(alarm_offset), [](auto word) { return word != 0; });
    return {key, {domain::PointQuality::good, faulted ? 1.0 : 0.0, sampled_at}};
}

}  // namespace sbk::edge::profiles::eh12
