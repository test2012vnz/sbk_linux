#include <sbk_edge/config/startup_metadata.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <algorithm>
#include <utility>

namespace sbk::edge::config {
std::optional<StartupMetadata> describe_startup(std::string_view raw, std::string_view schema, std::uint32_t version) noexcept {
    try {
        const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
        if (raw.empty() || raw.size() > startup_document_max_bytes || schema.empty() || schema.size() > 64 ||
            !alpha(schema.front()) || !std::all_of(schema.begin(), schema.end(), [&](char c) { return alpha(c) || c == '.' || c == '-' || c == '_'; }) ||
            version == 0 || version > 65535) { return {}; }
        auto hash = OpenSslProfileHasher{}.digest(raw);
        if (!hash) { return {}; }
        return StartupMetadata{std::string(schema), version, std::move(*hash)};
    } catch (...) { return {}; }
}
}
