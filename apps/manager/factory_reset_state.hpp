#pragma once
#include <sbk_edge/manager/factory_reset.hpp>

namespace sbk::edge::manager::detail {
[[nodiscard]] bool valid_reset_catalog(const ResetCatalog&);
[[nodiscard]] std::string reset_catalog_digest(const ResetCatalog&);
[[nodiscard]] bool valid_reset_receipt(const ResetStepRequest&, const ResetStepReceipt&, std::uint64_t previous) noexcept;
struct ResetLivePeer {
    OwnerId session{};
    std::uint64_t sequence{};
    bool quiesced{};
    bool verified{};
};
}  // namespace sbk::edge::manager::detail
