#pragma once
#include <sbk_edge/ipc/manager_config/types.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <sbk_edge/ipc/resource_profile.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <chrono>
#include <filesystem>
#include <memory>

namespace sbk::edge::ipc::manager_config {
enum class Role : unsigned { status_reader = 1, site_reader = 2, network_owner = 4, credential_consumer = 8, runtime_owner = 16, time_reader = 32, catalog_reader = 64, archive_publisher = 128, branch_operator = 256, source_maintenance_operator = 512, alarm_reader = 1024, alarm_acknowledger = 2048, network_reader = 4096, wan_writer = 8192 };
struct Peer { std::filesystem::path public_key; std::string principal; unsigned roles{}; };
struct RequestContext {
    std::string_view principal;
    Uuid transport_session;
    Uuid request_id;
    std::int64_t now_ns{}, deadline_ns{};
    bool network_read_v2{}, network_apply_v2{};
};
struct CredentialBundleMaterial {
    std::uint64_t generation{};
    std::string credential_ref, trust_ref;
    std::span<const std::byte> bytes;
    // Keeps bytes alive through ZeroMQ message creation. The source must wipe
    // secret backing when this final owner is released.
    std::shared_ptr<const void> pin;
};
class CredentialBundleSource {
public:
    virtual ~CredentialBundleSource() = default;
    // Runs on the server socket-owner thread. Return material only for the
    // exact generation and references in the request.
    [[nodiscard]] virtual std::optional<CredentialBundleMaterial> read(
        const RequestContext&, const CredentialBundleRequest&) = 0;
};
// Called by the socket owner thread. Return nullopt while an admitted local operation is pending.
class Handler {
public:
    virtual ~Handler() = default;
    virtual std::optional<Payload> handle(const RequestContext&, const Payload&) = 0;
    virtual void tick(std::int64_t) = 0;
    virtual void closed() noexcept = 0;
};
struct ServerOptions {
    std::filesystem::path directory, secret_key;
    std::vector<Peer> peers;
    std::shared_ptr<Handler> handler;
    std::shared_ptr<const platform::linux::HostClockSource> clock;
    std::string build_id{"development"};
    std::shared_ptr<CredentialBundleSource> credential_source{};
    ResourceProfile resource_profile{ResourceProfile::standard};
    bool enable_polling{};
    bool enable_time{};
    bool enable_config_catalog{};
    bool enable_archive_catalog{};
    bool enable_time_policy_catalog{};
    bool enable_storage_inventory{};
    bool enable_config_branches{};
    bool enable_source_maintenance{};
    bool require_polling_v2{};
    bool enable_mx05_alarms{};
    bool enable_network_observation{};
    bool enable_wan_operation{};
    bool enable_network_policy_proof{};
};
class Server final {
public:
    explicit Server(ServerOptions);
    ~Server();
    void start();
    void stop() noexcept;
    [[nodiscard]] ClockFailure clock_failure() const noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
