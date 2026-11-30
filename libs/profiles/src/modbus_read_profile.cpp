#include <sbk_edge/profiles/modbus_read_profile.hpp>
#include <sbk_edge/platform/file_input.hpp>

#include "modbus_read_schema.hpp"

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include <bit>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace sbk::edge::profiles {
namespace {
using Json = nlohmann::json;
using Error = ReadProfileError;
using domain::PointQuality;
constexpr std::size_t max_json_events = 4096;
constexpr int max_json_depth = 8;
constexpr std::size_t max_json_string_bytes = 128;
constexpr std::uint32_t register_space = 65536;
static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559);

ReadProfileLoad failure(Error error) { return {nullptr, error}; }

struct ParseRejection { Error error; };

Json parse(std::string_view text) {
    if (text.find('\0') != text.npos) { throw ParseRejection{Error::malformed_json}; }
    std::size_t events = 0;
    std::vector<std::set<std::string>> keys;
    return Json::parse(text.begin(), text.end(), [&](int depth, Json::parse_event_t event, Json& parsed) {
        if (depth > max_json_depth || ++events > max_json_events ||
            (parsed.is_string() && parsed.get_ref<const std::string&>().size() > max_json_string_bytes)) {
            throw ParseRejection{Error::input_too_complex};
        }
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        else if (event == Json::parse_event_t::key && !keys.back().insert(parsed.get_ref<const std::string&>()).second) {
            throw ParseRejection{Error::duplicate_key};
        }
        return true;
    });
}

const nlohmann::json_schema::json_validator& schema_validator(unsigned version) {
    if (version == 3) {
        static const nlohmann::json_schema::json_validator validator(Json::parse(detail::tcp_input_schema));
        return validator;
    }
    if (version == 2) {
        static const nlohmann::json_schema::json_validator validator(Json::parse(detail::input_schema));
        return validator;
    }
    static const nlohmann::json_schema::json_validator validator(Json::parse(detail::read_schema));
    return validator;
}

struct SchemaError final : nlohmann::json_schema::error_handler {
    void error(const Json::json_pointer&, const Json&, const std::string&) override { invalid = true; }
    bool invalid{};
};

std::optional<double> decode_value(const RegisterPoint& mapping, std::span<const std::uint16_t> words,
    WordOrder word_order, IntegerSentinel sentinel) noexcept {
    const auto offset = static_cast<std::size_t>(mapping.word_offset);
    const bool lsw_first = word_order == WordOrder::lsw_first;
    const bool all_ones = sentinel == IntegerSentinel::all_ones;
    std::optional<double> raw;
    switch (mapping.format) {
        case RegisterFormat::float32: {
            const auto bits = (static_cast<std::uint32_t>(words[offset]) << 16U) | words[offset + 1];
            constexpr std::uint32_t float_exponent_mask = 0x7f800000U;
            if ((bits & float_exponent_mask) != float_exponent_mask) { raw = static_cast<double>(std::bit_cast<float>(bits)); }
            break;
        }
        case RegisterFormat::uint16:
            if (!all_ones || words[offset] != std::numeric_limits<std::uint16_t>::max()) { raw = words[offset]; }
            break;
        case RegisterFormat::uint32:
        case RegisterFormat::int32: {
            const auto high = words[offset + static_cast<std::size_t>(lsw_first)];
            const auto low = words[offset + static_cast<std::size_t>(!lsw_first)];
            const auto bits = (static_cast<std::uint32_t>(high) << 16U) | low;
            if (all_ones && bits == std::numeric_limits<std::uint32_t>::max()) { break; }
            raw = mapping.format == RegisterFormat::int32 ? static_cast<double>(std::bit_cast<std::int32_t>(bits)) : static_cast<double>(bits);
            break;
        }
    }
    if (!raw) { return std::nullopt; }
    const auto value = *raw * mapping.scale;
    if (!std::isfinite(value) || (mapping.range && (value < mapping.range->minimum || value > mapping.range->maximum))) {
        return std::nullopt;
    }
    return value;
}
}  // namespace

ModbusReadProfile::ModbusReadProfile(std::string id, std::uint32_t revision, std::string variant, ReadFunction function, ReadTransport transport,
    WordOrder word_order, IntegerSentinel sentinel, std::optional<DeviceCodeProbe> identity,
    std::vector<RegisterBlock> blocks, std::size_t point_count)
    : id_(std::move(id)), revision_(revision), variant_(std::move(variant)), function_(function), transport_(transport),
      word_order_(word_order), integer_sentinel_(sentinel), identity_(identity),
      blocks_(std::move(blocks)), point_count_(point_count) {}

bool ModbusReadProfile::matches_device(std::span<const std::uint16_t> words) const noexcept {
    return identity_ && words.size() == identity_->count && words[identity_->word_offset] == identity_->device_code;
}

ReadProfileLoad load_modbus_read_profile(std::string_view text) {
    if (text.size() > max_profile_bytes) { return failure(Error::input_too_large); }
    Json document;
    try { document = parse(text); }
    catch (const ParseRejection& rejected) { return failure(rejected.error); }
    catch (const Json::exception&) { return failure(Error::malformed_json); }

    if (!document.is_object() || !document.contains("schema_version") || !document.at("schema_version").is_number_integer()) {
        return failure(Error::schema);
    }
    const auto& version_field = document.at("schema_version");
    if (version_field != 1 && version_field != 2 && version_field != 3) { return failure(Error::schema); }
    const auto version = version_field.get<unsigned>();
    const bool input = version != 1;
    SchemaError schema_error;
    (void)schema_validator(version).validate(document, schema_error);
    if (schema_error.invalid || !document.at("function").is_number_integer() || !document.at("profile_revision").is_number_integer()) {
        return failure(Error::schema);
    }

    std::optional<DeviceCodeProbe> identity;
    if (version == 2) {
        const auto& source = document.at("identity");
        if (!source.at("address").is_number_integer() || !source.at("count").is_number_integer() ||
            !source.at("word_offset").is_number_integer() || !source.at("device_code").is_number_integer()) { return failure(Error::schema); }
        identity = DeviceCodeProbe{source.at("address").get<std::uint16_t>(), source.at("count").get<std::uint16_t>(),
            source.at("word_offset").get<std::uint16_t>(), source.at("device_code").get<std::uint16_t>()};
        if (static_cast<std::uint32_t>(identity->address) + identity->count > register_space || identity->word_offset >= identity->count) {
            return failure(Error::mapping);
        }
    }

    std::vector<RegisterBlock> blocks;
    std::set<domain::PointKey> keys;
    for (const auto& source : document.at("blocks")) {
        if (!source.at("address").is_number_integer() || !source.at("count").is_number_integer()) { return failure(Error::schema); }
        const auto address = source.at("address").get<std::uint16_t>();
        const auto count = source.at("count").get<std::uint16_t>();
        const auto end = static_cast<std::uint32_t>(address) + count;
        if (end > register_space) { return failure(Error::mapping); }
        for (const auto& earlier : blocks) {
            if (address < static_cast<std::uint32_t>(earlier.address) + earlier.count && earlier.address < end) {
                return failure(Error::mapping);
            }
        }
        RegisterBlock block{address, count, {}};
        block.points.reserve(source.at("points").size());
        for (const auto& point : source.at("points")) {
            if (!point.at("instance").is_number_integer() || !point.at("word_offset").is_number_integer()) {
                return failure(Error::schema);
            }
            const auto* definition = domain::find_point_definition(point.at("point").get_ref<const std::string&>());
            const auto instance = point.at("instance").get<std::uint16_t>();
            const auto offset = point.at("word_offset").get<std::uint16_t>();
            const auto scale = point.at("scale").get<double>();
            auto format = RegisterFormat::float32;
            if (input) {
                const auto& name = point.at("format");
                format = name == "uint16" ? RegisterFormat::uint16 : (name == "int32" ? RegisterFormat::int32 : RegisterFormat::uint32);
            }
            std::optional<PointRange> range;
            if (point.contains("range")) {
                const auto& source_range = point.at("range");
                range = PointRange{source_range.at("minimum").get<double>(), source_range.at("maximum").get<double>()};
                if (!std::isfinite(range->minimum) || !std::isfinite(range->maximum) || range->minimum > range->maximum) {
                    return failure(Error::mapping);
                }
            }
            const auto words = format == RegisterFormat::uint16 ? 1 : 2;
            if (!definition || (definition->max_instances == 0 ? instance != 0 : instance == 0 || instance > definition->max_instances) ||
                offset + words > count || !std::isfinite(scale) || scale == 0.0 || keys.size() >= max_profile_points ||
                !keys.insert({definition->id, instance}).second) {
                return failure(Error::mapping);
            }
            block.points.push_back({{definition->id, instance}, offset, scale, format, range});
        }
        blocks.push_back(std::move(block));
    }
    return {std::unique_ptr<const ModbusReadProfile>(new ModbusReadProfile(document.at("profile_id").get<std::string>(),
        document.at("profile_revision").get<std::uint32_t>(), input ? document.at("variant").get<std::string>() : std::string{},
        input ? ReadFunction::input_registers : ReadFunction::holding_registers, version == 3 ? ReadTransport::tcp : ReadTransport::rtu,
        document.at("word_order") == "lsw_first" ? WordOrder::lsw_first : WordOrder::msw_first,
        input && document.at("invalid") == "all_ones" ? IntegerSentinel::all_ones : IntegerSentinel::none,
        identity, std::move(blocks), keys.size())), {}};
}

ReadProfileLoad load_modbus_read_profile_file(const std::filesystem::path& path) {
    auto input = platform::read_regular_file(path, max_profile_bytes);
    if (input.error) { return failure(input.error == platform::FileInputError::too_large ? Error::input_too_large : Error::input_io); }
    return load_modbus_read_profile(input.bytes);
}

std::optional<std::size_t> ModbusReadProfile::decode_block(std::size_t block_index, BlockRead read,
    std::span<const std::uint16_t> words, domain::DeviceSnapshot::TimePoint sampled_at,
    std::span<domain::PointSample> output) const noexcept {
    if (block_index >= blocks_.size()) { return std::nullopt; }
    const auto& block = blocks_[block_index];
    if (output.size() < block.points.size()) { return std::nullopt; }
    const bool complete = read == BlockRead::received && words.size() == block.count;
    const auto missing = read == BlockRead::configuration_error ? PointQuality::configuration_error : PointQuality::communication_error;
    for (std::size_t index = 0; index < block.points.size(); ++index) {
        const auto& mapping = block.points[index];
        domain::PointReading sample{missing, {}, {}};
        if (complete) {
            const auto value = decode_value(mapping, words, word_order_, integer_sentinel_);
            sample = {value ? PointQuality::good : PointQuality::invalid_value, value, sampled_at};
        }
        output[index] = {mapping.key, sample};
    }
    return block.points.size();
}

}  // namespace sbk::edge::profiles
