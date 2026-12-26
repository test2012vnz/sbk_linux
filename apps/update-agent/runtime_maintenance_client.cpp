#include <sbk_edge/update/runtime_maintenance_client.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace sbk::edge::update {
namespace {
using Json = nlohmann::json;
constexpr std::size_t maximum_packet = 512;

bool lower_hex(std::string_view value) {
    return value.size() == 32 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
bool valid_token(std::string_view value) { return lower_hex(value) && value != std::string(32, '0'); }

std::string read_boot_id() {
    std::ifstream file("/proc/sys/kernel/random/boot_id");
    std::string value;
    if (!std::getline(file, value) || value.size() != 36) { return {}; }
    std::erase(value, '-');
    return value;
}

MaintenanceHandshakeOutcome fail(MaintenanceDecision decision, const char* detail) {
    return {decision, false, detail};
}
MaintenanceHandshakeOutcome unsafe(const char* detail) { return fail(MaintenanceDecision::deferred_unsafe_state, detail); }
MaintenanceHandshakeOutcome timed_out(const char* detail) { return fail(MaintenanceDecision::timed_out, detail); }

[[noreturn]] void reject(const char* why) { throw std::invalid_argument(why); }

void validate_channel(int fd, const SeqpacketMaintenanceOptions& options) {
    if (fd < 0) { reject("maintenance_socket_fd"); }
    int type{};
    socklen_t type_size = sizeof(type);
    sockaddr_storage address{};
    socklen_t address_size = sizeof(address);
    if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_size) != 0 || type != SOCK_SEQPACKET) {
        reject("maintenance_socket_type");
    }
    if (::getpeername(fd, reinterpret_cast<sockaddr*>(&address), &address_size) != 0 || address.ss_family != AF_UNIX) {
        reject("maintenance_socket_peer");
    }
    if (options.verify_peer_uid) {
        ucred peer{};
        socklen_t peer_size = sizeof(peer);
        if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &peer_size) != 0 || peer_size != sizeof(peer) ||
            peer.uid != options.expected_peer_uid) {
            reject("maintenance_socket_peer_uid");
        }
    }
    if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) { reject("maintenance_socket_cloexec"); }
}

bool same_deadline(const Json& value, std::int64_t expected) {
    if (value.is_number_unsigned()) {
        const auto raw = value.get<std::uint64_t>();
        return expected >= 0 && raw == static_cast<std::uint64_t>(expected);
    }
    return value.is_number_integer() && value.get<std::int64_t>() == expected;
}

void discard_stale(int fd) noexcept {
    std::array<char, maximum_packet> sink{};
    for (int i = 0; i < 16; ++i) {
        if (::recv(fd, sink.data(), sink.size(), MSG_DONTWAIT | MSG_TRUNC) <= 0) { return; }
    }
}
}  // namespace

std::string normalize_maintenance_token(std::string_view domain, std::string_view id) {
    if (valid_token(id)) { return std::string(id); }
    const std::string input = std::string(domain) + ":" + std::string(id);
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (EVP_Digest(input.data(), input.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 || length < 16) {
        throw std::runtime_error("maintenance_token_hash");
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (std::size_t i = 0; i < 16; ++i) {
        out.push_back(hex[digest[i] >> 4U]);
        out.push_back(hex[digest[i] & 0x0FU]);
    }
    if (out == std::string(32, '0')) { out.back() = '1'; }
    return out;
}

SeqpacketMaintenanceClient::SeqpacketMaintenanceClient(int socket_fd, SeqpacketMaintenanceOptions options)
    : fd_(socket_fd), options_(std::move(options)) {
    try {
        validate_channel(fd_, options_);
        boot_ = options_.boot_id.empty() ? read_boot_id() : options_.boot_id;
        if (!valid_token(boot_)) { reject("maintenance_boot_id"); }
        if (options_.max_hold_window_ms < 10 || options_.max_hold_window_ms > 10'000 || options_.poll_interval_ms < 1 ||
            options_.poll_interval_ms > 250 || options_.io_timeout_ms < 5 || options_.io_timeout_ms > 1000) {
            reject("maintenance_options");
        }
    } catch (...) {
        if (options_.close_fd_on_destroy && fd_ >= 0) { (void)::close(fd_); }
        throw;
    }
}

SeqpacketMaintenanceClient::~SeqpacketMaintenanceClient() {
    if (options_.close_fd_on_destroy && fd_ >= 0) { (void)::close(fd_); }
}

std::int64_t SeqpacketMaintenanceClient::now_ms() const noexcept {
    if (options_.steady_now_ms != nullptr) { return options_.steady_now_ms(); }
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

MaintenanceHandshakeOutcome SeqpacketMaintenanceClient::request_hold(const MaintenanceHoldRequest& request) {
    try {
        std::lock_guard lock(io_mutex_);
        const auto start = now_ms();
        if (request.deadline_ms <= start) { return timed_out("deadline_already_passed"); }
        const auto deadline = std::min(request.deadline_ms, start + options_.max_hold_window_ms);
        const auto job = normalize_maintenance_token(maintenance_job_domain, request.job_id);
        const auto operation = normalize_maintenance_token(maintenance_operation_domain, request.operation_id);
        const std::string packet = Json{{"op", "hold"}, {"boot", boot_}, {"job", job}, {"operation", operation},
            {"deadline_ms", deadline}}.dump();
        if (packet.size() > maximum_packet) { return unsafe("ipc_request_too_large"); }

        discard_stale(fd_);
        bool pending_seen = false;
        for (auto now = now_ms(); now < deadline; now = now_ms()) {
            if (::send(fd_, packet.data(), packet.size(), MSG_DONTWAIT | MSG_NOSIGNAL) != static_cast<ssize_t>(packet.size())) {
                return unsafe("ipc_send_failed");
            }
            const auto wait = static_cast<int>(std::min(options_.io_timeout_ms, deadline - now));
            pollfd pfd{fd_, POLLIN, 0};
            int rc = 0;
            do { rc = ::poll(&pfd, 1, wait); } while (rc < 0 && errno == EINTR);
            if (rc < 0) { return unsafe("ipc_poll_failed"); }
            if (rc == 0) { return timed_out("runtime_reply_timeout"); }
            if ((pfd.revents & POLLIN) == 0) {
                return unsafe((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0 ? "ipc_peer_closed" : "ipc_poll_failed");
            }

            std::array<char, maximum_packet> bytes{};
            const auto count = ::recv(fd_, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_TRUNC);
            if (count <= 0 || static_cast<std::size_t>(count) > bytes.size()) { return unsafe("ipc_recv_invalid"); }
            const auto reply = Json::parse(bytes.data(), bytes.data() + count, nullptr, false);
            if (!reply.is_object() || reply.size() != 6 || !reply.contains("op") || !reply.contains("boot") ||
                !reply.contains("job") || !reply.contains("operation") || !reply.contains("deadline_ms") ||
                !reply.contains("state") || !reply["op"].is_string() || reply["op"].get<std::string>() != "hold" ||
                !reply["boot"].is_string() || reply["boot"].get<std::string>() != boot_ || !reply["job"].is_string() ||
                reply["job"].get<std::string>() != job || !reply["operation"].is_string() ||
                reply["operation"].get<std::string>() != operation || !same_deadline(reply["deadline_ms"], deadline) ||
                !reply["state"].is_string()) {
                return unsafe("runtime_reply_mismatch");
            }
            const auto state = reply["state"].get<std::string>();
            if (state == "held") { return {MaintenanceDecision::granted, true, "runtime_held"}; }
            if (state == "expired") { return timed_out("runtime_hold_expired"); }
            if (state == "denied") { return unsafe("runtime_hold_denied"); }
            if (state != "pending") { return unsafe("runtime_reply_unknown_state"); }
            pending_seen = true;
            const auto remaining = deadline - now_ms();
            if (remaining > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(options_.poll_interval_ms, remaining)));
            }
        }
        return timed_out(pending_seen ? "runtime_drain_timed_out" : "runtime_reply_timeout");
    } catch (...) {
        return unsafe("ipc_internal_error");
    }
}

void SeqpacketMaintenanceClient::release_hold(std::string_view, std::string_view operation_id, std::string_view) noexcept {
    try {
        std::lock_guard lock(release_mutex_);
        last_released_.assign(operation_id);
    } catch (...) {
        // Keep the counter even if the string could not be stored.
    }
    ++releases_;
}

std::string SeqpacketMaintenanceClient::last_released_operation() const {
    std::lock_guard lock(release_mutex_);
    return last_released_;
}

}  // namespace sbk::edge::update
