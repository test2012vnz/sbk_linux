#pragma once
#include <sbk_edge/config/site_config.hpp>
#include <sbk_edge/ipc/manager_config/credential_bundle.hpp>
#include <sbk_edge/ipc/types.hpp>
#include <sbk_edge/time/time_service.hpp>
#include <memory>
#include <string>

namespace sbk::edge::ipc::manager_config {
inline constexpr std::string_view marker = "sbk.manager.config.v1";
inline constexpr std::uint32_t request_cap = 4096;
inline constexpr std::uint32_t branch_request_cap = 20U * 1024U;
inline constexpr std::uint32_t branch_plan_cap = 16U * 1024U;
inline constexpr std::uint32_t branch_reply_cap = 4096;
inline constexpr std::string_view config_branches_v1 = "manager.config.branches.v1";
inline constexpr std::string_view source_maintenance_v1 = "manager.config.source-maintenance.v1";
inline constexpr std::uint32_t legacy_reply_cap = 128U * 1024U;
inline constexpr std::uint32_t credential_reply_cap = 160U * 1024U;
inline constexpr std::uint32_t reply_cap = credential_reply_cap;
inline constexpr std::string_view credential_delivery_v1 = "manager.credentials.delivery.v1";
inline constexpr std::string_view polling_v1 = "manager.polling.v1";
inline constexpr std::string_view time_read_v1 = "manager.time.read.v1";
inline constexpr std::string_view config_catalog_read_v1 = "manager.config.catalog.read.v1";
inline constexpr std::string_view time_policy_catalog_v1 = "manager.config.time-catalog.v1";
inline constexpr std::string_view storage_inventory_v1 = "manager.config.storage-inventory.v1";
inline constexpr std::uint32_t config_catalog_message_cap = 4096;
inline constexpr std::string_view archive_catalog_v1 = "manager.archive.catalog.v1";
inline constexpr std::uint32_t archive_catalog_message_cap = 2048;
inline constexpr std::array<std::string_view, 4> features{
    "manager.status.v1", "manager.desired.site.v1", "manager.desired.network.v1", "manager.apply.network.v1"};
inline constexpr std::string_view desired_network_v2 = "manager.desired.network.v2";
inline constexpr std::string_view apply_network_v2 = "manager.apply.network.v2";
struct Limits {
    std::uint32_t request{request_cap}, reply{legacy_reply_cap};
    bool operator==(const Limits&) const = default;
};
struct HelloRequest {
    std::uint32_t min_minor{}, max_minor{};
    std::vector<std::string> supported, required;
    Limits limits;
    // Separate offer keeps legacy Limits readable by pre-branch servers.
    std::optional<std::uint32_t> branch_request_bytes{};
};
struct HelloReply {
    std::vector<std::string> features;
    Limits limits;
    std::string build_id;
    std::optional<Uuid> owner;
};
struct Version {
    Uuid store{};
    std::string binding;
    Uuid epoch{};
    std::uint64_t revision{};
    Uuid generation{};
    bool operator==(const Version&) const = default;
};
enum class Readiness { uninitialized = 1, ready, upgrade_required, unsupported, profile_mismatch,
                       reconcile_required, recovery_required, maintenance };
enum class Lifecycle { created = 1, starting, running, stopping, stopped, failed };
enum class ApplyPhase { unknown = 1, pending, applying, applied, failed, unavailable };
enum class ResetPhase { idle = 1, quiescing, pending, completed, blocked };
struct OwnerStatus {
    Uuid instance{};
    std::uint64_t revision{};
    Lifecycle lifecycle{};
    Readiness readiness{};
    std::optional<Version> current;
    ApplyPhase apply{};
    ResetPhase reset{};
};
enum class ProjectionKind { site = 1, network };
enum class EthernetRole { wan = 1, lan, disabled };
struct Site {
    std::optional<std::string> site_id;
    std::string display_name;
    std::optional<std::string> description;
};
struct StaticIpv4 {
    std::string address;
    std::uint32_t prefix{};
    std::optional<std::string> gateway;
    std::optional<std::vector<std::string>> dns;
};
struct Dhcp {};
struct Ethernet {
    std::string port_id;
    EthernetRole role{};
    std::variant<std::monostate, Dhcp, StaticIpv4> ipv4;
};
struct Network { std::vector<Ethernet> ports; };
struct NetworkV2 { Network ethernet; config::NetworkPolicyV2 policy; };
struct Projection {
    ProfileHash hardware{}, digest{};
    std::variant<Site, Network, NetworkV2> payload;
};
struct GetOwnerStatus {};
struct GetDesired { ProjectionKind kind{}; std::optional<Version> expected; };
struct Desired { OwnerStatus owner; Projection projection; };
struct OpenParticipant {};
struct ParticipantSession {
    Uuid owner{}, epoch{};
    bool operator==(const ParticipantSession&) const = default;
};
struct GetApply { ParticipantSession session; };
struct DeliveryKey {
    ParticipantSession session;
    Uuid apply{};
    Version version;
    ProfileHash digest{};
    std::int64_t deadline_ns{};
    bool operator==(const DeliveryKey&) const = default;
};
struct Delivery { DeliveryKey key; Projection projection; };
struct ApplyDelivery { OwnerStatus owner; std::optional<Delivery> delivery; };
enum class Outcome { accepted = 1, applied, failed };
struct SubmitReceipt {
    DeliveryKey key;
    std::uint64_t sequence{};
    Outcome outcome{};
    bool operator==(const SubmitReceipt&) const = default;
};
struct ReceiptAck { SubmitReceipt receipt; };
struct CloseParticipant { ParticipantSession session; };
struct CloseAck { ParticipantSession session; };
enum class UnavailableReason { owner_bootstrapping = 1, owner_not_ready };
struct Unavailable { UnavailableReason reason{}; std::optional<OwnerStatus> owner; };
struct CredentialBundleRequest {
    std::uint64_t generation{};
    std::string credential_ref, trust_ref;
    bool operator==(const CredentialBundleRequest&) const = default;
};
struct CredentialBundleReply {
    std::uint64_t generation{};
    std::string credential_ref, trust_ref;
    CredentialBundleDescriptor descriptor;
    bool operator==(const CredentialBundleReply&) const = default;
};
struct CredentialBundleAckRequest {
    Uuid delivery_id{};
    std::uint64_t generation{};
    bool operator==(const CredentialBundleAckRequest&) const = default;
};
struct CredentialBundleAckReply {
    Uuid delivery_id{};
    std::uint64_t generation{};
    bool operator==(const CredentialBundleAckReply&) const = default;
};
struct CredentialBundleDelivery {
    Uuid delivery_id{};
    std::uint64_t generation{};
    std::string credential_ref, trust_ref;
    CredentialBundleDescriptor descriptor;
    std::unique_ptr<CredentialBundleLease> bundle;
    CredentialBundleDelivery() = default;
    CredentialBundleDelivery(const CredentialBundleDelivery&) = delete;
    CredentialBundleDelivery& operator=(const CredentialBundleDelivery&) = delete;
    CredentialBundleDelivery(CredentialBundleDelivery&&) noexcept = default;
    CredentialBundleDelivery& operator=(CredentialBundleDelivery&&) noexcept = default;
};
struct GetPollingConfig { Uuid runtime{}; bool confirmed{}; };
struct PollingConfig {
    DeliveryKey key;
    ProfileHash hardware{};
    std::string document;
    ApplyPhase phase{ApplyPhase::pending};
    bool confirmed{};
};
struct SubmitPollingReceipt { SubmitReceipt receipt; };
struct PollingReceiptAck { SubmitReceipt receipt; };
struct GetTimeStatus {};
struct TimeStatus { time::Snapshot snapshot; };
enum class CatalogOwner { primary = 1, polling, time_policy };
struct GetConfigCatalog { CatalogOwner owner{}; std::optional<Version> expected; bool storage_inventory{}; };
struct ConfigStorageRange {
    std::uint32_t minimum{}, maximum{};
    bool operator==(const ConfigStorageRange&) const = default;
};
struct ConfigStorageFormat {
    std::string id;
    std::optional<ConfigStorageRange> observed;
    bool operator==(const ConfigStorageFormat&) const = default;
};
struct ConfigStorageInventory {
    ProfileHash digest{};
    std::uint32_t binding_count{}, generation_count{};
    std::int64_t began_ns{}, valid_until_ns{};
    std::vector<ConfigStorageFormat> formats;
    bool operator==(const ConfigStorageInventory&) const = default;
};
struct CatalogDocumentSchema {
    std::string name, schema_id, schema_version;
    bool operator==(const CatalogDocumentSchema&) const = default;
};
// Original producer progress, never a socket-thread refresh or install grant.
struct ConfigCatalog {
    CatalogOwner owner{};
    Uuid producer{};
    std::uint64_t sequence{};
    std::int64_t sampled_ns{};
    Version current;
    ProfileHash hardware{}, content{};
    std::uint32_t generation_metadata_format{}, store_metadata_format{};
    std::vector<CatalogDocumentSchema> documents;
    std::optional<ConfigStorageInventory> inventory{};
    bool operator==(const ConfigCatalog&) const = default;
};
enum class ArchiveOrigin { created = 1, adopted };
struct ArchiveLineageMetadata {
    std::uint32_t format{};
    Uuid branch{};
    ArchiveOrigin origin{};
    std::optional<Uuid> operation;
    bool operator==(const ArchiveLineageMetadata&) const = default;
};
struct ArchiveCatalogData {
    Uuid producer{};
    std::uint64_t sequence{};
    std::int64_t sampled_ns{}, valid_until_ns{};
    ProfileHash hardware{};
    Uuid station{};
    std::uint32_t common_address{}, data_schema{};
    std::optional<ArchiveLineageMetadata> lineage; // Explicit legacy when absent.
    bool operator==(const ArchiveCatalogData&) const = default;
};
struct GetArchiveCatalog {
    std::optional<Uuid> expected_producer, expected_branch;
    bool operator==(const GetArchiveCatalog&) const = default;
};
struct ArchiveCatalogQuery {
    std::variant<ArchiveCatalogData, GetArchiveCatalog> action;
    bool operator==(const ArchiveCatalogQuery&) const = default;
};
struct ArchiveCatalogAck {
    Uuid producer{};
    std::uint64_t sequence{};
    bool operator==(const ArchiveCatalogAck&) const = default;
};
struct ArchiveCatalogReply {
    std::variant<ArchiveCatalogAck, ArchiveCatalogData> result;
    bool operator==(const ArchiveCatalogReply&) const = default;
};
enum class Reason { none, receipt_stale, receipt_conflict };
enum class BranchAction { prepare = 1, recover, query, hold_source, release_source, query_maintenance };
[[nodiscard]] constexpr bool source_maintenance_action(BranchAction a) noexcept {
    return a==BranchAction::hold_source||a==BranchAction::release_source||a==BranchAction::query_maintenance;
}
// Canonical plan is bounded opaque data here; the Manager must validate the
// storage plan codec, digest and operation binding before admitting work.
struct BranchRequest {
    BranchAction action{};
    Uuid operation{};
    std::optional<Uuid> trace;
    std::optional<std::string> plan;
    std::optional<ProfileHash> plan_sha256;
    std::uint64_t registry_revision{};
    std::optional<Version> active_expected{};
    bool operator==(const BranchRequest&) const = default;
};
struct BranchStorageLimits {
    std::uint64_t document_bytes{}, generation_bytes{}, manifest_bytes{}, record_bytes{}, journal_bytes{};
    std::uint64_t retained_generations{}, operation_records{}, quota_bytes{}, free_space_floor_bytes{};
    bool operator==(const BranchStorageLimits&) const = default;
};
struct BranchPrepared {
    ProfileHash inventory{};
    std::uint64_t reserved_bytes{};
    BranchStorageLimits limits;
    std::vector<Version> versions;
    bool recovered{};
    bool operator==(const BranchPrepared&) const = default;
};
struct BranchRecord {
    Uuid job{}, trace{}, source_branch{}, target_branch{}, reset_epoch{};
    std::uint64_t reset_generation{};
    bool eligible{}, verified{};
    std::optional<BranchPrepared> prepared;
    bool operator==(const BranchRecord&) const = default;
};
enum class BranchDisposition { admitted = 1, observed, indeterminate, unknown };
enum class BranchChangeSource { local_cli = 1, web, cloud, provisioner, service };
struct BranchMaintenanceRelease {
    Uuid operation{},trace{};
    bool operator==(const BranchMaintenanceRelease&) const = default;
};
struct BranchMaintenance {
    Uuid operation{},job{},source_branch{},actor{},trace{},reset_epoch{},active_branch{};
    Version expected,active;
    BranchChangeSource source{};
    std::uint64_t reset_generation{};
    bool source_verified{};
    std::optional<BranchMaintenanceRelease> release{};
    bool operator==(const BranchMaintenance&) const = default;
};
// Admitted is volatile enqueue only. Record/receipt is never install authority.
struct BranchReply {
    BranchAction action{};
    Uuid operation{}, producer{};
    std::int64_t sampled_ns{};
    BranchDisposition disposition{};
    std::optional<ProfileHash> plan_sha256;
    std::optional<BranchRecord> record;
    std::uint64_t registry_revision{};
    std::optional<BranchMaintenance> maintenance{};
    bool operator==(const BranchReply&) const = default;
};
struct Error { ErrorCode code; Reason reason{Reason::none}; };
using Payload = std::variant<HelloRequest, HelloReply, GetOwnerStatus, OwnerStatus, GetDesired, Desired,
    OpenParticipant, ParticipantSession, GetApply, ApplyDelivery, SubmitReceipt, ReceiptAck,
    CloseParticipant, CloseAck, Unavailable, Error, CredentialBundleReply,
    CredentialBundleRequest, CredentialBundleAckRequest, CredentialBundleAckReply,
    GetPollingConfig, PollingConfig, SubmitPollingReceipt, PollingReceiptAck, GetTimeStatus, TimeStatus,
    GetConfigCatalog, ConfigCatalog, ArchiveCatalogQuery, ArchiveCatalogReply, BranchRequest, BranchReply>;
struct Message { Header header; Payload payload; };
struct CredentialBundleCall {
    std::optional<CredentialBundleDelivery> delivery;
    std::optional<Message> response;
    std::optional<Error> response_error;
    std::optional<CodecError> codec_error;
    [[nodiscard]] bool successful() const noexcept { return delivery.has_value() && !response_error && !codec_error; }
};
}
