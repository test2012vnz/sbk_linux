#pragma once
#include <sbk_edge/config/site_config.hpp>
#include <sbk_edge/ipc/types.hpp>

namespace sbk::edge::ipc::manager_config {
inline constexpr std::string_view marker = "sbk.manager.config.v1";
inline constexpr std::uint32_t request_cap = 4096;
inline constexpr std::uint32_t reply_cap = 131072;
inline constexpr std::array<std::string_view, 4> features{
    "manager.status.v1", "manager.desired.site.v1", "manager.desired.network.v1", "manager.apply.network.v1"};
inline constexpr std::string_view desired_network_v2 = "manager.desired.network.v2";
inline constexpr std::string_view apply_network_v2 = "manager.apply.network.v2";
struct Limits {
    std::uint32_t request{request_cap}, reply{reply_cap};
    bool operator==(const Limits&) const = default;
};
struct HelloRequest {
    std::uint32_t min_minor{}, max_minor{};
    std::vector<std::string> supported, required;
    Limits limits;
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
enum class Reason { none, receipt_stale, receipt_conflict };
struct Error { ErrorCode code; Reason reason{Reason::none}; };
using Payload = std::variant<HelloRequest, HelloReply, GetOwnerStatus, OwnerStatus, GetDesired, Desired,
    OpenParticipant, ParticipantSession, GetApply, ApplyDelivery, SubmitReceipt, ReceiptAck,
    CloseParticipant, CloseAck, Unavailable, Error>;
struct Message { Header header; Payload payload; };
}
