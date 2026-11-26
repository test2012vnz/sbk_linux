#include "dhcp_lab_client.hpp"

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::net_agent::dhcp_lab {
namespace {
using namespace std::chrono_literals;
constexpr unsigned hook_frame_limit = 1024;
constexpr unsigned field_limit = 128;
// BusyBox reserves 3 and 4 for its signal pipe.
constexpr int event_descriptor = 5;
constexpr int fault_descriptor = 6;

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) { ::close(fd_); } }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }
private:
    int fd_;
};

class Spawn {
public:
    Spawn() {
        if (::posix_spawn_file_actions_init(&files) != 0) { throw std::runtime_error("dhcp spawn files"); }
        if (::posix_spawnattr_init(&attributes) != 0) {
            ::posix_spawn_file_actions_destroy(&files);
            throw std::runtime_error("dhcp spawn attributes");
        }
    }
    ~Spawn() {
        ::posix_spawnattr_destroy(&attributes);
        ::posix_spawn_file_actions_destroy(&files);
    }
    Spawn(const Spawn&) = delete;
    Spawn& operator=(const Spawn&) = delete;
    posix_spawn_file_actions_t files{};
    posix_spawnattr_t attributes{};
};

std::uint32_t number(const ln::Ipv4& ip) {
    std::uint32_t value{};
    for (const auto byte : ip) { value = (value << 8U) | byte; }
    return value;
}

bool unicast(const ln::Ipv4& value) {
    return value[0] > 0 && value[0] != 127 && value[0] < 224;
}

std::string_view token(std::string_view& list) {
    const auto first = list.find_first_not_of(' ');
    if (first == std::string_view::npos) { list = {}; return {}; }
    list.remove_prefix(first);
    const auto end = list.find(' ');
    const auto result = list.substr(0, end);
    list.remove_prefix(result.size());
    return result;
}

std::optional<std::string_view> string(const nlohmann::json& json, const char* key) {
    const auto field = json.find(key);
    if (field == json.end() || !field->is_string()) { return {}; }
    const auto& value = field->get_ref<const std::string&>();
    if (value.size() > field_limit) { return {}; }
    return value;
}

bool alive(int& pid) {
    if (pid < 0) { return false; }
    siginfo_t status{};
    // Keep the group leader unreaped until stop() signals the group.
    if (::waitid(P_PID, static_cast<id_t>(pid), &status, WEXITED | WNOHANG | WNOWAIT) == 0) {
        return status.si_pid == 0;
    }
    if (errno == ECHILD) { pid = -1; }
    return errno == EINTR;
}
}  // namespace

std::optional<BootTime> now() noexcept {
    timespec value{};
    if (::clock_gettime(CLOCK_BOOTTIME, &value) != 0) { return {}; }
    return std::chrono::seconds(value.tv_sec) + std::chrono::nanoseconds(value.tv_nsec);
}

std::uint32_t remaining(BootTime deadline) noexcept {
    const auto current = now();
    if (!current || deadline <= *current) { return 0; }
    return static_cast<std::uint32_t>(std::min<std::int64_t>(UINT32_MAX - 1U,
        std::chrono::duration_cast<std::chrono::seconds>(deadline - *current).count()));
}

std::optional<BootTime> safe_deadline(BootTime anchor, BootTime current, std::uint32_t seconds) noexcept {
    const auto lifetime = std::chrono::seconds(seconds);
    if (anchor < BootTime{} || current < anchor || seconds == 0 || seconds == UINT32_MAX ||
        BootTime::max() - anchor < lifetime) { return {}; }
    const auto deadline = anchor + lifetime;
    return deadline - current > 1s ? std::optional{deadline} : std::nullopt;
}

std::optional<ln::Ipv4> ip(std::string_view text) {
    if (text.empty() || text.size() >= INET_ADDRSTRLEN || text.find(char{}) != std::string_view::npos) { return {}; }
    std::array<char, INET_ADDRSTRLEN> value{};
    std::copy(text.begin(), text.end(), value.begin());
    ln::Ipv4 bytes{};
    return ::inet_pton(AF_INET, value.data(), bytes.data()) == 1 && unicast(bytes)
        ? std::optional{bytes} : std::nullopt;
}

std::optional<Parameters> parameters(std::string_view address, std::string_view mask,
                                     std::string_view routers, std::string_view dns) {
    const auto address_bytes = ip(address);
    ln::Ipv4 mask_bytes{};
    const std::string mask_text(mask);
    if (!address_bytes || mask.find(char{}) != std::string_view::npos ||
        ::inet_pton(AF_INET, mask_text.c_str(), mask_bytes.data()) != 1) { return {}; }
    const auto mask_value = number(mask_bytes);
    const auto prefix = std::countl_one(mask_value);
    if (prefix < 1 || prefix > 30 || mask_value != (UINT32_MAX << (32 - prefix))) { return {}; }
    const auto host = number(*address_bytes) & ~mask_value;
    if (host == 0 || host == ~mask_value) { return {}; }
    Parameters result{{*address_bytes, static_cast<std::uint8_t>(prefix)}, {}, {}};
    if (const auto first = token(routers); !first.empty()) {
        result.gateway = ip(first);
        if (!result.gateway || result.gateway == address_bytes) { return {}; }
        const auto route = number(*result.gateway);
        if ((route & mask_value) != (number(*address_bytes) & mask_value) ||
            (route & ~mask_value) == 0 || (route & ~mask_value) == ~mask_value) { return {}; }
    }
    for (auto next = token(dns); !next.empty(); next = token(dns)) {
        const auto value = ip(next);
        if (!value || result.dns.size() == 4 || std::find(result.dns.begin(), result.dns.end(), *value) != result.dns.end()) {
            return {};
        }
        result.dns.push_back(*value);
    }
    return result;
}

Client::Client(int pid, int receive, int fault, std::string interface, BootTime started)
    : pid_(pid), receive_(receive), fault_(fault), interface_(std::move(interface)), anchor_(started) {}

std::unique_ptr<Client> Client::start(const std::filesystem::path& binary, const std::filesystem::path& hook,
                                      std::string_view interface) {
    std::array<int, 2> sockets{};
    if (!binary.is_absolute() || !hook.is_absolute() ||
        ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sockets.data()) != 0) { return {}; }
    Fd receive(sockets[0]), send(sockets[1]), fault(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (fault.get() < 0) { return {}; }
    const Fd event_source(::fcntl(send.get(), F_DUPFD_CLOEXEC, 10));
    const Fd fault_source(::fcntl(fault.get(), F_DUPFD_CLOEXEC, 10));
    if (event_source.get() < 0 || fault_source.get() < 0) { return {}; }
    Spawn spawn;
    if (::posix_spawn_file_actions_adddup2(&spawn.files, event_source.get(), event_descriptor) != 0 ||
        ::posix_spawn_file_actions_adddup2(&spawn.files, fault_source.get(), fault_descriptor) != 0 ||
        ::posix_spawn_file_actions_addopen(&spawn.files, STDIN_FILENO, "/dev/null", O_RDONLY, 0) != 0 ||
        ::posix_spawn_file_actions_addopen(&spawn.files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) != 0 ||
        ::posix_spawn_file_actions_addopen(&spawn.files, STDERR_FILENO, "/dev/null", O_WRONLY, 0) != 0 ||
        ::posix_spawn_file_actions_addclose(&spawn.files, 3) != 0 ||
        ::posix_spawn_file_actions_addclose(&spawn.files, 4) != 0 ||
        ::posix_spawn_file_actions_addclosefrom_np(&spawn.files, fault_descriptor + 1) != 0 ||
        ::posix_spawnattr_setpgroup(&spawn.attributes, 0) != 0 ||
        ::posix_spawnattr_setflags(&spawn.attributes, POSIX_SPAWN_SETPGROUP) != 0) { return {}; }
    std::array<std::string, 20> args{binary.native(), "udhcpc", "-f", "-n", "-i", std::string(interface), "-s",
        hook.native(), "-a250", "-t", "3", "-T", "1", "-o", "-O", "1", "-O", "3", "-O", "6"};
    std::array<char*, args.size() + 1> argv{};
    std::transform(args.begin(), args.end(), argv.begin(), [](auto& value) { return value.data(); });
    std::array<std::string, 4> env{"PATH=/usr/bin:/bin", "LC_ALL=C",
        "SBK_DHCP_EVENT_FD=" + std::to_string(event_descriptor), "SBK_DHCP_FAULT_FD=" + std::to_string(fault_descriptor)};
    std::array<char*, env.size() + 1> envp{};
    std::transform(env.begin(), env.end(), envp.begin(), [](auto& value) { return value.data(); });
    const auto start = now();
    if (!start) { return {}; }
    auto client = std::unique_ptr<Client>(new Client(-1, receive.get(), fault.get(), std::string(interface), *start));
    (void)receive.release();
    (void)fault.release();
    pid_t pid{};
    if (::posix_spawn(&pid, binary.c_str(), &spawn.files, &spawn.attributes, argv.data(), envp.data()) != 0) { return {}; }
    client->pid_ = pid;
    return client;
}

Client::~Client() {
    request_stop();
    (void)reap();
    ::close(receive_);
    ::close(fault_);
}

void Client::request_stop() noexcept {
    if (pid_ >= 0 && !stopping_) {
        (void)::kill(-pid_, SIGKILL);
        stopping_ = true;
    }
}

bool Client::reap() noexcept {
    if (pid_ < 0) { return true; }
    const auto result = ::waitpid(pid_, nullptr, WNOHANG);
    if (result == pid_ || (result < 0 && errno == ECHILD)) { pid_ = -1; }
    return pid_ < 0;
}

Event Client::event() {
    const auto lost = [](std::string_view reason) { return Event{EventKind::lost, {}, reason}; };
    if (!alive(pid_)) { return lost("client_exited"); }
    std::uint64_t error{};
    if (::read(fault_, &error, sizeof(error)) >= 0 || errno != EAGAIN) { return lost("hook_reported_error"); }
    std::array<char, hook_frame_limit> data{};
    const auto count = ::recv(receive_, data.data(), data.size(), MSG_TRUNC | MSG_DONTWAIT);
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) { return {EventKind::idle, {}}; }
    if (count <= 0 || static_cast<std::size_t>(count) > data.size()) { return lost("hook_channel_error"); }
    const auto json = nlohmann::json::parse(data.data(), data.data() + count, nullptr, false);
    const auto kind = string(json, "event");
    const auto interface = string(json, "interface");
    const auto tick = json.find("time_ns");
    if (!kind || !interface || tick == json.end() || !tick->is_number_unsigned()) { return lost("hook_event_invalid"); }
    if (*interface != interface_) { return lost("hook_interface_changed"); }
    const auto number = tick->get<std::uint64_t>();
    if (number > static_cast<std::uint64_t>(std::numeric_limits<BootTime::rep>::max())) { return lost("hook_clock_invalid"); }
    const auto timestamp = BootTime(static_cast<BootTime::rep>(number));
    const auto current = now();
    if (!current || timestamp <= anchor_ || timestamp > *current) { return lost("hook_clock_invalid"); }
    if (*kind == "deconfig" && !started_) {
        started_ = true;
        return {EventKind::initial, {}};
    }
    if (!started_ || *kind != (bound_ ? "renew" : "bound")) { return lost("lease_withdrawn"); }
    const auto address = string(json, "ip"), mask = string(json, "subnet"), routers = string(json, "router"),
        dns = string(json, "dns"), duration = string(json, "lease");
    if (!address || !mask || !routers || !dns || !duration) { return lost("lease_fields_missing"); }
    auto lease = parameters(*address, *mask, *routers, *dns);
    std::uint32_t seconds{};
    const auto parsed = std::from_chars(duration->data(), duration->data() + duration->size(), seconds);
    if (!lease || parsed.ec != std::errc{} || parsed.ptr != duration->data() + duration->size()) {
        return lost("lease_fields_invalid");
    }
    const auto deadline = safe_deadline(anchor_, *current, seconds);
    if (!deadline) { return lost("lease_deadline_invalid"); }
    anchor_ = timestamp;
    const auto event_kind = bound_ ? EventKind::renewed : EventKind::bound;
    bound_ = true;
    return {event_kind, Lease{std::move(*lease), *deadline}};
}

}  // namespace sbk::edge::net_agent::dhcp_lab
