#pragma once
#include <sbk_edge/storage/config_reset.hpp>
#include <stdexcept>

namespace sbk::edge::storage::reset_detail {
struct CodecError : std::runtime_error {
    explicit CodecError(bool future = false) : std::runtime_error("invalid reset metadata"), unsupported(future) {}
    bool unsupported;
};
[[nodiscard]] std::string encode(const ConfigResetState& state);
[[nodiscard]] ConfigResetState decode(std::string_view bytes);
[[nodiscard]] std::string fingerprint(std::string_view operation, const ChangeContext&, const ConfigVersion&);
[[nodiscard]] std::string binding_digest(const std::vector<std::string>&);
[[nodiscard]] bool valid_name(std::string_view name, bool binding = false) noexcept;
[[nodiscard]] bool valid_id(std::string_view) noexcept;
[[nodiscard]] bool valid_digest(std::string_view) noexcept;
}  // namespace sbk::edge::storage::reset_detail
