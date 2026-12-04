#pragma once
#include <sbk_edge/update/config_branch_publication.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::update::detail {
inline constexpr std::size_t metadata_job_limit=4,metadata_job_max_bytes=64U*1024U;
inline constexpr std::uint64_t metadata_job_record_capacity=16U*1024U;
struct MetadataJob {
    std::string id,context_before_sha256,selection_before_sha256,context_after,selection_after;
    RootConfigPublicationRequest request;
    platform::RecordReservationInventory context,selection;
};
[[nodiscard]] std::string metadata_sha256(std::string_view);
[[nodiscard]] std::optional<std::string> encode_metadata_job(const MetadataJob&);
[[nodiscard]] std::optional<MetadataJob> decode_metadata_job(std::string_view);
} // namespace sbk::edge::update::detail
