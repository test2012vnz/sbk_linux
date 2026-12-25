#include <sbk_edge/manager/config_backup_transport.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace sbk::edge::manager::backup_ipc {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
constexpr std::uint32_t metadata_limit = 1024;
static_assert(config_backup_max_bytes <= UINT32_MAX);

class Socket final {
public:
    explicit Socket(int value) : fd(value) {}
    ~Socket() { if (fd >= 0) { ::close(fd); } }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    const int fd;
};

bool wait_socket(int fd, short events, Clock::time_point deadline) {
    for (;;) {
        const auto now = Clock::now();
        if (now >= deadline) { return false; }
        const auto left = std::min(std::chrono::ceil<std::chrono::milliseconds>(deadline - now), 1000ms);
        pollfd entry{fd, events, 0};
        const auto result = ::poll(&entry, 1, static_cast<int>(left.count()));
        if (result > 0) { return (entry.revents & events) != 0; }
        if (result < 0 && errno != EINTR) { return false; }
    }
}

bool write_all(int fd, std::string_view bytes, Clock::time_point deadline) {
    while (!bytes.empty() && wait_socket(fd, POLLOUT, deadline)) {
        const auto n = ::send(fd, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) { bytes.remove_prefix(static_cast<std::size_t>(n)); }
        else if (n == 0 || (errno != EINTR && errno != EAGAIN)) { return false; }
    }
    return bytes.empty();
}

bool read_all(int fd, std::span<char> bytes, Clock::time_point deadline) {
    while (!bytes.empty() && wait_socket(fd, POLLIN, deadline)) {
        const auto n = ::recv(fd, bytes.data(), bytes.size(), MSG_DONTWAIT);
        if (n > 0) { bytes = bytes.subspan(static_cast<std::size_t>(n)); }
        else if (n == 0 || (errno != EINTR && errno != EAGAIN)) { return false; }
    }
    return bytes.empty();
}

bool send_frame(int fd, const std::string& meta, std::string_view body, Clock::time_point deadline) {
    if (meta.empty() || meta.size() > metadata_limit || body.size() > config_backup_max_bytes) { return false; }
    const auto header = std::array{htonl(static_cast<std::uint32_t>(meta.size())), htonl(static_cast<std::uint32_t>(body.size()))};
    return write_all(fd, {reinterpret_cast<const char*>(header.data()), sizeof(header)}, deadline) &&
        write_all(fd, meta, deadline) && write_all(fd, body, deadline);
}

struct Frame { Json meta; std::string body; };

std::optional<Frame> receive_frame(int fd, Clock::time_point deadline) {
    std::array<std::uint32_t, 2> header{};
    if (!read_all(fd, {reinterpret_cast<char*>(header.data()), sizeof(header)}, deadline)) { return {}; }
    const auto meta_len = ntohl(header[0]);
    const auto body_len = ntohl(header[1]);
    if (meta_len == 0 || meta_len > metadata_limit || body_len > config_backup_max_bytes) { return {}; }
    std::string meta(meta_len, '\0');
    std::string body(body_len, '\0');
    if (!read_all(fd, meta, deadline) || !read_all(fd, body, deadline)) { return {}; }
    auto parsed = Json::parse(meta, nullptr, false);
    if (!parsed.is_object()) { return {}; }
    return Frame{std::move(parsed), std::move(body)};
}
}  // namespace

bool valid_endpoint(const Endpoint& endpoint) noexcept {
    return endpoint.peer != static_cast<uid_t>(-1) && endpoint.socket.starts_with('/') &&
        endpoint.socket.size() < sizeof(sockaddr_un::sun_path) && endpoint.socket.find('\0') == std::string::npos;
}

bool peer_is(int fd, uid_t uid) noexcept {
    ucred peer{};
    socklen_t length = sizeof(peer);
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0 && length == sizeof(peer) && peer.uid == uid;
}

std::optional<Request> receive_request(int fd, Clock::time_point deadline) {
    auto frame = receive_frame(fd, deadline);
    if (!frame || frame->meta.size() != 5) { return {}; }
    const auto& meta = frame->meta;
    const auto code = meta.at("action").get<unsigned>();
    const auto ms = meta.at("expires_ms").get<std::int64_t>();
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch());
    if (code > static_cast<unsigned>(Action::revoke) || ms <= now.count() || ms - now.count() > 900000) { return {}; }
    return Request{static_cast<Action>(code), meta.at("session").get<std::string>(), meta.at("account").get<std::string>(),
        Clock::time_point{std::chrono::milliseconds{ms}}, meta.at("id").get<std::string>(), std::move(frame->body)};
}

bool send_reply(int fd, const Reply& reply, Clock::time_point deadline) {
    return send_frame(fd, Json{{"status", reply.status}}.dump(), reply.body, deadline);
}

std::optional<Reply> call(const Endpoint& endpoint, const Request& request, Clock::time_point deadline) {
    if (!valid_endpoint(endpoint)) { return {}; }
    Socket socket{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
    if (socket.fd < 0) { return {}; }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, endpoint.socket.c_str(), endpoint.socket.size() + 1);
    if (::connect(socket.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        if (errno != EINPROGRESS || !wait_socket(socket.fd, POLLOUT, deadline)) { return {}; }
        int error{};
        socklen_t length = sizeof(error);
        if (::getsockopt(socket.fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error) { return {}; }
    }
    if (!peer_is(socket.fd, endpoint.peer)) { return {}; }
    const auto expires = std::chrono::duration_cast<std::chrono::milliseconds>(request.expires.time_since_epoch()).count();
    const Json meta{{"action", static_cast<unsigned>(request.action)}, {"session", request.session}, {"account", request.account},
        {"expires_ms", expires}, {"id", request.id}};
    if (!send_frame(socket.fd, meta.dump(), request.body, deadline)) { return {}; }
    auto reply = receive_frame(socket.fd, deadline);
    if (!reply || reply->meta.size() != 1 || !reply->meta.contains("status")) { return {}; }
    const auto status = reply->meta.at("status").get<int>();
    if (status < 200 || status > 599) { return {}; }
    return Reply{status, std::move(reply->body)};
}

}  // namespace sbk::edge::manager::backup_ipc
