#include <sbk_edge/modbus/solarbk_registers.hpp>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <string_view>
#include <utility>

namespace sbk::edge::modbus {
namespace {

constexpr std::string_view product_name = "BELINK V3";
constexpr std::uint16_t gateway_device_type = 42;
constexpr double wh_per_kwh = 1000;

void put_text(std::span<std::uint16_t> words, std::string_view text) noexcept {
    const auto size = std::min(words.size() * 2, text.substr(0, text.find('\0')).size());
    for (std::size_t byte = 0; byte < size; ++byte) {
        const auto value = static_cast<std::uint8_t>(text[byte]);
        const unsigned shift = byte % 2 == 0 ? 8 : 0;
        words[byte / 2] |= static_cast<std::uint16_t>(static_cast<unsigned>(value) << shift);
    }
}

void put_words(std::span<std::uint16_t> words, std::uint64_t value) noexcept {
    for (auto& word : words) {
        word = static_cast<std::uint16_t>(value);
        value >>= 16U;
    }
}

template <typename Integer>
Integer rounded_saturated(double value) noexcept {
    if (!std::isfinite(value)) { return 0; }
    const double rounded = std::round(value);
    constexpr auto low = std::numeric_limits<Integer>::lowest();
    constexpr auto high = std::numeric_limits<Integer>::max();
    // Compare before casting, including when U64 max rounds to 2^64 as a double.
    if (rounded <= static_cast<double>(low)) { return low; }
    if (rounded >= static_cast<double>(high)) { return high; }
    return static_cast<Integer>(rounded);
}

using domain::DeviceSnapshot;
using domain::PointId;
using Class = SolarBkDeviceClass;
constexpr std::uint16_t max_mppt_channels = 16;

static_assert(solarbk_inverter_base + solarbk_max_inverters * solarbk_device_stride == solarbk_meter_base);
static_assert(solarbk_meter_base + solarbk_max_meters * solarbk_device_stride == solarbk_irradiation_base);

struct LegacyProfileCode {
    std::string_view id;
    Class device_class;
    std::uint16_t code;
};

constexpr LegacyProfileCode profile_codes[]{
    {"sma.sunspec", Class::inverter, 8},
    {"sungrow.string-inverter", Class::inverter, 14},
    {"mikro.dpm380", Class::meter, 1},
    {"schneider.pm5300", Class::meter, 38},
};

std::uint16_t legacy_code(const SolarBkInventoryDevice& device) noexcept {
    const auto match = std::ranges::find(profile_codes, device.profile_id, &LegacyProfileCode::id);
    return match != std::end(profile_codes) && match->device_class == device.device_class ? match->code : 0;
}

enum class Format { u16, i16, u32, i32 };

struct Field {
    std::uint16_t offset;
    PointId point;
    Format format;
    double factor{1.0};
    std::uint16_t instance{};
    double divisor{1.0};
};

constexpr Field inverter_fields[]{
    {24, PointId::daily_energy_generated, Format::u32, 1.0, 0, wh_per_kwh},
    {26, PointId::total_energy_generated, Format::u32, 1.0, 0, wh_per_kwh},
    {28, PointId::active_power_total, Format::i32},
    {30, PointId::reactive_power_total, Format::i32},
    {32, PointId::apparent_power_total, Format::u32},
    {34, PointId::power_factor_total, Format::i16, 1000.0},
    {35, PointId::current_l1, Format::i16},
    {36, PointId::current_l2, Format::i16},
    {37, PointId::current_l3, Format::i16},
    {38, PointId::voltage_l1_l2, Format::u16},
    {39, PointId::voltage_l2_l3, Format::u16},
    {40, PointId::voltage_l3_l1, Format::u16},
    {41, PointId::voltage_l1_n, Format::u16},
    {42, PointId::voltage_l2_n, Format::u16},
    {43, PointId::voltage_l3_n, Format::u16},
    {44, PointId::frequency, Format::u16},
    {45, PointId::internal_temperature, Format::u16},
    {46, PointId::device_operating_word, Format::u16, 1.0, 1},
    {47, PointId::device_fault_word, Format::u32, 1.0, 1},
};

constexpr Field meter_fields[]{
    {24, PointId::current_l1, Format::i32},
    {26, PointId::current_l2, Format::i32},
    {28, PointId::current_l3, Format::i32},
    {32, PointId::voltage_l1_n, Format::u32},
    {34, PointId::voltage_l2_n, Format::u32},
    {36, PointId::voltage_l3_n, Format::u32},
    {40, PointId::voltage_l1_l2, Format::u32},
    {42, PointId::voltage_l2_l3, Format::u32},
    {44, PointId::voltage_l3_l1, Format::u32},
    {46, PointId::frequency, Format::i32},
    {48, PointId::active_power_total, Format::i32},
    {50, PointId::active_power_l1, Format::i32},
    {52, PointId::active_power_l2, Format::i32},
    {54, PointId::active_power_l3, Format::i32},
    {56, PointId::apparent_power_total, Format::i32},
    {58, PointId::apparent_power_l1, Format::i32},
    {60, PointId::apparent_power_l2, Format::i32},
    {62, PointId::apparent_power_l3, Format::i32},
    {64, PointId::reactive_power_total, Format::i32},
    {66, PointId::reactive_power_l1, Format::i32},
    {68, PointId::reactive_power_l2, Format::i32},
    {70, PointId::reactive_power_l3, Format::i32},
    {72, PointId::power_factor_total, Format::i32, 1000.0},
    {74, PointId::active_energy_exported, Format::i32},
    {82, PointId::active_energy_imported, Format::i32},
    {90, PointId::apparent_energy_exported, Format::i32},
    {92, PointId::apparent_energy_imported, Format::i32},
    {94, PointId::reactive_energy_exported, Format::i32},
    {102, PointId::reactive_energy_imported, Format::i32},
};

struct SlotWindow {
    std::span<std::uint16_t> words;
    std::size_t start;

    [[nodiscard]] bool intersects(std::size_t offset, std::size_t count) const noexcept {
        return offset < start + words.size() && start < offset + count;
    }

    void copy(std::size_t offset, std::span<const std::uint16_t> source) const noexcept {
        if (!intersects(offset, source.size())) { return; }
        const auto first = std::max(offset, start);
        const auto last = std::min(offset + source.size(), start + words.size());
        std::ranges::copy(source.subspan(first - offset, last - first), words.subspan(first - start).begin());
    }

    void text(std::size_t offset, const std::array<char, solarbk_serial_bytes>& value) const noexcept {
        constexpr auto count = solarbk_serial_bytes / 2;
        if (!intersects(offset, count)) { return; }
        std::array<std::uint16_t, count> encoded{};
        put_text(encoded, {value.data(), value.size()});
        copy(offset, encoded);
    }

    void word(std::size_t offset, std::uint16_t value) const noexcept {
        if (intersects(offset, 1)) { words[offset - start] = value; }
    }
};

struct SlotTelemetry {
    const DeviceSnapshot& snapshot;
    DeviceSnapshot::TimePoint now;
    DeviceSnapshot::Duration max_age;
    SlotWindow window;

    [[nodiscard]] double value(PointId point, std::uint16_t instance = 0) const noexcept {
        const auto reading = snapshot.read({point, instance}, now, max_age);
        return reading && reading->quality == domain::PointQuality::good ? *reading->value : 0.0;
    }

    void integer(std::size_t offset, Format format, double measurement) const noexcept {
        switch (format) {
            case Format::u16:
                window.word(offset, rounded_saturated<std::uint16_t>(measurement));
                return;
            case Format::i16:
                window.word(offset, static_cast<std::uint16_t>(rounded_saturated<std::int16_t>(measurement)));
                return;
            case Format::u32:
            case Format::i32: {
                const auto bits = format == Format::u32 ? rounded_saturated<std::uint32_t>(measurement) :
                    static_cast<std::uint32_t>(rounded_saturated<std::int32_t>(measurement));
                const std::array encoded{static_cast<std::uint16_t>(bits), static_cast<std::uint16_t>(bits >> 16U)};
                window.copy(offset, encoded);
                return;
            }
        }
    }

    void field(Field field) const noexcept {
        const auto width = field.format == Format::u16 || field.format == Format::i16 ? 1U : 2U;
        if (!window.intersects(field.offset, width)) { return; }
        integer(field.offset, field.format, value(field.point, field.instance) * field.factor / field.divisor);
    }

    void mean(std::size_t offset, Format format, PointId first, PointId second, PointId third) const noexcept {
        if (window.intersects(offset, 2)) {
            // Legacy treats an unavailable phase as zero and keeps a divisor of three.
            integer(offset, format, (value(first) + value(second) + value(third)) / 3.0);
        }
    }
};

void inverter_telemetry(SlotTelemetry telemetry, std::uint16_t channels) noexcept {
    for (const auto field : inverter_fields) { telemetry.field(field); }
    telemetry.window.word(58, channels);
    for (std::uint16_t i = 0; i < channels; ++i) {
        const auto offset = static_cast<std::uint16_t>(59U + 3U * i);
        const auto instance = static_cast<std::uint16_t>(i + 1U);
        telemetry.field({offset, PointId::dc_mppt_voltage, Format::u16, 10.0, instance});
        telemetry.field({static_cast<std::uint16_t>(offset + 1U), PointId::dc_mppt_current, Format::i16, 10.0, instance});
        telemetry.field({static_cast<std::uint16_t>(offset + 2U), PointId::dc_mppt_power, Format::i16, 10.0, instance});
    }
}

void meter_telemetry(SlotTelemetry telemetry, SolarBkMeterRole role) noexcept {
    for (const auto field : meter_fields) { telemetry.field(field); }
    telemetry.mean(22, Format::i32, PointId::current_l1, PointId::current_l2, PointId::current_l3);
    telemetry.mean(30, Format::u32, PointId::voltage_l1_n, PointId::voltage_l2_n, PointId::voltage_l3_n);
    telemetry.mean(38, Format::u32, PointId::voltage_l1_l2, PointId::voltage_l2_l3, PointId::voltage_l3_l1);
    telemetry.window.word(110, static_cast<std::uint16_t>(role));
}

}  // namespace

SolarBkHeaderWords encode_solarbk_header(const SolarBkHeader& header) noexcept {
    SolarBkHeaderWords encoded{};
    const std::span words(encoded);
    put_text(words.subspan<0, 10>(), product_name);
    put_text(words.subspan<10, 10>(), {header.serial.data(), header.serial.size()});
    words[20] = gateway_device_type;
    put_words(words.subspan<21, 2>(), header.captured_at_epoch_seconds);
    put_words(words.subspan<23, 2>(), rounded_saturated<std::uint32_t>(header.production_active_power_w));
    put_words(words.subspan<25, 2>(), static_cast<std::uint32_t>(rounded_saturated<std::int32_t>(header.reactive_power_var)));
    put_words(words.subspan<27, 2>(), rounded_saturated<std::uint32_t>(header.daily_energy_wh / wh_per_kwh));
    put_words(words.subspan<29, 4>(), rounded_saturated<std::uint64_t>(header.total_energy_wh / wh_per_kwh));
    words[33] = static_cast<std::uint16_t>(std::min<std::size_t>(header.inverter_count, solarbk_max_inverters));
    words[34] = static_cast<std::uint16_t>(std::min<std::size_t>(header.meter_count, solarbk_max_meters));
    // The Aster encoder emits zero at IR35, IR38..41 and IR58.
    put_words(words.subspan<36, 2>(), std::min<std::uint64_t>(header.production_capacity_w, UINT32_MAX));
    const auto& feedback = header.feedback;
    words[42] = feedback.flags;
    put_words(words.subspan<43, 2>(), feedback.pv_controllable_capacity_w);
    put_words(words.subspan<45, 2>(), static_cast<std::uint32_t>(feedback.pcs_measured_power_w));
    put_words(words.subspan<47, 2>(), feedback.pcs_available_charge_w);
    put_words(words.subspan<49, 2>(), feedback.pcs_available_discharge_w);
    put_words(words.subspan<51, 2>(), feedback.pv_applied_ceiling_w);
    put_words(words.subspan<53, 2>(), static_cast<std::uint32_t>(feedback.pcs_applied_target_w));
    words[55] = feedback.reasons;
    put_words(words.subspan<56, 2>(), static_cast<std::uint32_t>(feedback.pv_measured_power_w));
    put_words(words.subspan<59, 2>(), static_cast<std::uint32_t>(feedback.grid_power_w));
    return encoded;
}

bool read_solarbk_header(const SolarBkHeaderWords& header, std::uint16_t address,
    std::span<std::uint16_t> output) noexcept {
    if (output.empty() || address >= header.size() || output.size() > header.size() - address) {
        return false;
    }
    std::ranges::copy(std::span(header).subspan(address, output.size()), output.begin());
    return true;
}

std::optional<SolarBkInputMap> SolarBkInputMap::build(SolarBkHeader header, domain::RuntimeEpoch epoch,
    TimePoint captured_at, Duration max_age, std::span<const SolarBkInventoryDevice> devices) {
    if (!epoch.valid() || captured_at < TimePoint{} || max_age <= Duration::zero() ||
        devices.size() > solarbk_max_inventory) { return std::nullopt; }

    SolarBkInputMap map;
    map.captured_at_ = captured_at;
    map.max_age_ = max_age;
    map.coverage_.configured = devices.size();
    std::array<const SolarBkInventoryDevice*, solarbk_max_inventory> order;
    std::size_t inverter_count = 0;
    std::size_t meter_count = 0;
    const auto sorted = std::span(order).first(devices.size());
    for (std::size_t i = 0; i < devices.size(); ++i) {
        const auto& device = devices[i];
        if (!device.expected.valid() || device.expected.runtime_epoch != epoch ||
            device.meter_role > SolarBkMeterRole::swh) { return std::nullopt; }
        switch (device.device_class) {
            case Class::inverter: ++inverter_count; break;
            case Class::meter: ++meter_count; break;
            case Class::irradiation: ++map.coverage_.irradiation_configured; break;
            case Class::other: break;
            default: return std::nullopt;
        }
        sorted[i] = &device;
    }
    const auto id = [](const SolarBkInventoryDevice* device) { return device->expected.device_id; };
    std::ranges::sort(sorted, {}, id);
    if (std::ranges::adjacent_find(sorted, {}, id) != sorted.end()) { return std::nullopt; }

    map.coverage_.inverter_slots = std::min<std::size_t>(inverter_count, solarbk_max_inverters);
    map.coverage_.meter_slots = std::min<std::size_t>(meter_count, solarbk_max_meters);
    map.inverters_.reserve(map.coverage_.inverter_slots);
    map.meters_.reserve(map.coverage_.meter_slots);
    map.coverage_.unmapped_device_ids.reserve(devices.size() - map.coverage_.inverter_slots - map.coverage_.meter_slots);
    for (const auto* device : sorted) {
        const bool inverter = device->device_class == Class::inverter;
        const bool meter = device->device_class == Class::meter;
        if ((inverter && map.inverters_.size() < map.coverage_.inverter_slots) ||
            (meter && map.meters_.size() < map.coverage_.meter_slots)) {
            Slot slot{device->product, device->serial, legacy_code(*device), std::min(device->mppt_count, max_mppt_channels),
                device->meter_role, {}};
            if (slot.product.front() == '\0') {
                std::ranges::copy(device->profile_id.substr(0, slot.product.size()), slot.product.begin());
            }
            if (device->snapshot && device->snapshot->stamp().binding == device->expected &&
                device->snapshot->received_at() <= captured_at) {
                slot.snapshot = device->snapshot;
            }
            auto& region = inverter ? map.inverters_ : map.meters_;
            region.push_back(std::move(slot));
        } else {
            map.coverage_.unmapped_device_ids.push_back(device->expected.device_id);
        }
    }

    header.inverter_count = map.coverage_.inverter_slots;
    header.meter_count = map.coverage_.meter_slots;
    map.header_ = encode_solarbk_header(header);
    return map;
}

bool SolarBkInputMap::read(std::uint16_t address, std::span<std::uint16_t> output, TimePoint now) const noexcept {
    if (!solarbk_valid_input_window(address, output.size()) || now < captured_at_ || now - captured_at_ > max_age_) {
        return false;
    }
    std::ranges::fill(output, 0);
    if (address < header_.size()) {
        const auto count = std::min(output.size(), header_.size() - address);
        std::ranges::copy(std::span(header_).subspan(address, count), output.begin());
    }
    const auto end = address + output.size();
    const auto region = [&](std::span<const Slot> slots, std::size_t base, bool inverter) {
        if (end <= base || address >= base + slots.size() * solarbk_device_stride) { return; }
        const auto first = std::max<std::size_t>(address, base);
        const auto last = std::min(end, base + slots.size() * solarbk_device_stride);
        for (auto index = (first - base) / solarbk_device_stride;
             base + index * solarbk_device_stride < last; ++index) {
            const auto slot_base = base + index * solarbk_device_stride;
            const auto start = std::max<std::size_t>(address, slot_base);
            const auto stop = std::min(end, slot_base + solarbk_device_stride);
            const SlotWindow window{output.subspan(start - address, stop - start), start - slot_base};
            const auto& slot = slots[index];
            window.text(0, slot.product);
            window.text(10, slot.serial);
            window.word(20, slot.profile_code);
            if (!window.intersects(21, solarbk_device_stride - 21U) ||
                !slot.snapshot || slot.snapshot->quality(now, max_age_) == domain::SnapshotQuality::unavailable) { continue; }
            window.word(21, 1);
            const SlotTelemetry telemetry{*slot.snapshot, now, max_age_, window};
            if (inverter) { inverter_telemetry(telemetry, slot.mppt_count); }
            else { meter_telemetry(telemetry, slot.meter_role); }
        }
    };
    region(inverters_, solarbk_inverter_base, true);
    region(meters_, solarbk_meter_base, false);
    // Aster reserves the irradiation area and emits zero even for configured sensors.
    return true;
}

}  // namespace sbk::edge::modbus
