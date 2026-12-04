#include <sbk_edge/storage/storage_inventory.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <set>
#include <string_view>

namespace sbk::edge::storage {
namespace {
constexpr std::array<std::string_view, 6> controls{"sbk.config.binding", "sbk.config.generation", "sbk.config.operations",
    "sbk.config.reset", "sbk.config.reset-protocol", "sbk.config.store"};
bool hex(std::string_view value, std::size_t size) {
    return value.size() == size && value.find_first_not_of('0') != value.npos && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
bool token(std::string_view value) {
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !value.empty() && value.size() <= 64 && alpha(value.front()) && std::all_of(value.begin(), value.end(), [&](char c) {
        return alpha(c) || c == '.' || c == '-' || c == '_';
    });
}
std::optional<unsigned> number(std::string_view value) {
    if (value.empty() || value.size() > 5 || value.front() == '0') { return {}; }
    unsigned result{}; const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !result || result > 65535) { return {}; }
    return result;
}
}
std::optional<ConfigInventorySummary> summarize_config_inventory(const ConfigStorageInventory& source) {
    if (!hex(source.inventory_sha256, 64) || source.bindings.empty() || source.bindings.size() > 8 ||
        source.generations.empty() || source.generations.size() > file_config_max_generations || source.sampled_at < source.began_at ||
        source.valid_until <= source.sampled_at || source.valid_until - source.began_at > config_inventory_max_window ||
        source.control.schema_id != "sbk.config.store" || source.control.format_version < 1 || source.control.format_version > 3 ||
        source.operations.schema_id != "sbk.config.operations" || source.operations.format_version < 1 || source.operations.format_version > 2 ||
        !hex(source.control.raw_sha256, 64) || !hex(source.operations.raw_sha256, 64) ||
        (source.control.format_version == 3) != source.reset_protocol.has_value() || source.reset.has_value() != source.reset_protocol.has_value()) { return {}; }
    std::map<std::string, std::optional<ConfigFormatRange>> formats;
    for (auto id : controls) { formats.emplace(id, std::nullopt); }
    const auto add = [&](std::string_view id, unsigned value) {
        auto& range = formats[std::string(id)];
        if (range) { range->minimum = std::min(range->minimum, value); range->maximum = std::max(range->maximum, value); }
        else { range = ConfigFormatRange{value, value}; }
    };
    add(source.control.schema_id, source.control.format_version); add(source.operations.schema_id, source.operations.format_version);
    if (source.reset) {
        if (source.reset->schema_id != "sbk.config.reset" || source.reset->format_version != 1 || !hex(source.reset->raw_sha256, 64) || source.reset_protocol != 1U) { return {}; }
        add(source.reset->schema_id, source.reset->format_version); add("sbk.config.reset-protocol", *source.reset_protocol);
    }
    std::set<std::string_view> bindings, generations;
    bool active_binding = false, active_generation = false;
    for (const auto& binding : source.bindings) {
        if (!token(binding.binding_id) || !bindings.insert(binding.binding_id).second || !hex(binding.raw_sha256, 64) || binding.metadata_format != 1) { return {}; }
        if (binding.binding_id == source.active.binding_id) { if (binding.active != source.active) { return {}; } active_binding = true; }
        add("sbk.config.binding", binding.metadata_format);
    }
    for (const auto& generation : source.generations) {
        if (!hex(generation.generation_id, 32) || !generations.insert(generation.generation_id).second || !generation.revision ||
            generation.metadata_format < 1 || generation.metadata_format > 2 || !hex(generation.manifest_sha256, 64) ||
            !hex(generation.hardware_profile_digest, 64) || !hex(generation.content_digest, 64) || generation.documents.empty() || generation.documents.size() > 8) { return {}; }
        if (generation.generation_id == source.active.generation_id) {
            if (generation.revision != source.active.revision) { return {}; } active_generation = true;
        }
        add("sbk.config.generation", generation.metadata_format);
        std::set<std::string_view> documents;
        for (const auto& document : generation.documents) {
            const auto version = number(document.schema_version);
            if (!token(document.schema_id) || !version || !documents.insert(document.name).second ||
                std::find(file_config_document_names.begin(), file_config_document_names.end(), document.name) == file_config_document_names.end() ||
                std::find(controls.begin(), controls.end(), document.schema_id) != controls.end()) { return {}; }
            add(document.schema_id, *version);
            if (formats.size() > 16) { return {}; }
        }
    }
    if (!active_binding || !active_generation) { return {}; }
    ConfigInventorySummary result{source.inventory_sha256, static_cast<unsigned>(source.bindings.size()), static_cast<unsigned>(source.generations.size()),
        source.began_at, source.sampled_at, source.valid_until, {}};
    for (auto& [id, observed] : formats) { result.formats.push_back({id, observed}); }
    return result;
}
}  // namespace sbk::edge::storage
