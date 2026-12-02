#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::config {
inline constexpr std::size_t startup_document_max_bytes = 16U * 1024U;
struct StartupMetadata {
    std::string schema_id;
    std::uint32_t schema_version{};
    std::string sha256;
    bool operator==(const StartupMetadata&) const = default;
};
// Caller has parsed/validated exactly these bytes. Hashing does not establish
// schema/business validity, persisted-file freshness, identity or install proof.
[[nodiscard]] std::optional<StartupMetadata> describe_startup(std::string_view raw,
    std::string_view schema_id, std::uint32_t schema_version) noexcept;
}
