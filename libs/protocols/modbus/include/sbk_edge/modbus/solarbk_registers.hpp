#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace sbk::edge::modbus {

inline constexpr char solarbk_legacy_profile_id[] = "solarbk.legacy-v1";
inline constexpr std::uint16_t solarbk_header_words = 61;
inline constexpr std::uint16_t solarbk_max_inverters = 30;
inline constexpr std::uint16_t solarbk_max_meters = 15;
inline constexpr std::size_t solarbk_serial_bytes = 20;
inline constexpr std::uint16_t solarbk_input_words = 5650;
inline constexpr std::uint16_t solarbk_inverter_base = 100;
inline constexpr std::uint16_t solarbk_meter_base = 3700;
inline constexpr std::uint16_t solarbk_irradiation_base = 5500;
inline constexpr std::uint16_t solarbk_device_stride = 120;
inline constexpr std::uint16_t solarbk_max_read_words = 125;
inline constexpr std::size_t solarbk_max_inventory = 300;

enum class SolarBkFeedbackFlag : std::uint16_t {
    external_mode = 1U << 0U,
    heartbeat_alive = 1U << 1U,
    pv_data_valid = 1U << 2U,
    pcs_data_valid = 1U << 3U,
    pv_readback_complete = 1U << 4U,
    pcs_readback_complete = 1U << 5U,
    pv_present = 1U << 6U,
    pcs_present = 1U << 7U,
    split_target_writes = 1U << 8U,
};

// Wire-ready feedback. The snapshot adapter owns presence, quality and readback validation.
struct SolarBkFeedback {
    std::uint16_t flags{};
    std::uint32_t pv_controllable_capacity_w{};
    std::int32_t pcs_measured_power_w{};  // Positive discharge.
    std::uint32_t pcs_available_charge_w{};
    std::uint32_t pcs_available_discharge_w{};
    std::uint32_t pv_applied_ceiling_w{};
    std::int32_t pcs_applied_target_w{};
    std::uint16_t reasons{};
    std::int32_t pv_measured_power_w{};   // Positive generation.
    std::int32_t grid_power_w{};          // Positive import.
};

struct SolarBkHeader {
    std::array<char, solarbk_serial_bytes> serial{};
    std::uint32_t captured_at_epoch_seconds{};
    double production_active_power_w{};
    double reactive_power_var{};
    double daily_energy_wh{};
    double total_energy_wh{};
    std::uint64_t production_capacity_w{};
    std::size_t inverter_count{};
    std::size_t meter_count{};
    SolarBkFeedback feedback{};
};

using SolarBkHeaderWords = std::array<std::uint16_t, solarbk_header_words>;

[[nodiscard]] SolarBkHeaderWords encode_solarbk_header(const SolarBkHeader&) noexcept;

// Only windows wholly inside IR0..60 are supported. Errors leave output unchanged.
[[nodiscard]] bool read_solarbk_header(const SolarBkHeaderWords&, std::uint16_t address,
    std::span<std::uint16_t> output) noexcept;

enum class SolarBkDeviceClass { inverter, meter, irradiation, other };
enum class SolarBkMeterRole : std::uint16_t { unspecified = 0, production = 1, grid = 2, load = 3, swh = 4 };

struct SolarBkInventoryDevice {
    domain::DeviceSnapshotBinding expected;
    SolarBkDeviceClass device_class{SolarBkDeviceClass::other};
    std::string_view profile_id;
    std::array<char, solarbk_serial_bytes> product{};
    std::array<char, solarbk_serial_bytes> serial{};
    std::uint16_t mppt_count{};
    SolarBkMeterRole meter_role{};
    std::shared_ptr<const domain::DeviceSnapshot> snapshot;
};

struct SolarBkCoverage {
    std::size_t configured{};
    std::size_t inverter_slots{};
    std::size_t meter_slots{};
    std::size_t irradiation_configured{};
    std::vector<std::uint32_t> unmapped_device_ids;
};

[[nodiscard]] constexpr bool solarbk_valid_input_window(std::uint16_t address, std::size_t count) noexcept {
    return address < solarbk_input_words && count != 0 && count <= solarbk_max_read_words &&
        count <= static_cast<std::size_t>(solarbk_input_words - address);
}

class SolarBkInputMap final {
public:
    using TimePoint = domain::DeviceSnapshot::TimePoint;
    using Duration = domain::DeviceSnapshot::Duration;

    // All inventory entries must belong to the capture epoch and have unique IDs.
    // Slots and their metadata are republished together on an inventory change.
    [[nodiscard]] static std::optional<SolarBkInputMap> build(SolarBkHeader, domain::RuntimeEpoch,
        TimePoint captured_at, Duration max_age, std::span<const SolarBkInventoryDevice>);

    [[nodiscard]] const SolarBkCoverage& coverage() const noexcept { return coverage_; }
    // Invalid or expired reads leave output untouched. Device points age per request.
    [[nodiscard]] bool read(std::uint16_t address, std::span<std::uint16_t> output, TimePoint now) const noexcept;

private:
    SolarBkInputMap() = default;

    struct Slot {
        std::array<char, solarbk_serial_bytes> product;
        std::array<char, solarbk_serial_bytes> serial;
        std::uint16_t profile_code{};
        std::uint16_t mppt_count{};
        SolarBkMeterRole meter_role{};
        std::shared_ptr<const domain::DeviceSnapshot> snapshot;
    };

    SolarBkHeaderWords header_{};
    TimePoint captured_at_{};
    Duration max_age_{};
    SolarBkCoverage coverage_;
    std::vector<Slot> inverters_;
    std::vector<Slot> meters_;
};

}  // namespace sbk::edge::modbus
