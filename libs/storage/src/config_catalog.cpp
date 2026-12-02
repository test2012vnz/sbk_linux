#include <sbk_edge/storage/config_catalog.hpp>
#include <algorithm>
#include <set>

namespace sbk::edge::storage {
namespace {
bool hex(std::string_view s, std::size_t size) {
    return s.size() == size && s.find_first_not_of('0') != s.npos && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
bool binding(std::string_view s) {
    auto base = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !s.empty() && s.size() <= 64 && base(s.front()) && std::all_of(s.begin(), s.end(), [&](char c) { return base(c) || c == '-' || c == '_'; });
}
bool schema(std::string_view s) {
    return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    });
}
}
std::optional<ConfigCatalogMetadata> describe_config_snapshot(const FileConfigSnapshot& source, unsigned store_format) {
    const auto& version = source.version;
    if (!hex(version.store_id, 32) || !hex(version.config_epoch, 32) || !hex(version.generation_id, 32) || !binding(version.binding_id) ||
        !version.revision || !hex(source.hardware_profile_digest, 64) || !hex(source.content_digest, 64) ||
        source.metadata_format < 1 || source.metadata_format > 2 || store_format < source.metadata_format || store_format > 3 ||
        source.files.empty() || source.files.size() > file_config_document_names.size()) { return {}; }
    std::set<std::string_view> names;
    for (const auto& file : source.files) {
        if (std::find(file_config_document_names.begin(), file_config_document_names.end(), file.name) == file_config_document_names.end() ||
            !names.insert(file.name).second || !schema(file.schema_id) || !schema(file.schema_version)) { return {}; }
    }
    ConfigCatalogMetadata result{version, source.hardware_profile_digest, source.content_digest, source.metadata_format, store_format, {}};
    result.documents.reserve(source.files.size());
    for (const auto& file : source.files) { result.documents.push_back({file.name, file.schema_id, file.schema_version}); }
    std::sort(result.documents.begin(), result.documents.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return result;
}
}
