#include <sbk_edge/platform/linux/vici_lab.hpp>
#include <sbk_edge/platform/linux/vici_lab_reply.hpp>

#include <davici.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace sbk::edge::platform::linux_net {
namespace {

using Json = nlohmann::json;
constexpr int poll_ms = 10;
constexpr std::size_t max_elements = 512;
constexpr std::size_t max_depth = 8;
constexpr std::size_t max_value = 1024;
constexpr std::size_t max_events = 8;

bool trusted(const std::filesystem::path& path, bool directory) {
    struct stat info{};
    return ::lstat(path.c_str(), &info) == 0 && info.st_uid == 0 &&
        (directory ? S_ISDIR(info.st_mode) && (info.st_mode & 0777) == 0700 :
                     S_ISSOCK(info.st_mode) && (info.st_mode & 0007) == 0);
}

int trusted_peer(int socket, NamespaceId target) {
    ucred peer{};
    socklen_t length = sizeof(peer);
    if (::getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || length != sizeof(peer) ||
        peer.uid != 0 || peer.pid <= 1) { return 0; }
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

}  // namespace

struct ViciLab::Impl {
    Impl(NamespaceId value, std::filesystem::path endpoint) : target(value), path(std::move(endpoint)) {}
    ~Impl() { if (pidfd >= 0) { ::close(pidfd); } }

    bool pin_peer(int socket, int pid) {
        if (process_live(pidfd)) { return pid == peer; }
        if (process_epoch == std::numeric_limits<std::uint64_t>::max()) { return false; }
        const int pinned = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
        if (pinned < 0) { return false; }
        pollfd endpoint{socket, POLLRDHUP, 0};
        if (trusted_peer(socket, target) != pid || !process_live(pinned) || ::poll(&endpoint, 1, 0) != 0) {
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

    bool pump(const Continue& live, const bool& finished, const bool& failed) const {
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

    NamespaceId target;
    const std::filesystem::path path;
    davici_conn* conn{};
    int fd{-1};
    int peer{}, pidfd{-1};
    short events{};
    std::uint64_t epoch_counter{}, process_epoch{};
};

ViciLab::ViciLab(NamespaceId target, std::filesystem::path socket)
    : impl_(std::make_unique<Impl>(target, std::move(socket))) {}

ViciLab::~ViciLab() { disconnect(); }

void ViciLab::disconnect() noexcept {
    if (impl_->conn) { davici_disconnect(std::exchange(impl_->conn, nullptr)); }
    impl_->fd = -1;
}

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
        !trusted(state.path.parent_path(), true) || !trusted(state.path, false) ||
        state.epoch_counter == std::numeric_limits<std::uint64_t>::max()) { return false; }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { return false; }
    const int peer = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0
        ? trusted_peer(fd, state.target) : 0;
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
    auto& state = *impl_;
    if (!state.conn || !live() || davici_queue_len(state.conn) != 0) { return {}; }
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

}  // namespace sbk::edge::platform::linux_net
