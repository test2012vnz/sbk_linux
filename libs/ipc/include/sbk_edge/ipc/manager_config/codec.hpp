#pragma once
#include <sbk_edge/ipc/manager_config/types.hpp>
#include <span>
#include <string_view>

namespace sbk::edge::ipc::manager_config {
[[nodiscard]] Result<Message> decode(std::string_view, MessageKind, Limits = {}) noexcept;
[[nodiscard]] Result<std::size_t> encoded_size(const Message&, MessageKind, Limits = {}) noexcept;
[[nodiscard]] Result<std::size_t> encode_into(const Message&, MessageKind, std::span<char>, Limits = {}) noexcept;
[[nodiscard]] Result<ProfileHash> projection_digest(const Projection&) noexcept;
[[nodiscard]] Result<ProfileHash> wan_etag(const Version&, const ProfileHash&) noexcept;
[[nodiscard]] Result<ProfileHash> polling_document_digest(std::string_view) noexcept;
[[nodiscard]] ProjectionKind kind(const Projection&) noexcept;
[[nodiscard]] const Network* ethernet(const Projection&) noexcept;
[[nodiscard]] std::string_view required_reply_feature(const Payload&) noexcept;
// Only removes data. An unavailable local boot clock cannot extend a DHCP lease.
void expire_network_leases(NetworkObservation&) noexcept;
[[nodiscard]] bool matches_inventory(const Projection&, const ProfileHash&, std::span<const std::string>) noexcept;
[[nodiscard]] std::optional<HelloReply> negotiate(const HelloRequest&, std::string_view build,
    std::optional<Uuid> owner = {}, bool credential_consumer = false, bool polling = false, bool time_read = false,
    bool config_catalog_read = false, bool archive_catalog = false, bool time_policy_catalog = false, bool storage_inventory = false,
    bool config_branches = false, bool source_maintenance = false, bool polling_lab_v2 = false,
    bool mx05_alarms = false, bool network_observation = false, bool wan_operation = false,
    bool network_policy_proof = false);
[[nodiscard]] bool correlates(const Message& request, const Message& reply) noexcept;
[[nodiscard]] bool valid_archive_catalog(const ArchiveCatalogData&, std::int64_t observed_ns) noexcept;
}
