#pragma once

#include <sbk_edge/manager/config_backup_restore.hpp>

#include <sys/types.h>

namespace sbk::edge::manager::backup_ipc {

using Clock = std::chrono::steady_clock;

struct Endpoint {
    std::string socket;
    uid_t peer{};
};

enum class Action { export_backup, preview, restore, status, revoke };

struct Request {
    Action action{};
    std::string session;
    std::string account;
    Clock::time_point expires;
    std::string id;
    std::string body;
};

struct Reply {
    int status{};
    std::string body;
};

[[nodiscard]] bool valid_endpoint(const Endpoint& endpoint) noexcept;
[[nodiscard]] bool peer_is(int fd, uid_t uid) noexcept;
[[nodiscard]] std::optional<Request> receive_request(int fd, Clock::time_point deadline);
[[nodiscard]] bool send_reply(int fd, const Reply& reply, Clock::time_point deadline);
[[nodiscard]] std::optional<Reply> call(const Endpoint& endpoint, const Request& request, Clock::time_point deadline);

}  // namespace sbk::edge::manager::backup_ipc
