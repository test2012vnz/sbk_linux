#include <sbk_edge/platform/linux/vici_lab.hpp>
#include <sbk_edge/platform/linux/vici_lab_reply.hpp>

#include <davici.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace sbk::edge::platform::linux_net {
namespace {

using Json = nlohmann::json;
constexpr int poll_ms = 10;
constexpr std::size_t max_elements = 512;
constexpr std::size_t max_depth = 8;
constexpr std::size_t max_value = 1024;
constexpr std::size_t max_events = 8;

bool trusted(const std::filesystem::path& path, bool directory, bool managed) {
    struct stat info{};
    if (::lstat(path.c_str(), &info) || info.st_uid != 0) { return false; }
    if (managed) {
        return info.st_gid == ::getegid() && (info.st_mode & 07777) == (directory ? 0750 : 0660) &&
            (directory ? S_ISDIR(info.st_mode) : S_ISSOCK(info.st_mode));
    }
    return directory ? S_ISDIR(info.st_mode) && (info.st_mode & 0777) == 0700 :
        S_ISSOCK(info.st_mode) && (info.st_mode & 0007) == 0;
}

int trusted_peer(int socket, NamespaceId target, ManagedViciPeer managed) {
    ucred peer{};
    socklen_t length = sizeof(peer);
    if (::getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || length != sizeof(peer) ||
        peer.uid != 0 || peer.pid <= 1) { return 0; }
    if (managed.pid) { return peer.pid == managed.pid ? peer.pid : 0; }
    const auto path = "/proc/" + std::to_string(peer.pid) + "/ns/net";
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) { return 0; }
    const bool valid = namespace_of_fd(fd) == target;
    ::close(fd);
    return valid ? peer.pid : 0;
}

bool process_live(int pidfd) {
    pollfd process{pidfd, POLLIN, 0};
    return pidfd >= 0 && ::poll(&process, 1, 0) == 0;
}

bool write_object(davici_request* request, const Json& value, std::size_t depth, std::size_t& remaining) {
    if (!value.is_object() || depth > max_depth) { return false; }
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (remaining == 0 || it.key().empty() || it.key().size() > 255 ||
            it.key().find('\0') != std::string::npos) { return false; }
        --remaining;
        if (it->is_object()) {
            davici_section_start(request, it.key().c_str());
            if (!write_object(request, *it, depth + 1, remaining)) { return false; }
            davici_section_end(request);
        } else if (it->is_array()) {
            davici_list_start(request, it.key().c_str());
            for (const auto& item : *it) {
                if (remaining == 0 || !item.is_string()) { return false; }
                --remaining;
                const auto& bytes = item.get_ref<const std::string&>();
                if (bytes.size() > max_value) { return false; }
                davici_list_item(request, bytes.data(), static_cast<unsigned>(bytes.size()));
            }
            davici_list_end(request);
        } else {
            if (!it->is_string()) { return false; }
            const auto& bytes = it->get_ref<const std::string&>();
            if (bytes.size() > max_value) { return false; }
            davici_kv(request, it.key().c_str(), bytes.data(), static_cast<unsigned>(bytes.size()));
        }
    }
    return true;
}

std::optional<Json> parse(davici_response* response) {
    Json result = Json::object();
    std::array<Json*, max_depth + 1> stack{};
    stack.front() = &result;
    std::size_t depth{};
    for (std::size_t count = 0; count < max_elements; ++count) {
        const auto element = davici_parse(response);
        auto& current = *stack[depth];
        if (element == DAVICI_END) { return depth == 0 ? std::optional{std::move(result)} : std::nullopt; }
        if (element == DAVICI_SECTION_END || element == DAVICI_LIST_END) {
            if (depth == 0 || current.is_array() != (element == DAVICI_LIST_END)) { return {}; }
            --depth;
            continue;
        }
        if (element == DAVICI_LIST_ITEM || element == DAVICI_KEY_VALUE) {
            unsigned length{};
            const auto* bytes = static_cast<const char*>(davici_get_value(response, &length));
            if (!bytes || length > max_value) { return {}; }
            std::string value(bytes, length);
            if (element == DAVICI_LIST_ITEM && current.is_array()) { current.push_back(std::move(value)); }
            else if (element == DAVICI_KEY_VALUE && current.is_object()) {
                const char* name = davici_get_name(response);
                if (!name || !*name || current.contains(name)) { return {}; }
                current[name] = std::move(value);
            } else { return {}; }
            continue;
        }
        if (element != DAVICI_SECTION_START && element != DAVICI_LIST_START) { return {}; }
        if (depth == max_depth || !current.is_object()) { return {}; }
        const char* name = davici_get_name(response);
        if (!name || !*name || current.contains(name)) { return {}; }
        stack[++depth] = &(current[name] = element == DAVICI_SECTION_START ? Json::object() : Json::array());
    }
    return {};
}

struct Exchange {
    ViciLabReply reply;
    bool failed{}, registered{}, done{};
};

void response_cb(davici_conn*, int err, const char*, davici_response* response, void* user) noexcept {
    auto& state = *static_cast<Exchange*>(user);
    state.done = true;
    try {
        auto value = err == 0 && response ? parse(response) : std::nullopt;
        if (value) { state.reply.response = std::move(*value); }
        else { state.failed = true; }
    } catch (...) { state.failed = true; }
}

void event_cb(davici_conn*, int err, const char*, davici_response* response, void* user) noexcept {
    auto& state = *static_cast<Exchange*>(user);
    if (!response) {
        state.registered = true;
        state.failed = state.failed || err != 0;
        return;
    }
    if (state.failed || state.reply.events.size() == max_events) { state.failed = true; return; }
    try {
        auto value = parse(response);
        if (value) { state.reply.events.push_back(std::move(*value)); }
        else { state.failed = true; }
    } catch (...) { state.failed = true; }
}

enum class CredentialReplyKind { ack, key_ack, inventory };

struct CredentialField {
    const char* name;
    std::string_view bytes;
};

struct RequestActive {
    explicit RequestActive(bool& flag) : flag_(flag) { flag_ = true; }
    ~RequestActive() { flag_ = false; }
    RequestActive(const RequestActive&) = delete;
    RequestActive& operator=(const RequestActive&) = delete;

private:
    bool& flag_;
};

bool key_id_valid(std::string_view id) {
    return id.size() == ViciKeyId{}.size() &&
           id.find_first_not_of("0123456789abcdef") == id.npos;
}

void copy_key(ViciKeyId& destination, std::string_view id) {
    std::copy(id.begin(), id.end(), destination.begin());
}

std::optional<std::string_view> value_bytes(davici_response* response) {
    unsigned length{};
    const auto* value = static_cast<const char*>(davici_get_value(response, &length));
    if (!value || length > max_value) {
        return std::nullopt;
    }
    return std::string_view{value, length};
}

bool parse_inventory(davici_response* response, ViciCredentialReply& reply) {
    if (davici_parse(response) != DAVICI_LIST_START || davici_name_strcmp(response, "keys") != 0) {
        return false;
    }
    for (;;) {
        const auto element = davici_parse(response);
        if (element == DAVICI_LIST_END) {
            break;
        }
        if (element != DAVICI_LIST_ITEM || reply.key_count == reply.key_ids.size()) {
            return false;
        }
        const auto value = value_bytes(response);
        if (!value || !key_id_valid(*value)) {
            return false;
        }
        copy_key(reply.key_ids[reply.key_count++], *value);
    }
    auto ids = std::span{reply.key_ids}.first(reply.key_count);
    std::sort(ids.begin(), ids.end());
    return std::adjacent_find(ids.begin(), ids.end()) == ids.end() &&
           davici_parse(response) == DAVICI_END;
}

bool parse_credential_ack(davici_response* response, CredentialReplyKind kind,
                          ViciCredentialReply& reply) {
    std::optional<bool> accepted;
    bool has_error = false;
    for (std::size_t count = 0; count <= 3; ++count) {
        const auto element = davici_parse(response);
        if (element == DAVICI_END) {
            if (!accepted || (*accepted && has_error) ||
                reply.key_count != (*accepted && kind == CredentialReplyKind::key_ack ? 1U : 0U)) {
                return false;
            }
            reply.status = *accepted ? ViciCredentialStatus::ok : ViciCredentialStatus::rejected;
            return true;
        }
        if (element != DAVICI_KEY_VALUE) {
            return false;
        }
        const auto value = value_bytes(response);
        if (!value) {
            return false;
        }
        if (davici_name_strcmp(response, "success") == 0 && !accepted) {
            if (*value != "yes" && *value != "no") {
                return false;
            }
            accepted = *value == "yes";
        } else if (davici_name_strcmp(response, "id") == 0 && reply.key_count == 0 &&
                   kind == CredentialReplyKind::key_ack && key_id_valid(*value)) {
            copy_key(reply.key_ids[reply.key_count++], *value);
        } else if (davici_name_strcmp(response, "errmsg") == 0 && !has_error) {
            // Treat error data as opaque. Do not retain it in any result.
            has_error = true;
        } else {
            return false;
        }
    }
    return false;
}

struct CredentialExchange {
    CredentialReplyKind kind;
    ViciCredentialReply reply{};
    bool done{}, failed{};
};

void credential_response(davici_conn*, int error, const char*, davici_response* response,
                         void* user) noexcept {
    auto& state = *static_cast<CredentialExchange*>(user);
    state.done = true;
    if (error != 0 || !response) {
        state.failed = true;
    } else if (state.kind == CredentialReplyKind::inventory) {
        const bool parsed = parse_inventory(response, state.reply);
        state.failed = !parsed;
        if (parsed) {
            state.reply.status = ViciCredentialStatus::ok;
        }
    } else {
        state.failed = !parse_credential_ack(response, state.kind, state.reply);
    }
}

bool permitted(const Continue& live) noexcept {
    try {
        return live && live();
    } catch (...) {
        // Once queued, the caller receives reconcile_required if this stops the pump.
        return false;
    }
}

}  // namespace

struct ViciLab::Impl {
    Impl(NamespaceId value, std::filesystem::path endpoint, ManagedViciPeer provisioned)
        : target(value), path(std::move(endpoint)), managed(provisioned) {
        if (managed.pid) {
            managed.pidfd = ::fcntl(provisioned.pidfd, F_DUPFD_CLOEXEC, 3);
            if (managed.pidfd < 0) { throw std::runtime_error("VICI daemon descriptor"); }
        }
    }
    ~Impl() {
        if (pidfd >= 0) { ::close(pidfd); }
        if (managed.pid) { ::close(managed.pidfd); }
    }

    bool pin_peer(int socket, int pid) {
        if (process_live(pidfd)) { return pid == peer; }
        if (process_epoch == std::numeric_limits<std::uint64_t>::max()) { return false; }
        const int pinned = managed.pid ? ::fcntl(managed.pidfd, F_DUPFD_CLOEXEC, 3) :
            static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
        if (pinned < 0) { return false; }
        pollfd endpoint{socket, POLLRDHUP, 0};
        if (trusted_peer(socket, target, managed) != pid || !process_live(pinned) || ::poll(&endpoint, 1, 0) != 0) {
            ::close(pinned);
            return false;
        }
        if (pidfd >= 0) { ::close(pidfd); }
        pidfd = pinned;
        peer = pid;
        ++process_epoch;
        return true;
    }

    static int watch(davici_conn*, int, int flags, void* user) noexcept {
        auto& self = *static_cast<Impl*>(user);
        self.events = static_cast<short>(((flags & DAVICI_READ) ? POLLIN : 0) | ((flags & DAVICI_WRITE) ? POLLOUT : 0));
        return 0;
    }

    template <typename Check>
    bool pump(const Check& live, const bool& finished, const bool& failed) const {
        while (live() && !finished && !failed) {
            pollfd ready{fd, static_cast<short>(events | POLLRDHUP), 0};
            const int count = ::poll(&ready, 1, poll_ms);
            if (count == 0 || (count < 0 && errno == EINTR)) { continue; }
            if (count < 0 || (ready.revents & (POLLERR | POLLHUP | POLLRDHUP | POLLNVAL)) != 0) { return false; }
            if ((ready.revents & POLLIN) != 0 && davici_read(conn) < 0) { return false; }
            if ((ready.revents & POLLOUT) != 0 && davici_write(conn) < 0) { return false; }
        }
        return live() && finished && !failed;
    }

    void close_socket() noexcept {
        if (conn) { davici_disconnect(std::exchange(conn, nullptr)); }
        fd = -1;
    }

    ViciCredentialReply credential_request(const char* command, CredentialReplyKind kind,
                                           std::initializer_list<CredentialField> fields,
                                           const Continue& live) {
        using Status = ViciCredentialStatus;
        if (request_active || !conn || davici_queue_len(conn) != 0) {
            return {Status::unavailable};
        }
        const RequestActive active(request_active);
        if (!permitted(live)) {
            return {Status::cancelled};
        }
        if (!conn || !process_live(pidfd)) {
            close_socket();
            return {Status::reconcile_required};
        }

        davici_request* raw{};
        if (davici_new_cmd(command, &raw) != 0) {
            return {Status::unavailable};
        }
        std::unique_ptr<davici_request, decltype(&davici_cancel)> message(raw, davici_cancel);
        for (const auto& field : fields) {
            davici_kv(message.get(), field.name, field.bytes.data(),
                      static_cast<unsigned>(field.bytes.size()));
        }
        if (!permitted(live)) {
            return {Status::cancelled};
        }
        if (!conn || !process_live(pidfd)) {
            close_socket();
            return {Status::reconcile_required};
        }

        CredentialExchange exchange{kind};
        const auto available = [&] { return permitted(live) && conn && process_live(pidfd); };
        if (davici_queue(conn, message.release(), credential_response, &exchange) != 0 ||
            !pump(available, exchange.done, exchange.failed)) {
            close_socket();
            return {Status::reconcile_required};
        }
        exchange.reply.socket_epoch = epoch_counter;
        exchange.reply.peer_epoch = process_epoch;
        return exchange.reply;
    }

    NamespaceId target;
    const std::filesystem::path path;
    ManagedViciPeer managed;
    davici_conn* conn{};
    int fd{-1};
    int peer{}, pidfd{-1};
    short events{};
    std::uint64_t epoch_counter{}, process_epoch{};
    bool request_active{};
};

ViciLab::ViciLab(NamespaceId target, std::filesystem::path socket, ManagedViciPeer peer)
    : impl_(std::make_unique<Impl>(target, std::move(socket), peer)) {}

ViciLab::~ViciLab() { disconnect(); }

void ViciLab::disconnect() noexcept { impl_->close_socket(); }

std::uint64_t ViciLab::epoch() const noexcept { return impl_->conn ? impl_->epoch_counter : 0; }
std::uint64_t ViciLab::peer_epoch() const noexcept {
    return impl_->conn && process_live(impl_->pidfd) ? impl_->process_epoch : 0;
}

bool ViciLab::connect(const Continue& live) {
    auto& state = *impl_;
    const auto init = init_namespace();
    if (!live() || !init || *init == state.target || current_namespace() != state.target) { return false; }
    if (state.conn) { return true; }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const auto& path = state.path.native();
    if (!state.path.is_absolute() || path.size() >= sizeof(address.sun_path) || path.find('\0') != std::string::npos ||
        (state.managed.pid && !process_live(state.managed.pidfd)) ||
        !trusted(state.path.parent_path(), true, state.managed.pid != 0) || !trusted(state.path, false, state.managed.pid != 0) ||
        state.epoch_counter == std::numeric_limits<std::uint64_t>::max()) { return false; }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { return false; }
    const int peer = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0
        ? trusted_peer(fd, state.target, state.managed) : 0;
    if (peer == 0 || !live() || !state.pin_peer(fd, peer) ||
        davici_connect_socket(fd, Impl::watch, &state, &state.conn) != 0) {
        ::close(fd);
        return false;
    }
    state.fd = fd;
    ++state.epoch_counter;
    return true;
}

std::unique_ptr<ViciLabReply> ViciLab::request(const char* command, const Json& value, const Continue& live,
                                              const char* event) {
    if (!command || !*command) { return {}; }
    const std::string_view command_name{command};
    if (command_name.size() > 255 || command_name == "load-key" || command_name == "load-cert" ||
        command_name == "get-keys" || command_name == "unload-key") {
        return {};
    }
    auto& state = *impl_;
    if (!state.conn || state.request_active || davici_queue_len(state.conn) != 0) { return {}; }
    const RequestActive active(state.request_active);
    if (!live() || !state.conn) { return {}; }
    davici_request* message{};
    if (davici_new_cmd(command, &message) != 0) { return {}; }
    std::unique_ptr<davici_request, decltype(&davici_cancel)> builder(message, davici_cancel);
    auto remaining = max_elements;
    if (!write_object(builder.get(), value, 0, remaining)) { return {}; }

    Exchange exchange;
    if (event && (davici_register(state.conn, event, event_cb, &exchange) != 0 ||
                 !state.pump(live, exchange.registered, exchange.failed))) {
        disconnect();
        return {};
    }
    if (davici_queue(state.conn, builder.release(), response_cb, &exchange) != 0 ||
        !state.pump(live, exchange.done, exchange.failed)) {
        disconnect();
        return {};
    }
    if (event) {
        exchange.registered = false;
        if (davici_unregister(state.conn, event, event_cb, &exchange) != 0 ||
            !state.pump(live, exchange.registered, exchange.failed)) {
            disconnect();
            return {};
        }
    }
    return std::make_unique<ViciLabReply>(std::move(exchange.reply));
}

ViciCredentialReply ViciLab::load_private_key(ViciKeyAlgorithm algorithm, std::span<const char> bytes,
                                              const Continue& live) {
    if (bytes.empty() || bytes.size() > ViciCredentialLimits::private_key_bytes ||
        (algorithm != ViciKeyAlgorithm::rsa && algorithm != ViciKeyAlgorithm::ecdsa)) {
        return {ViciCredentialStatus::invalid_input};
    }
    const auto* type = algorithm == ViciKeyAlgorithm::rsa ? "rsa" : "ecdsa";
    return impl_->credential_request("load-key", CredentialReplyKind::key_ack,
        {{"type", type}, {"data", {bytes.data(), bytes.size()}}}, live);
}

ViciCredentialReply ViciLab::load_certificate(ViciCertificateKind kind, std::span<const char> bytes,
                                              const Continue& live) {
    if (bytes.empty() || bytes.size() > ViciCredentialLimits::certificate_bytes) {
        return {ViciCredentialStatus::invalid_input};
    }
    const char* type = "X509";
    const char* flag = "NONE";
    switch (kind) {
        case ViciCertificateKind::leaf: break;
        case ViciCertificateKind::issuer: flag = "CA"; break;
        case ViciCertificateKind::crl: type = "X509_CRL"; break;
        default: return {ViciCredentialStatus::invalid_input};
    }
    return impl_->credential_request("load-cert", CredentialReplyKind::ack,
        {{"type", type}, {"flag", flag}, {"data", {bytes.data(), bytes.size()}}}, live);
}

ViciCredentialReply ViciLab::list_private_keys(const Continue& live) {
    return impl_->credential_request("get-keys", CredentialReplyKind::inventory, {}, live);
}

ViciCredentialReply ViciLab::unload_private_key(const ViciKeyId& id, const Continue& live) {
    const std::string_view view{id.data(), id.size()};
    if (!key_id_valid(view)) {
        return {ViciCredentialStatus::invalid_input};
    }
    return impl_->credential_request("unload-key", CredentialReplyKind::ack, {{"id", view}}, live);
}

#ifdef SBK_EDGE_TEST_VICI_CREDENTIAL
bool ViciLab::attach_fixture_socket(int fd) {
    auto& state = *impl_;
    if (state.epoch_counter == std::numeric_limits<std::uint64_t>::max() ||
        state.process_epoch == std::numeric_limits<std::uint64_t>::max()) {
        return false;
    }
    ucred peer{};
    socklen_t length = sizeof(peer);
    if (state.conn || ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 ||
        length != sizeof(peer) || peer.pid != ::getpid() || peer.uid != ::geteuid()) {
        return false;
    }
    const bool same_peer = process_live(state.pidfd);
    const int pinned = same_peer ? state.pidfd : static_cast<int>(::syscall(SYS_pidfd_open, peer.pid, 0));
    if (pinned < 0) {
        return false;
    }
    if (davici_connect_socket(fd, Impl::watch, &state, &state.conn) != 0) {
        if (!same_peer) { ::close(pinned); }
        return false;
    }
    if (!same_peer) {
        if (state.pidfd >= 0) { ::close(state.pidfd); }
        state.pidfd = pinned;
        state.peer = peer.pid;
        ++state.process_epoch;
    }
    state.fd = fd;
    ++state.epoch_counter;
    return true;
}
#endif

}  // namespace sbk::edge::platform::linux_net
