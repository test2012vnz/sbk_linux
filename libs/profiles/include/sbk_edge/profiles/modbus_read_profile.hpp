#pragma once

#include <sbk_edge/domain/device_snapshot.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::profiles {

inline constexpr std::size_t max_profile_bytes = 16 * 1024;
inline constexpr std::size_t max_profile_points = 64;
inline constexpr std::size_t max_registers_per_block = 125;

enum class ReadFunction { holding_registers = 3, input_registers = 4 };
enum class ReadTransport { rtu, tcp };
enum class RegisterFormat { float32, uint16, uint32, int32 };
enum class WordOrder { msw_first, lsw_first };
enum class IntegerSentinel { none, all_ones };

struct PointRange {
    double minimum;
    double maximum;
};

struct RegisterPoint {
    domain::PointKey key;
    std::uint16_t word_offset;
    double scale;
    RegisterFormat format;
    std::optional<PointRange> range;
};

struct RegisterBlock {
    std::uint16_t address;
    std::uint16_t count;
    std::vector<RegisterPoint> points;
};

struct DeviceCodeProbe {
    std::uint16_t address;
    std::uint16_t count;
    std::uint16_t word_offset;
    std::uint16_t device_code;
};

enum class BlockRead { received, communication_error, configuration_error };
enum class ReadProfileError { input_io, input_too_large, input_too_complex, malformed_json, duplicate_key, schema, mapping };
struct ReadProfileLoad;

class ModbusReadProfile final {
public:
    [[nodiscard]] std::string_view id() const noexcept { return id_; }
    [[nodiscard]] std::uint32_t revision() const noexcept { return revision_; }
    [[nodiscard]] std::string_view variant() const noexcept { return variant_; }
    [[nodiscard]] ReadFunction function() const noexcept { return function_; }
    [[nodiscard]] ReadTransport transport() const noexcept { return transport_; }
    [[nodiscard]] std::optional<DeviceCodeProbe> identity() const noexcept { return identity_; }
    [[nodiscard]] bool matches_device(std::span<const std::uint16_t>) const noexcept;
    [[nodiscard]] std::span<const RegisterBlock> blocks() const noexcept { return blocks_; }
    [[nodiscard]] std::size_t point_count() const noexcept { return point_count_; }

    // An invalid index or insufficient output leaves the caller's buffer intact.
    // A response to `received` must have the exact number of configured words.
    [[nodiscard]] std::optional<std::size_t> decode_block(std::size_t block, BlockRead read,
        std::span<const std::uint16_t> words, domain::DeviceSnapshot::TimePoint sampled_at,
        std::span<domain::PointSample> output) const noexcept;

private:
    ModbusReadProfile(std::string id, std::uint32_t revision, std::string variant, ReadFunction, ReadTransport, WordOrder, IntegerSentinel,
        std::optional<DeviceCodeProbe>, std::vector<RegisterBlock>, std::size_t point_count);

    std::string id_;
    std::uint32_t revision_;
    std::string variant_;
    ReadFunction function_;
    ReadTransport transport_;
    WordOrder word_order_;
    IntegerSentinel integer_sentinel_;
    std::optional<DeviceCodeProbe> identity_;
    std::vector<RegisterBlock> blocks_;
    std::size_t point_count_;

    friend ReadProfileLoad load_modbus_read_profile(std::string_view);
};

struct ReadProfileLoad {
    std::unique_ptr<const ModbusReadProfile> profile;
    std::optional<ReadProfileError> error;
};

[[nodiscard]] ReadProfileLoad load_modbus_read_profile(std::string_view text);
[[nodiscard]] ReadProfileLoad load_modbus_read_profile_file(const std::filesystem::path&);

}  // namespace sbk::edge::profiles
