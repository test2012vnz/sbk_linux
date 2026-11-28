#pragma once
#include <sbk_edge/ipc/manager_config/types.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <chrono>
#include <filesystem>
#include <memory>

namespace sbk::edge::ipc::manager_config {
enum class Role : unsigned { status_reader = 1, site_reader = 2, network_owner = 4 };
struct Peer { std::filesystem::path public_key; std::string principal; unsigned roles{}; };
struct RequestContext {
    std::string_view principal;
    Uuid transport_session;
    Uuid request_id;
    std::int64_t now_ns{}, deadline_ns{};
    bool network_read_v2{}, network_apply_v2{};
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
};
class Server final {
public:
    explicit Server(ServerOptions);
    ~Server();
    void start();
    void stop() noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
