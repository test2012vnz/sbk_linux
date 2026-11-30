#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/runtime/runtime_core.hpp>
#include "common.hpp"
#include "listeners.hpp"
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <type_traits>
#include <utility>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace mc = ipc::manager_config;
namespace transport = ipc::transport;
ipc::Uuid test_id(std::uint8_t value) {
    ipc::Uuid id{};
    id.front() = value;
    return id;
}
ipc::Header reply_header() {
    ipc::Header h;
    h.kind = ipc::MessageKind::reply;
    h.request_id = test_id(1); h.client_instance = test_id(2); h.server_instance = test_id(3); h.host_boot = test_id(4);
    h.clock = {ipc::ClockMode::time_namespace, 0, 1};
    h.deadline_ns = 100;
    return h;
}

class ManagerConfigPressure : public ::testing::Test {
protected:
    file_test::TempRoot manager_, runtime_, keys_;
    ipc::QueryClientOptions keys(std::string name, const std::filesystem::path& endpoint) const {
        return {endpoint, keys_.path / (name + ".secret"), keys_.path / (name + ".public"), keys_.path / "server.public", {}, false};
    }
    void SetUp() override {
        old_mask_ = ::umask(0177);
        for (const auto name : {"server", "slow", "live"}) { ipc::create_lab_keypair(keys_.path, name); }
    }
    void TearDown() override { ::umask(old_mask_); }
    zmq::socket_t dealer(zmq::context_t& context, const std::filesystem::path& endpoint,
                         std::size_t reply_bytes, std::string name, int client_hwm = 4) const {
        zmq::socket_t socket(context, zmq::socket_type::dealer);
        transport::configure(socket, static_cast<std::int64_t>(reply_bytes));
        socket.set(zmq::sockopt::sndhwm, client_hwm);
        socket.set(zmq::sockopt::rcvhwm, client_hwm);
        socket.set(zmq::sockopt::immediate, 1);
        transport::client_keys(socket, keys(std::move(name), endpoint));
        socket.connect(platform::linux::query_endpoint_uri(endpoint));
        return socket;
    }
    zmq::socket_t status_subscriber(zmq::context_t& context, const std::filesystem::path& endpoint,
                                    std::string name) const {
        zmq::socket_t socket(context, zmq::socket_type::sub);
        transport::configure(socket, ipc::limits::reply_bytes);
        socket.set(zmq::sockopt::sndhwm, 2);
        socket.set(zmq::sockopt::rcvhwm, 2);
        auto options = keys(std::move(name), endpoint);
        options.status_subscription = true;
        transport::client_keys(socket, options);
        socket.set(zmq::sockopt::subscribe, std::string_view(ipc::limits::status_prefix, sizeof(ipc::limits::status_prefix)));
        socket.connect(platform::linux::ipc_endpoint_uri(endpoint, platform::linux::IpcChannel::status));
        return socket;
    }
    template<class Predicate> static bool until(Predicate ready, Clock::duration timeout = 1500ms) {
        const auto end = Clock::now() + timeout;
        do {
            if (ready()) { return true; }
            std::this_thread::sleep_for(1ms);
        } while (Clock::now() < end);
        return false;
    }
    void check_pending_limit(ipc::ResourceProfile profile);
    void check_route_pressure(ipc::ResourceProfile profile);
private:
    mode_t old_mask_{};
};

std::string_view bytes(const zmq::message_t& message) {
    return {static_cast<const char*>(message.data()), message.size()};
}
std::size_t fds() {
    return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
                                                  std::filesystem::directory_iterator{}));
}
std::size_t rss_kib() {
    std::ifstream input("/proc/self/smaps_rollup");
    std::string line;
    while (std::getline(input, line)) {
        if (!line.starts_with("Rss:")) { continue; }
        std::istringstream fields(line);
        std::string label, unit;
        std::size_t value{};
        if (fields >> label >> value >> unit) { return value; }
    }
    throw std::runtime_error("pressure_rss_unavailable");
}
std::size_t process_status_kib(pid_t pid, std::string_view field) {
    std::ifstream input("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(input, line)) {
        if (!line.starts_with(field)) { continue; }
        std::istringstream fields(line);
        std::string label, unit;
        std::size_t value{};
        if (fields >> label >> value >> unit) { return value; }
    }
    throw std::runtime_error("pressure_process_status_unavailable");
}
std::size_t process_rss_kib(pid_t pid) {
    std::ifstream input("/proc/" + std::to_string(pid) + "/smaps_rollup");
    std::string line;
    while (std::getline(input, line)) {
        if (!line.starts_with("Rss:")) { continue; }
        std::istringstream fields(line);
        std::string label, unit;
        std::size_t value{};
        if (fields >> label >> value >> unit) { return value; }
    }
    throw std::runtime_error("pressure_process_rss_unavailable");
}
std::size_t process_fds(pid_t pid) {
    return static_cast<std::size_t>(std::distance(
        std::filesystem::directory_iterator("/proc/" + std::to_string(pid) + "/fd"),
        std::filesystem::directory_iterator{}));
}
struct CgroupMemorySample { std::string path; std::uint64_t bytes{}; };
std::optional<CgroupMemorySample> cgroup_memory_current(pid_t pid) {
    std::ifstream groups("/proc/" + std::to_string(pid) + "/cgroup");
    std::string line;
    while (std::getline(groups, line)) {
        if (!line.starts_with("0::/")) { continue; }
        const std::string scope = line.substr(3);
        const auto relative = std::filesystem::path(scope).relative_path();
        const auto current = std::filesystem::path("/sys/fs/cgroup") / relative / "memory.current";
        std::ifstream input(current);
        std::uint64_t bytes{};
        if (input >> bytes) { return CgroupMemorySample{scope, bytes}; }
    }
    return {};
}
struct UnixSocketMemorySample {
    std::size_t rows{};
    std::uint64_t receive_queue_bytes{}, transmit_queue_bytes{}, write_allocated_bytes{};
};
std::optional<UnixSocketMemorySample> ss_unix_socket_memory(
    const std::filesystem::path& manager_endpoint, const std::filesystem::path& runtime_endpoint) {
    std::FILE* output = ::popen("ss -x -m -a --no-header 2>/dev/null", "r");
    if (!output) { return {}; }
    UnixSocketMemorySample sample;
    char buffer[4096];
    while (std::fgets(buffer, sizeof(buffer), output)) {
        const std::string_view line(buffer);
        if (line.find(manager_endpoint.string()) == std::string_view::npos &&
            line.find(runtime_endpoint.string()) == std::string_view::npos) { continue; }
        const auto offset = line.find("skmem:(");
        if (offset == std::string_view::npos) { continue; }
        unsigned long long receive{}, receive_buffer{}, transmit{}, transmit_buffer{}, forward{}, write{}, other{}, backlog{}, drops{};
        const auto parsed = std::sscanf(buffer + offset,
            "skmem:(r%llu,rb%llu,t%llu,tb%llu,f%llu,w%llu,o%llu,bl%llu,d%llu)",
            &receive, &receive_buffer, &transmit, &transmit_buffer, &forward, &write, &other, &backlog, &drops);
        if (parsed != 9) { continue; }
        ++sample.rows;
        sample.receive_queue_bytes += receive;
        sample.transmit_queue_bytes += transmit;
        sample.write_allocated_bytes += write;
    }
    const int result = ::pclose(output);
    if (result == -1 || !WIFEXITED(result) || WEXITSTATUS(result) != 0 || !sample.rows) { return {}; }
    return sample;
}
void pad_metadata(std::span<char> frame, std::size_t used) {
    // Tag 100 is optional metadata in both envelopes. The two frame sizes
    // here have three-byte length prefixes, plus two bytes for the tag.
    constexpr std::size_t prefix_size = 5;
    if (used > frame.size() || frame.size() - used < prefix_size) { throw std::runtime_error("pressure frame has no padding room"); }
    const auto append_varint = [](std::string& target, std::size_t value) {
        while (value > 127U) {
            target.push_back(static_cast<char>((value & 127U) | 128U));
            value >>= 7U;
        }
        target.push_back(static_cast<char>(value));
    };
    std::string prefix;
    append_varint(prefix, (100U << 3U) | 2U);
    append_varint(prefix, frame.size() - used - prefix_size);
    if (prefix.size() != prefix_size) { throw std::runtime_error("unexpected pressure frame prefix"); }
    auto tail = std::copy(prefix.begin(), prefix.end(), frame.begin() + static_cast<std::ptrdiff_t>(used));
    std::fill(tail, frame.end(), 'x');
}
struct CapLane {
    zmq::socket_t& router;
    std::span<char> frame;
    ipc::ByteBudget* queue_budget{};
    std::size_t* observed_budget_peak{};
    bool indexed_warm{};
    CapLane(zmq::socket_t& value, std::span<char> bytes, ipc::ByteBudget* budget = nullptr,
            std::size_t* observed_peak = nullptr, bool return_route_index = false)
        : router(value), frame(bytes), queue_budget(budget), observed_budget_peak(observed_peak),
          indexed_warm(return_route_index) {}
    std::set<std::string> slow_routes, warm_routes, budget_blocked_routes;
    std::map<std::string, std::size_t> route_indices;
    std::set<std::string> blocked_routes, blocked_principals, budget_blocked_principals, warm_principals;
    std::map<std::string, std::size_t> sent_by_route;
    std::size_t sent{}, blocked{}, budget_blocked{};
    void pump() {
        for (int i = 0; i < 8; ++i) {
            zmq::message_t route, request;
            if (!router.recv(route, zmq::recv_flags::dontwait)) { break; }
            if (!route.more() || !router.recv(request, zmq::recv_flags::dontwait) || request.more()) {
                throw std::runtime_error("pressure request framing");
            }
            const char* principal = ::zmq_msg_gets(request.handle(), "User-Id");
            const std::string_view principal_id = principal ? std::string_view(principal) : std::string_view{};
            const bool live = principal_id == "live" && bytes(request) == "live";
            const bool slow = principal_id.starts_with("slow");
            if ((slow || principal_id == "live") && bytes(request) == "warm") {
                warm_principals.emplace(principal_id);
                const auto route_id = std::string(bytes(route));
                warm_routes.emplace(route_id);
                const auto [index, inserted] = route_indices.emplace(route_id, route_indices.size());
                (void)inserted;
                if (!router.send(zmq::buffer(route.data(), route.size()), zmq::send_flags::dontwait | zmq::send_flags::sndmore)) {
                    throw std::runtime_error("pressure warmup reply");
                }
                if (indexed_warm) {
                    const auto value = static_cast<std::uint64_t>(index->second);
                    if (!router.send(zmq::buffer(&value, sizeof(value)), zmq::send_flags::dontwait)) {
                        throw std::runtime_error("pressure warmup index reply");
                    }
                } else if (!router.send(zmq::buffer("ready", 5), zmq::send_flags::dontwait)) {
                    throw std::runtime_error("pressure warmup reply");
                }
                continue;
            }
            if (!live && !(slow && bytes(request) == "load")) {
                throw std::runtime_error("unexpected pressure principal");
            }
            if (slow) { slow_routes.emplace(bytes(route)); }
            std::optional<zmq::message_t> tracked;
            if (slow && queue_budget) {
                tracked = transport::make_budgeted_message_copy(
                    *queue_budget, {frame.data(), frame.size()});
                if (observed_budget_peak) {
                    *observed_budget_peak = std::max(*observed_budget_peak, queue_budget->used());
                }
                if (!tracked) {
                    ++budget_blocked;
                    budget_blocked_principals.emplace(principal_id);
                    budget_blocked_routes.emplace(bytes(route));
                    continue;
                }
            }
            if (!router.send(zmq::buffer(route.data(), route.size()), zmq::send_flags::dontwait | zmq::send_flags::sndmore)) {
                if (slow) {
                    ++blocked;
                    blocked_routes.emplace(bytes(route));
                    blocked_principals.emplace(principal_id);
                }
                continue;
            }
            if (live) {
                if (!router.send(zmq::buffer("live", 4), zmq::send_flags::dontwait)) {
                    throw std::runtime_error("pressure live reply");
                }
            } else if (tracked) {
                if (!router.send(std::move(*tracked), zmq::send_flags::dontwait)) {
                    throw std::runtime_error("pressure partial reply");
                }
            } else if (!router.send(zmq::const_buffer(frame.data(), frame.size()), zmq::send_flags::dontwait)) {
                throw std::runtime_error("pressure partial reply");
            }
            if (slow) {
                ++sent;
                ++sent_by_route[std::string(bytes(route))];
            }
        }
    }
};

enum class PressureProcessMessageKind : std::uint32_t { ready = 1, sample = 2, stopped = 3, error = 4 };
struct PressureProcessMessage {
    PressureProcessMessageKind kind{};
    std::uint32_t error{};
    std::uint64_t sent{}, routes{}, warm_count{}, budget_mask{}, hwm_mask{};
    std::uint64_t budget_route_mask{}, hwm_route_mask{}, observed_budget_peak{}, budget_used{};
    std::uint64_t status_published{}, status_drops{};
};
static_assert(std::is_trivially_copyable_v<PressureProcessMessage>);

std::optional<PressureProcessMessage> pressure_process_message(int channel, int timeout_ms) noexcept {
    pollfd ready{channel, POLLIN, 0};
    int result{};
    do { result = ::poll(&ready, 1, timeout_ms); } while (result < 0 && errno == EINTR);
    if (result <= 0 || !(ready.revents & POLLIN)) { return {}; }
    PressureProcessMessage message{};
    ssize_t received{};
    do { received = ::recv(channel, &message, sizeof(message), 0); } while (received < 0 && errno == EINTR);
    if (received != static_cast<ssize_t>(sizeof(message))) { return {}; }
    return message;
}

bool send_pressure_packet(int channel, const void* data, std::size_t size) noexcept {
    ssize_t sent{};
    do { sent = ::send(channel, data, size, MSG_NOSIGNAL); } while (sent < 0 && errno == EINTR);
    return sent == static_cast<ssize_t>(size);
}

PressureProcessMessage pressure_lane_message(PressureProcessMessageKind kind, const CapLane& lane,
                                               const ipc::ByteBudget& budget, std::size_t observed_peak,
                                               const std::vector<std::string>& slow_names,
                                               std::uint64_t status_published = 0, std::uint64_t status_drops = 0) {
    PressureProcessMessage message;
    message.kind = kind;
    message.sent = lane.sent;
    message.routes = lane.warm_routes.size();
    message.warm_count = lane.warm_principals.size();
    message.observed_budget_peak = observed_peak;
    message.budget_used = budget.used();
    message.status_published = status_published;
    message.status_drops = status_drops;
    for (std::size_t i = 0; i < slow_names.size(); ++i) {
        const auto bit = std::uint64_t{1} << i;
        if (lane.budget_blocked_principals.contains(slow_names[i])) { message.budget_mask |= bit; }
        if (lane.blocked_principals.contains(slow_names[i])) { message.hwm_mask |= bit; }
    }
    for (const auto& [route, index] : lane.route_indices) {
        if (index >= std::numeric_limits<std::uint64_t>::digits) { continue; }
        const auto bit = std::uint64_t{1} << index;
        if (lane.budget_blocked_routes.contains(route)) { message.budget_route_mask |= bit; }
        if (lane.blocked_routes.contains(route)) { message.hwm_route_mask |= bit; }
    }
    return message;
}

[[noreturn]] void pressure_server_process(int channel, bool manager_family, bool indexed_warm, bool status_enabled,
    const std::filesystem::path& directory, const std::filesystem::path& key_directory,
    const std::vector<ipc::PeerPermission>& allowed, const std::vector<std::string>& slow_names,
    std::size_t frame_size) noexcept {
    std::size_t observed_budget_peak{};
    auto& budget = transport::process_budget();
    try {
        {
            auto context = transport::shared_context();
            platform::linux::IpcEndpoint endpoint(directory);
            std::optional<transport::Zap> auth;
            const auto peer_permissions = transport::permissions(allowed);
            if (manager_family) {
                auth.emplace(*context, peer_permissions, std::string_view(transport::manager_domain));
            } else {
                auth.emplace(*context, peer_permissions, status_enabled);
            }

            transport::Credit frame_credit(budget, frame_size);
            if (!frame_credit) { throw std::runtime_error("pressure_child_frame_budget"); }
            std::vector<char> frame(frame_size);
            if (manager_family) {
                const auto size = mc::encode_into(
                    {reply_header(), mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}}},
                    ipc::MessageKind::reply, frame);
                if (!size.successful()) { throw std::runtime_error("pressure_child_manager_encode"); }
                pad_metadata(frame, *size.value);
            } else {
                const auto size = ipc::encode_into(
                    {reply_header(), ipc::ServiceStatus{}}, ipc::Channel::rpc_reply, frame);
                if (!size.successful()) { throw std::runtime_error("pressure_child_runtime_encode"); }
                pad_metadata(frame, *size.value);
            }
            std::optional<transport::Credit> status_frame_credit;
            std::vector<char> status_frame;
            if (status_enabled) {
                status_frame_credit.emplace(budget, ipc::limits::reply_bytes);
                if (!*status_frame_credit) { throw std::runtime_error("pressure_child_status_frame_budget"); }
                status_frame.resize(ipc::limits::reply_bytes);
                auto header = reply_header();
                header.kind = ipc::MessageKind::status_event;
                header.request_id.reset(); header.client_instance.reset(); header.deadline_ns.reset(); header.sequence = 1;
                const auto size = ipc::encode_into({header, ipc::ViewUnavailable{}}, ipc::Channel::status_feed, status_frame);
                if (!size.successful()) { throw std::runtime_error("pressure_child_status_encode"); }
                pad_metadata(status_frame, *size.value);
            }
            observed_budget_peak = budget.used();

            std::optional<transport::ReadListeners> listener;
            if (manager_family) {
                listener.emplace(*context, endpoint, key_directory / "server.secret", transport::manager_domain);
            } else {
                ipc::QueryServerOptions options;
                options.secret_key_file = key_directory / "server.secret";
                options.status_enabled = status_enabled;
                listener.emplace(*context, endpoint, options);
            }
            CapLane lane{listener->query(), frame, &budget, &observed_budget_peak, indexed_warm};
            const auto ready = pressure_lane_message(PressureProcessMessageKind::ready, lane, budget,
                                                     observed_budget_peak, slow_names);
            if (!send_pressure_packet(channel, &ready, sizeof(ready))) { ::_exit(31); }
            std::uint64_t status_published{}, status_drops{};
            auto next_status_publication = Clock::time_point::min();

            for (;;) {
                char command{};
                ssize_t received{};
                do { received = ::recv(channel, &command, sizeof(command), 0); } while (received < 0 && errno == EINTR);
                if (received <= 0 || command == 'q') { break; }
                if (command != 'p') { throw std::runtime_error("pressure_child_command"); }
                lane.pump();
                if (status_enabled && Clock::now() >= next_status_publication) {
                    auto publication = transport::make_budgeted_message_copy(
                        budget, {status_frame.data(), status_frame.size()});
                    observed_budget_peak = std::max(observed_budget_peak, budget.used());
                    if (publication && listener->status()->send(std::move(*publication), zmq::send_flags::dontwait)) {
                        ++status_published;
                    } else {
                        ++status_drops;
                    }
                    next_status_publication = Clock::now() + 200ms;
                }
                const auto sample = pressure_lane_message(PressureProcessMessageKind::sample, lane, budget,
                                                          observed_budget_peak, slow_names, status_published, status_drops);
                if (!send_pressure_packet(channel, &sample, sizeof(sample))) { break; }
            }
        }
        PressureProcessMessage stopped;
        stopped.kind = PressureProcessMessageKind::stopped;
        stopped.observed_budget_peak = observed_budget_peak;
        stopped.budget_used = budget.used();
        const bool sent = send_pressure_packet(channel, &stopped, sizeof(stopped));
        ::close(channel);
        ::_exit(sent && stopped.budget_used == 0 ? 0 : 32);
    } catch (...) {
        PressureProcessMessage error;
        error.kind = PressureProcessMessageKind::error;
        error.error = 1;
        (void)send_pressure_packet(channel, &error, sizeof(error));
        ::close(channel);
        ::_exit(33);
    }
}

class PressureChild final {
public:
    PressureChild() = default;
    PressureChild(pid_t pid, int channel) : pid_(pid), channel_(channel) {}
    PressureChild(const PressureChild&) = delete;
    PressureChild& operator=(const PressureChild&) = delete;
    PressureChild(PressureChild&& other) noexcept
        : pid_(std::exchange(other.pid_, -1)), channel_(std::exchange(other.channel_, -1)) {}
    PressureChild& operator=(PressureChild&& other) noexcept {
        if (this != &other) {
            cleanup();
            pid_ = std::exchange(other.pid_, -1);
            channel_ = std::exchange(other.channel_, -1);
        }
        return *this;
    }
    ~PressureChild() { cleanup(); }

    [[nodiscard]] pid_t pid() const noexcept { return pid_; }
    [[nodiscard]] int channel() const noexcept { return channel_; }
    [[nodiscard]] bool valid() const noexcept { return pid_ > 0 && channel_ >= 0; }
    [[nodiscard]] std::optional<PressureProcessMessage> receive(int timeout_ms = 5000) const noexcept {
        return pressure_process_message(channel_, timeout_ms);
    }
    [[nodiscard]] std::optional<PressureProcessMessage> pump(int timeout_ms = 3000) const noexcept {
        const char command = 'p';
        if (!valid() || !send_pressure_packet(channel_, &command, sizeof(command))) { return {}; }
        return pressure_process_message(channel_, timeout_ms);
    }
    [[nodiscard]] std::optional<PressureProcessMessage> stop(int timeout_ms = 3000) noexcept {
        const char command = 'q';
        if (!valid() || !send_pressure_packet(channel_, &command, sizeof(command))) { return {}; }
        auto message = pressure_process_message(channel_, timeout_ms);
        int status{};
        pid_t waited{};
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        do {
            do { waited = ::waitpid(pid_, &status, WNOHANG); } while (waited < 0 && errno == EINTR);
            if (waited == pid_ || (waited < 0 && errno == ECHILD)) { break; }
            std::this_thread::sleep_for(10ms);
        } while (Clock::now() < deadline);
        if (waited == 0) {
            (void)::kill(pid_, SIGKILL);
            do { waited = ::waitpid(pid_, &status, 0); } while (waited < 0 && errno == EINTR);
        }
        const bool clean = waited == pid_ && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        close_channel();
        pid_ = -1;
        if (!clean || !message || message->kind != PressureProcessMessageKind::stopped) { return {}; }
        return message;
    }
private:
    void close_channel() noexcept {
        if (channel_ >= 0) { ::close(channel_); channel_ = -1; }
    }
    void cleanup() noexcept {
        if (pid_ > 0) {
            if (channel_ >= 0) {
                const char command = 'q';
                (void)send_pressure_packet(channel_, &command, sizeof(command));
                (void)pressure_process_message(channel_, 500);
            }
            int status{};
            pid_t waited{};
            for (int i = 0; i < 100; ++i) {
                do { waited = ::waitpid(pid_, &status, WNOHANG); } while (waited < 0 && errno == EINTR);
                if (waited == pid_ || (waited < 0 && errno == ECHILD)) { break; }
                std::this_thread::sleep_for(10ms);
            }
            if (waited == 0) {
                (void)::kill(pid_, SIGKILL);
                do { waited = ::waitpid(pid_, &status, 0); } while (waited < 0 && errno == EINTR);
            }
            pid_ = -1;
        }
        close_channel();
    }
    pid_t pid_{-1};
    int channel_{-1};
};

PressureChild launch_pressure_child(bool manager_family, const std::filesystem::path& directory,
    const std::filesystem::path& key_directory, const std::vector<ipc::PeerPermission>& allowed,
    const std::vector<std::string>& slow_names, std::span<const int> inherited_channels = {},
    bool indexed_warm = false, bool status_enabled = false, std::size_t frame_size = 0) {
    if (frame_size == 0) { frame_size = manager_family ? mc::reply_cap : ipc::limits::reply_bytes; }
    int channels[2]{};
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channels) != 0) {
        throw std::runtime_error("pressure_child_socketpair");
    }
    const auto child = ::fork();
    if (child < 0) {
        ::close(channels[0]); ::close(channels[1]);
        throw std::runtime_error("pressure_child_fork");
    }
    if (child == 0) {
        ::close(channels[0]);
        for (const auto descriptor : inherited_channels) { if (descriptor >= 0) { ::close(descriptor); } }
        pressure_server_process(channels[1], manager_family, indexed_warm, status_enabled,
                                directory, key_directory, allowed, slow_names, frame_size);
    }
    ::close(channels[1]);
    return PressureChild(child, channels[0]);
}

// Transport-only saturation: the credential delivery slot separately limits secret frames to one outstanding bundle.
TEST_F(ManagerConfigPressure, EightSlowPeersCanQueueMoreThanApplicationLedgerCovers) {
    auto& budget = transport::process_budget();
    ASSERT_EQ(budget.used(), 0U);
    const auto baseline_fds = fds();
    for (unsigned i = 0; i < 8; ++i) { ipc::create_lab_keypair(keys_.path, "slow" + std::to_string(i)); }

    {
        auto context = transport::shared_context();
        platform::linux::IpcEndpoint endpoint(manager_.path);
        std::vector<ipc::PeerPermission> principals;
        for (unsigned i = 0; i < 8; ++i) {
            principals.push_back({keys_.path / ("slow" + std::to_string(i) + ".public"), "slow" + std::to_string(i), true});
        }
        transport::Zap auth(*context, transport::permissions(principals), std::string_view(transport::manager_domain));
        transport::ReadListeners listener(*context, endpoint, keys_.path / "server.secret", transport::manager_domain, 4);

        std::vector<char> frame(mc::reply_cap);
        const auto size = mc::encode_into({reply_header(), mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}}},
                                          ipc::MessageKind::reply, frame);
        ASSERT_TRUE(size.successful());
        pad_metadata(frame, *size.value);
        CapLane lane{listener.query(), frame, &budget};
        std::vector<zmq::socket_t> clients;
        for (unsigned i = 0; i < 8; ++i) {
            clients.push_back(dealer(*context, manager_.path, mc::reply_cap, "slow" + std::to_string(i), 1));
        }

        std::array<bool, 8> warm_sent{}, warmed{};
        ASSERT_TRUE(until([&] {
            for (unsigned i = 0; i < clients.size(); ++i) {
                if (!warm_sent[i]) {
                    warm_sent[i] = clients[i].send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
                }
            }
            lane.pump();
            for (unsigned i = 0; i < clients.size(); ++i) {
                if (warmed[i]) { continue; }
                zmq::message_t response;
                if (clients[i].recv(response, zmq::recv_flags::dontwait)) {
                    if (bytes(response) != "ready") { throw std::runtime_error("pressure warmup payload"); }
                    warmed[i] = true;
                }
            }
            return std::all_of(warmed.begin(), warmed.end(), [](bool ready) { return ready; });
        }, 3s));
        EXPECT_EQ(lane.warm_principals.size(), 8U);

        const auto baseline_rss_kib = rss_kib();
        auto peak_rss_kib = baseline_rss_kib;
        ASSERT_TRUE(until([&] {
            for (unsigned i = 0; i < clients.size(); ++i) {
                const auto principal = "slow" + std::to_string(i);
                if (!lane.blocked_principals.contains(principal) &&
                    !lane.budget_blocked_principals.contains(principal)) {
                    (void)clients[i].send(zmq::buffer("load", 4), zmq::send_flags::dontwait);
                }
            }
            lane.pump();
            peak_rss_kib = std::max(peak_rss_kib, rss_kib());
            return std::all_of(clients.begin(), clients.end(), [&](const auto& client) {
                const auto index = static_cast<std::size_t>(&client - clients.data());
                const auto principal = "slow" + std::to_string(index);
                return lane.blocked_principals.contains(principal) ||
                    lane.budget_blocked_principals.contains(principal);
            });
        }, 3s));

        std::size_t unread_payload_bytes{};
        std::size_t min_per_route = std::numeric_limits<std::size_t>::max(), max_per_route{};
        for (const auto& [route, count] : lane.sent_by_route) {
            (void)route;
            unread_payload_bytes += count * frame.size();
            min_per_route = std::min(min_per_route, count);
            max_per_route = std::max(max_per_route, count);
        }
        EXPECT_GT(lane.sent_by_route.size(), 0U);
        EXPECT_GT(lane.budget_blocked, 0U);
        EXPECT_GT(unread_payload_bytes, budget.used());
        EXPECT_LE(budget.used(), ipc::encoded_budget_bytes - ipc::control_reserve_bytes);
        EXPECT_LE(budget.peak(), ipc::encoded_budget_bytes - ipc::control_reserve_bytes);
        rusage usage{};
        ASSERT_EQ(::getrusage(RUSAGE_SELF, &usage), 0);
        std::cout << "[MANAGER_ROUTER_QUEUE] peers=8 router_hwm=4 client_hwm=1 reply_bytes=" << frame.size()
                  << " unread_replies=" << lane.sent << " unread_payload_bytes=" << unread_payload_bytes
                  << " replies_per_route_min=" << min_per_route << " replies_per_route_max=" << max_per_route
                  << " hwm_blocked_routes=" << lane.blocked_routes.size()
                  << " budget_blocked_principals=" << lane.budget_blocked_principals.size()
                  << " app_ledger_bytes=" << budget.used()
                  << " rss_before_kib=" << baseline_rss_kib << " rss_sampled_peak_kib=" << peak_rss_kib
                  << " rss_sampled_delta_kib=" << (peak_rss_kib - baseline_rss_kib)
                  << " process_peak_rss_kib=" << usage.ru_maxrss << '\n';
    }
    EXPECT_EQ(budget.used(), 0U);
    EXPECT_TRUE(until([&] { return fds() <= baseline_fds; }));
}

TEST_F(ManagerConfigPressure, BothFamiliesAtFrameCapWithSlowReadersAndSharedBudget) {
    auto& budget = transport::process_budget();
    ASSERT_EQ(budget.used(), 0U);
    const auto baseline = fds();
    std::size_t peak_fds = baseline, manager_blocked{}, runtime_blocked{};
    std::size_t manager_sent{}, runtime_sent{}, socket_workload_peak{};
    {
        auto context = transport::shared_context();
        platform::linux::IpcEndpoint manager_endpoint(manager_.path), runtime_endpoint(runtime_.path);
        const auto allowed = transport::permissions({{keys_.path / "slow.public", "slow", true}, {keys_.path / "live.public", "live", true}});
        transport::Zap runtime_auth(*context, allowed);
        transport::Zap manager_auth(*context, allowed, std::string_view(transport::manager_domain));
        ipc::QueryServerOptions runtime_options;
        runtime_options.secret_key_file = keys_.path / "server.secret";
        runtime_options.status_enabled = false;
        transport::ReadListeners runtime_listener(*context, runtime_endpoint, runtime_options);
        transport::ReadListeners manager_listener(*context, manager_endpoint, runtime_options.secret_key_file, transport::manager_domain);

        transport::Credit manager_frame(budget, mc::reply_cap), runtime_frame(budget, ipc::limits::reply_bytes);
        ASSERT_TRUE(manager_frame && runtime_frame);
        std::vector<char> manager_bytes(mc::reply_cap), runtime_bytes(ipc::limits::reply_bytes);
        const auto manager_size = mc::encode_into({reply_header(), mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}}},
                                                  ipc::MessageKind::reply, manager_bytes);
        const auto runtime_size = ipc::encode_into({reply_header(), ipc::ServiceStatus{}}, ipc::Channel::rpc_reply, runtime_bytes);
        ASSERT_TRUE(manager_size.successful() && runtime_size.successful());
        pad_metadata(manager_bytes, *manager_size.value);
        pad_metadata(runtime_bytes, *runtime_size.value);
        CapLane manager{manager_listener.query(), manager_bytes}, runtime{runtime_listener.query(), runtime_bytes};
        std::vector<zmq::socket_t> slow_manager, slow_runtime;
        for (unsigned i = 0; i < 4; ++i) {
            slow_manager.push_back(dealer(*context, manager_.path, mc::reply_cap, "slow"));
            slow_runtime.push_back(dealer(*context, runtime_.path, ipc::limits::reply_bytes, "slow"));
        }
        auto live_manager = dealer(*context, manager_.path, mc::reply_cap, "live");
        auto live_runtime = dealer(*context, runtime_.path, ipc::limits::reply_bytes, "live");
        const auto pump = [&] {
            for (auto& socket : slow_manager) { (void)socket.send(zmq::buffer("load", 4), zmq::send_flags::dontwait); }
            for (auto& socket : slow_runtime) { (void)socket.send(zmq::buffer("load", 4), zmq::send_flags::dontwait); }
            manager.pump(); runtime.pump();
            peak_fds = std::max(peak_fds, fds());
        };
        ASSERT_TRUE(until([&] {
            pump();
            return manager.slow_routes.size() == slow_manager.size() && runtime.slow_routes.size() == slow_runtime.size() &&
                manager.blocked && runtime.blocked;
        }, 3s));
        bool manager_alive{}, runtime_alive{};
        ASSERT_TRUE(until([&] {
            if (!manager_alive) { (void)live_manager.send(zmq::buffer("live", 4), zmq::send_flags::dontwait); }
            if (!runtime_alive) { (void)live_runtime.send(zmq::buffer("live", 4), zmq::send_flags::dontwait); }
            pump();
            zmq::message_t reply;
            if (live_manager.recv(reply, zmq::recv_flags::dontwait)) { manager_alive = bytes(reply) == "live"; }
            if (live_runtime.recv(reply, zmq::recv_flags::dontwait)) { runtime_alive = bytes(reply) == "live"; }
            return manager_alive && runtime_alive;
        }));
        {
            transport::Credit receive(budget, mc::reply_cap + ipc::limits::reply_bytes);
            ASSERT_TRUE(receive);
            zmq::message_t manager_reply, runtime_reply;
            ASSERT_TRUE(until([&] { return slow_manager.front().recv(manager_reply, zmq::recv_flags::dontwait).has_value(); }));
            ASSERT_TRUE(until([&] { return slow_runtime.front().recv(runtime_reply, zmq::recv_flags::dontwait).has_value(); }));
            EXPECT_EQ(manager_reply.size(), mc::reply_cap);
            EXPECT_EQ(runtime_reply.size(), ipc::limits::reply_bytes);
            EXPECT_TRUE(mc::decode(bytes(manager_reply), ipc::MessageKind::reply,
                {mc::request_cap, mc::reply_cap}).successful());
            EXPECT_TRUE(ipc::decode(bytes(runtime_reply), ipc::Channel::rpc_reply).successful());
        }
        socket_workload_peak = budget.peak();
        const auto room = ipc::encoded_budget_bytes - ipc::control_reserve_bytes - budget.used();
        transport::Credit fill(budget, room), refused(budget, 1), control(budget, ipc::control_reserve_bytes, true);
        ASSERT_TRUE(fill);
        EXPECT_FALSE(refused);
        EXPECT_TRUE(control);
        EXPECT_EQ(budget.used(), ipc::encoded_budget_bytes);
        EXPECT_FALSE(transport::Credit(budget, 1, true));
        manager_sent = manager.sent; runtime_sent = runtime.sent;
        manager_blocked = manager.blocked; runtime_blocked = runtime.blocked;
    }
    EXPECT_EQ(budget.used(), 0U);
    EXPECT_LE(budget.peak(), ipc::encoded_budget_bytes);
    EXPECT_TRUE(until([&] { return fds() <= baseline; }));
    rusage usage{};
    ASSERT_EQ(::getrusage(RUSAGE_SELF, &usage), 0);
    std::cout << "[D4_CAP_PRESSURE] manager_bytes=" << mc::reply_cap << " runtime_bytes=" << ipc::limits::reply_bytes
              << " manager_sent=" << manager_sent << " runtime_sent=" << runtime_sent
              << " manager_blocked=" << manager_blocked << " runtime_blocked=" << runtime_blocked
              << " encoded_workload_peak=" << socket_workload_peak << " encoded_ceiling=" << budget.peak()
              << " baseline_fds=" << baseline << " peak_fds=" << peak_fds << " final_fds=" << fds()
              << " peak_rss_kib=" << usage.ru_maxrss << '\n';
}

TEST_F(ManagerConfigPressure, CombinedBudgetedRepliesKeepFastPeersResponsiveUnderPressure) {
    auto& budget = transport::process_budget();
    ASSERT_EQ(budget.used(), 0U);
    constexpr std::size_t slow_count = 7;
    const auto baseline_fds = fds();
    std::size_t baseline_rss_kib{};
    std::size_t sampled_peak_rss_kib{};
    std::size_t peak_fds = baseline_fds;
    auto next_resource_sample = Clock::now();
    std::size_t observed_budget_peak{};
    std::size_t manager_sent{}, runtime_sent{};
    std::size_t manager_budget_refused{}, runtime_budget_refused{};
    std::size_t manager_hwm_refused{}, runtime_hwm_refused{};
    std::size_t manager_unread_payload_bytes{}, runtime_unread_payload_bytes{};
    std::size_t measured_ledger_bytes{};
    bool manager_fast_alive{}, runtime_fast_alive{};
    {
        auto context = transport::shared_context();
        std::vector<ipc::PeerPermission> allowed;
        allowed.reserve(slow_count + 1);
        std::vector<std::string> slow_names;
        slow_names.reserve(slow_count);
        for (std::size_t i = 0; i < slow_count; ++i) {
            auto name = "slow" + std::to_string(i);
            ipc::create_lab_keypair(keys_.path, name);
            allowed.push_back({keys_.path / (name + ".public"), name, true});
            slow_names.push_back(std::move(name));
        }
        allowed.push_back({keys_.path / "live.public", "live", true});
        ASSERT_EQ(transport::permissions(allowed).size(), slow_count + 1);

        platform::linux::IpcEndpoint manager_endpoint(manager_.path), runtime_endpoint(runtime_.path);
        transport::Zap runtime_auth(*context, transport::permissions(allowed));
        transport::Zap manager_auth(*context, transport::permissions(allowed), std::string_view(transport::manager_domain));
        ipc::QueryServerOptions runtime_options;
        runtime_options.secret_key_file = keys_.path / "server.secret";
        runtime_options.status_enabled = false;
        transport::ReadListeners runtime_listener(*context, runtime_endpoint, runtime_options);
        transport::ReadListeners manager_listener(*context, manager_endpoint, runtime_options.secret_key_file,
                                                  transport::manager_domain);

        transport::Credit manager_frame(budget, mc::reply_cap), runtime_frame(budget, ipc::limits::reply_bytes);
        ASSERT_TRUE(manager_frame && runtime_frame);
        std::vector<char> manager_bytes(mc::reply_cap), runtime_bytes(ipc::limits::reply_bytes);
        const auto manager_size = mc::encode_into(
            {reply_header(), mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}}},
            ipc::MessageKind::reply, manager_bytes);
        const auto runtime_size = ipc::encode_into(
            {reply_header(), ipc::ServiceStatus{}}, ipc::Channel::rpc_reply, runtime_bytes);
        ASSERT_TRUE(manager_size.successful() && runtime_size.successful());
        pad_metadata(manager_bytes, *manager_size.value);
        pad_metadata(runtime_bytes, *runtime_size.value);
        observed_budget_peak = budget.used();
        CapLane manager{manager_listener.query(), manager_bytes, &budget, &observed_budget_peak};
        CapLane runtime{runtime_listener.query(), runtime_bytes, &budget, &observed_budget_peak};

        std::vector<zmq::socket_t> slow_manager, slow_runtime;
        slow_manager.reserve(slow_count);
        slow_runtime.reserve(slow_count);
        for (const auto& name : slow_names) {
            slow_manager.push_back(dealer(*context, manager_.path, mc::reply_cap, name, 1));
            slow_runtime.push_back(dealer(*context, runtime_.path, ipc::limits::reply_bytes, name, 1));
        }
        auto live_manager = dealer(*context, manager_.path, mc::reply_cap, "live", 1);
        auto live_runtime = dealer(*context, runtime_.path, ipc::limits::reply_bytes, "live", 1);

        std::vector<bool> manager_warm_sent(slow_count), runtime_warm_sent(slow_count);
        std::vector<bool> manager_warm_received(slow_count), runtime_warm_received(slow_count);
        bool manager_first = true;
        const auto pump_both = [&] {
            if (manager_first) { manager.pump(); runtime.pump(); }
            else { runtime.pump(); manager.pump(); }
            manager_first = !manager_first;
            const auto now = Clock::now();
            if (now >= next_resource_sample) {
                peak_fds = std::max(peak_fds, fds());
                sampled_peak_rss_kib = std::max(sampled_peak_rss_kib, rss_kib());
                next_resource_sample = now + 10ms;
            }
        };
        ASSERT_TRUE(until([&] {
            for (std::size_t i = 0; i < slow_count; ++i) {
                if (!manager_warm_sent[i]) {
                    manager_warm_sent[i] = slow_manager[i].send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
                }
                if (!runtime_warm_sent[i]) {
                    runtime_warm_sent[i] = slow_runtime[i].send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
                }
            }
            pump_both();
            for (std::size_t i = 0; i < slow_count; ++i) {
                zmq::message_t reply;
                if (!manager_warm_received[i] && slow_manager[i].recv(reply, zmq::recv_flags::dontwait)) {
                    EXPECT_EQ(bytes(reply), "ready");
                    manager_warm_received[i] = true;
                }
                if (!runtime_warm_received[i] && slow_runtime[i].recv(reply, zmq::recv_flags::dontwait)) {
                    EXPECT_EQ(bytes(reply), "ready");
                    runtime_warm_received[i] = true;
                }
            }
            return manager.warm_principals.size() == slow_count && runtime.warm_principals.size() == slow_count &&
                std::all_of(manager_warm_received.begin(), manager_warm_received.end(), [](bool ready) { return ready; }) &&
                std::all_of(runtime_warm_received.begin(), runtime_warm_received.end(), [](bool ready) { return ready; });
        }, 5s));
        baseline_rss_kib = rss_kib();
        sampled_peak_rss_kib = baseline_rss_kib;
        next_resource_sample = Clock::now();

        const auto decided = [&](const CapLane& lane, const std::string& name) {
            return lane.blocked_principals.contains(name) || lane.budget_blocked_principals.contains(name);
        };
        const auto all_slow_decided = [&](const CapLane& lane) {
            return std::all_of(slow_names.begin(), slow_names.end(), [&](const auto& name) { return decided(lane, name); });
        };
        const auto send_load = [&](auto& clients, const CapLane& lane) {
            for (std::size_t i = 0; i < slow_count; ++i) {
                if (!decided(lane, slow_names[i])) {
                    (void)clients[i].send(zmq::buffer("load", 4), zmq::send_flags::dontwait);
                }
            }
        };
        bool manager_fast_sent{}, runtime_fast_sent{};
        ASSERT_TRUE(until([&] {
            send_load(slow_manager, manager);
            send_load(slow_runtime, runtime);
            const bool manager_under_pressure = !manager.blocked_principals.empty() || !manager.budget_blocked_principals.empty();
            const bool runtime_under_pressure = !runtime.blocked_principals.empty() || !runtime.budget_blocked_principals.empty();
            if (manager_under_pressure && !manager_fast_sent) {
                manager_fast_sent = live_manager.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
            }
            if (runtime_under_pressure && !runtime_fast_sent) {
                runtime_fast_sent = live_runtime.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
            }
            pump_both();
            zmq::message_t reply;
            if (!manager_fast_alive && live_manager.recv(reply, zmq::recv_flags::dontwait)) {
                manager_fast_alive = bytes(reply) == "live";
            }
            if (!runtime_fast_alive && live_runtime.recv(reply, zmq::recv_flags::dontwait)) {
                runtime_fast_alive = bytes(reply) == "live";
            }
            return all_slow_decided(manager) && all_slow_decided(runtime) && manager_fast_alive && runtime_fast_alive;
        }, 8s));

        EXPECT_EQ(manager.slow_routes.size(), slow_count);
        EXPECT_EQ(runtime.slow_routes.size(), slow_count);
        EXPECT_GT(manager.sent + runtime.sent, 0U);
        EXPECT_TRUE(manager_fast_alive);
        EXPECT_TRUE(runtime_fast_alive);
        manager_sent = manager.sent;
        runtime_sent = runtime.sent;
        manager_budget_refused = manager.budget_blocked_principals.size();
        runtime_budget_refused = runtime.budget_blocked_principals.size();
        manager_hwm_refused = manager.blocked_principals.size();
        runtime_hwm_refused = runtime.blocked_principals.size();
        manager_unread_payload_bytes = manager.sent * mc::reply_cap;
        runtime_unread_payload_bytes = runtime.sent * ipc::limits::reply_bytes;
        measured_ledger_bytes = observed_budget_peak;
    }

    EXPECT_TRUE(manager_fast_alive);
    EXPECT_TRUE(runtime_fast_alive);
    EXPECT_EQ(budget.used(), 0U);
    EXPECT_LE(measured_ledger_bytes, ipc::encoded_budget_bytes);
    EXPECT_TRUE(until([&] { return fds() <= baseline_fds; }));
    rusage usage{};
    ASSERT_EQ(::getrusage(RUSAGE_SELF, &usage), 0);
    std::cout << "[COMBINED_BUDGETED_PRESSURE] slow_peers_per_family=" << slow_count
              << " principals_per_family=" << (slow_count + 1)
              << " manager_sent=" << manager_sent << " manager_unread_payload_bytes=" << manager_unread_payload_bytes
              << " manager_budget_refused_principals=" << manager_budget_refused
              << " manager_hwm_refused_principals=" << manager_hwm_refused
              << " runtime_sent=" << runtime_sent << " runtime_unread_payload_bytes=" << runtime_unread_payload_bytes
              << " runtime_budget_refused_principals=" << runtime_budget_refused
              << " runtime_hwm_refused_principals=" << runtime_hwm_refused
              << " app_ledger_peak_bytes=" << measured_ledger_bytes
              << " app_ledger_ceiling_bytes=" << ipc::encoded_budget_bytes
              << " rss_baseline_kib=" << baseline_rss_kib << " rss_sampled_peak_kib=" << sampled_peak_rss_kib
              << " rss_sampled_delta_kib=" << (sampled_peak_rss_kib - baseline_rss_kib)
              << " process_lifetime_peak_rss_kib=" << usage.ru_maxrss
              << " baseline_fds=" << baseline_fds << " peak_fds=" << peak_fds << " final_fds=" << fds() << '\n';
}

TEST_F(ManagerConfigPressure, SeparateProcessesUseIndependentLedgersAndStayResponsive) {
    constexpr std::size_t slow_count = 7;
    constexpr std::uint64_t all_slow_mask = (std::uint64_t{1} << slow_count) - 1;
    const auto baseline_parent_fds = fds();
    std::vector<std::string> slow_names;
    std::vector<ipc::PeerPermission> allowed;
    slow_names.reserve(slow_count);
    allowed.reserve(slow_count + 1);
    for (std::size_t i = 0; i < slow_count; ++i) {
        auto name = "slow" + std::to_string(i);
        ipc::create_lab_keypair(keys_.path, name);
        allowed.push_back({keys_.path / (name + ".public"), name, true});
        slow_names.push_back(std::move(name));
    }
    allowed.push_back({keys_.path / "live.public", "live", true});

    PressureChild manager_process, runtime_process;
    try {
        manager_process = launch_pressure_child(true, manager_.path, keys_.path, allowed, slow_names);
        const std::array inherited{manager_process.channel()};
        runtime_process = launch_pressure_child(false, runtime_.path, keys_.path, allowed, slow_names, inherited);
    } catch (const std::exception& error) {
        FAIL() << "could not start pressure server processes: " << error.what();
        return;
    }
    ASSERT_TRUE(manager_process.valid());
    ASSERT_TRUE(runtime_process.valid());
    const auto manager_pid = manager_process.pid();
    const auto runtime_pid = runtime_process.pid();
    const auto manager_ready = manager_process.receive();
    const auto runtime_ready = runtime_process.receive();
    ASSERT_TRUE(manager_ready.has_value());
    ASSERT_TRUE(runtime_ready.has_value());
    ASSERT_EQ(manager_ready->kind, PressureProcessMessageKind::ready);
    ASSERT_EQ(runtime_ready->kind, PressureProcessMessageKind::ready);
    ASSERT_EQ(manager_ready->budget_used, mc::reply_cap);
    ASSERT_EQ(runtime_ready->budget_used, ipc::limits::reply_bytes);

    struct ProcessMemory {
        std::size_t baseline_rss{}, sampled_peak_rss{}, baseline_vmhwm{}, sampled_peak_vmhwm{};
        std::size_t baseline_fds{}, sampled_peak_fds{};
    } manager_memory, runtime_memory;
    std::optional<CgroupMemorySample> cgroup_baseline;
    std::uint64_t cgroup_peak_bytes{};
    std::string cgroup_scope;
    std::optional<UnixSocketMemorySample> socket_memory;
    std::uint64_t manager_unread_bytes{}, runtime_unread_bytes{};
    std::uint64_t manager_ledger_peak{}, runtime_ledger_peak{};
    std::uint64_t manager_sent{}, runtime_sent{};
    std::uint64_t manager_budget_refused{}, runtime_budget_refused{};
    std::uint64_t manager_hwm_refused{}, runtime_hwm_refused{};
    bool manager_fast_alive{}, runtime_fast_alive{};
    bool child_failed{};
    std::size_t parent_peak_fds = baseline_parent_fds;
    auto context = transport::shared_context();
    std::vector<zmq::socket_t> slow_manager, slow_runtime;
    slow_manager.reserve(slow_count);
    slow_runtime.reserve(slow_count);
    for (const auto& name : slow_names) {
        slow_manager.push_back(dealer(*context, manager_.path, mc::reply_cap, name, 1));
        slow_runtime.push_back(dealer(*context, runtime_.path, ipc::limits::reply_bytes, name, 1));
    }
    auto live_manager = dealer(*context, manager_.path, mc::reply_cap, "live", 1);
    auto live_runtime = dealer(*context, runtime_.path, ipc::limits::reply_bytes, "live", 1);

    std::vector<bool> manager_warm_sent(slow_count), runtime_warm_sent(slow_count);
    std::vector<bool> manager_warm_received(slow_count), runtime_warm_received(slow_count);
    auto manager_metrics = *manager_ready;
    auto runtime_metrics = *runtime_ready;
    bool manager_first = true;
    const auto sample_process = [&](PressureChild& process, ProcessMemory& memory) {
        try {
            memory.sampled_peak_rss = std::max(memory.sampled_peak_rss, process_rss_kib(process.pid()));
            memory.sampled_peak_vmhwm = std::max(memory.sampled_peak_vmhwm,
                                                  process_status_kib(process.pid(), "VmHWM:"));
            memory.sampled_peak_fds = std::max(memory.sampled_peak_fds, process_fds(process.pid()));
            parent_peak_fds = std::max(parent_peak_fds, fds());
            if (const auto cgroup = cgroup_memory_current(::getpid())) {
                if (cgroup_scope.empty()) { cgroup_scope = cgroup->path; }
                if (cgroup->path == cgroup_scope) { cgroup_peak_bytes = std::max(cgroup_peak_bytes, cgroup->bytes); }
            }
        } catch (...) { child_failed = true; }
    };
    const auto pump_both = [&] {
        const auto pump_one = [&](PressureChild& process, PressureProcessMessage& metrics) {
            const auto next = process.pump();
            if (!next || next->kind != PressureProcessMessageKind::sample) {
                child_failed = true;
                return;
            }
            metrics = *next;
        };
        if (manager_first) {
            pump_one(manager_process, manager_metrics);
            pump_one(runtime_process, runtime_metrics);
        } else {
            pump_one(runtime_process, runtime_metrics);
            pump_one(manager_process, manager_metrics);
        }
        manager_first = !manager_first;
    };
    ASSERT_TRUE(until([&] {
        for (std::size_t i = 0; i < slow_count; ++i) {
            if (!manager_warm_sent[i]) {
                manager_warm_sent[i] = slow_manager[i].send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
            }
            if (!runtime_warm_sent[i]) {
                runtime_warm_sent[i] = slow_runtime[i].send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
            }
        }
        pump_both();
        if (child_failed) { return true; }
        for (std::size_t i = 0; i < slow_count; ++i) {
            zmq::message_t reply;
            if (!manager_warm_received[i] && slow_manager[i].recv(reply, zmq::recv_flags::dontwait)) {
                if (bytes(reply) != "ready") { child_failed = true; }
                manager_warm_received[i] = true;
            }
            if (!runtime_warm_received[i] && slow_runtime[i].recv(reply, zmq::recv_flags::dontwait)) {
                if (bytes(reply) != "ready") { child_failed = true; }
                runtime_warm_received[i] = true;
            }
        }
        return child_failed || (manager_metrics.warm_count == slow_count && runtime_metrics.warm_count == slow_count &&
            std::all_of(manager_warm_received.begin(), manager_warm_received.end(), [](bool ready) { return ready; }) &&
            std::all_of(runtime_warm_received.begin(), runtime_warm_received.end(), [](bool ready) { return ready; }));
    }, 5s));
    ASSERT_FALSE(child_failed);

    const auto manager_baseline_rss = process_rss_kib(manager_process.pid());
    const auto runtime_baseline_rss = process_rss_kib(runtime_process.pid());
    manager_memory = {manager_baseline_rss, manager_baseline_rss,
        process_status_kib(manager_process.pid(), "VmHWM:"), process_status_kib(manager_process.pid(), "VmHWM:"),
        process_fds(manager_process.pid()), process_fds(manager_process.pid())};
    runtime_memory = {runtime_baseline_rss, runtime_baseline_rss,
        process_status_kib(runtime_process.pid(), "VmHWM:"), process_status_kib(runtime_process.pid(), "VmHWM:"),
        process_fds(runtime_process.pid()), process_fds(runtime_process.pid())};
    cgroup_baseline = cgroup_memory_current(::getpid());
    if (cgroup_baseline) {
        cgroup_scope = cgroup_baseline->path;
        cgroup_peak_bytes = cgroup_baseline->bytes;
    }
    auto next_sample = Clock::now();
    bool manager_fast_sent{}, runtime_fast_sent{};
    const auto budget_mask = [](const PressureProcessMessage& message) { return message.budget_mask; };
    const auto hwm_mask = [](const PressureProcessMessage& message) { return message.hwm_mask; };
    const auto is_decided = [&](const PressureProcessMessage& message, std::size_t i) {
        const auto bit = std::uint64_t{1} << i;
        return ((budget_mask(message) | hwm_mask(message)) & bit) != 0;
    };
    const auto send_load = [&](auto& clients, const PressureProcessMessage& message) {
        for (std::size_t i = 0; i < slow_count; ++i) {
            if (!is_decided(message, i)) { (void)clients[i].send(zmq::buffer("load", 4), zmq::send_flags::dontwait); }
        }
    };
    ASSERT_TRUE(until([&] {
        send_load(slow_manager, manager_metrics);
        send_load(slow_runtime, runtime_metrics);
        if ((manager_metrics.budget_mask | manager_metrics.hwm_mask) && !manager_fast_sent) {
            manager_fast_sent = live_manager.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
        }
        if ((runtime_metrics.budget_mask | runtime_metrics.hwm_mask) && !runtime_fast_sent) {
            runtime_fast_sent = live_runtime.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
        }
        pump_both();
        if (child_failed) { return true; }
        zmq::message_t reply;
        if (!manager_fast_alive && live_manager.recv(reply, zmq::recv_flags::dontwait)) {
            manager_fast_alive = bytes(reply) == "live";
        }
        if (!runtime_fast_alive && live_runtime.recv(reply, zmq::recv_flags::dontwait)) {
            runtime_fast_alive = bytes(reply) == "live";
        }
        if (Clock::now() >= next_sample) {
            sample_process(manager_process, manager_memory);
            sample_process(runtime_process, runtime_memory);
            next_sample = Clock::now() + 10ms;
        }
        return child_failed || (((manager_metrics.budget_mask | manager_metrics.hwm_mask) & all_slow_mask) == all_slow_mask &&
            ((runtime_metrics.budget_mask | runtime_metrics.hwm_mask) & all_slow_mask) == all_slow_mask &&
            manager_fast_alive && runtime_fast_alive);
    }, 8s));
    ASSERT_FALSE(child_failed);
    EXPECT_EQ((manager_metrics.budget_mask | manager_metrics.hwm_mask) & all_slow_mask, all_slow_mask);
    EXPECT_EQ((runtime_metrics.budget_mask | runtime_metrics.hwm_mask) & all_slow_mask, all_slow_mask);
    EXPECT_EQ(manager_metrics.routes, slow_count);
    EXPECT_EQ(runtime_metrics.routes, slow_count);
    EXPECT_GT(manager_metrics.sent, 0U);
    EXPECT_GT(runtime_metrics.sent, 0U);
    EXPECT_TRUE(manager_fast_alive);
    EXPECT_TRUE(runtime_fast_alive);

    manager_sent = manager_metrics.sent;
    runtime_sent = runtime_metrics.sent;
    manager_unread_bytes = manager_sent * mc::reply_cap;
    runtime_unread_bytes = runtime_sent * ipc::limits::reply_bytes;
    manager_ledger_peak = manager_metrics.observed_budget_peak;
    runtime_ledger_peak = runtime_metrics.observed_budget_peak;
    manager_budget_refused = static_cast<std::uint64_t>(std::popcount(manager_metrics.budget_mask));
    runtime_budget_refused = static_cast<std::uint64_t>(std::popcount(runtime_metrics.budget_mask));
    manager_hwm_refused = static_cast<std::uint64_t>(std::popcount(manager_metrics.hwm_mask));
    runtime_hwm_refused = static_cast<std::uint64_t>(std::popcount(runtime_metrics.hwm_mask));
    socket_memory = ss_unix_socket_memory(manager_.path / "query.sock", runtime_.path / "query.sock");

    const auto manager_stopped = manager_process.stop();
    const auto runtime_stopped = runtime_process.stop();
    ASSERT_TRUE(manager_stopped.has_value());
    ASSERT_TRUE(runtime_stopped.has_value());
    EXPECT_EQ(manager_stopped->budget_used, 0U);
    EXPECT_EQ(runtime_stopped->budget_used, 0U);
    EXPECT_LE(manager_ledger_peak, ipc::encoded_budget_bytes);
    EXPECT_LE(runtime_ledger_peak, ipc::encoded_budget_bytes);
    EXPECT_TRUE(manager_fast_alive);
    EXPECT_TRUE(runtime_fast_alive);

    live_manager.close();
    live_runtime.close();
    for (auto& socket : slow_manager) { socket.close(); }
    for (auto& socket : slow_runtime) { socket.close(); }
    context.reset();
    EXPECT_TRUE(until([&] { return fds() <= baseline_parent_fds; }));

    std::cout << "[MULTIPROCESS_BUDGETED_PRESSURE] slow_peers_per_family=" << slow_count
              << " principals_per_family=" << (slow_count + 1)
              << " manager_pid=" << manager_pid << " manager_sent=" << manager_sent
              << " manager_unread_payload_bytes=" << manager_unread_bytes
              << " manager_ledger_peak_bytes=" << manager_ledger_peak
              << " manager_budget_refused_principals=" << manager_budget_refused
              << " manager_hwm_refused_principals=" << manager_hwm_refused
              << " manager_rss_baseline_kib=" << manager_memory.baseline_rss
              << " manager_rss_sampled_peak_kib=" << manager_memory.sampled_peak_rss
              << " manager_vmhwm_peak_kib=" << manager_memory.sampled_peak_vmhwm
              << " manager_fd_baseline=" << manager_memory.baseline_fds
              << " manager_fd_peak=" << manager_memory.sampled_peak_fds
              << " runtime_pid=" << runtime_pid << " runtime_sent=" << runtime_sent
              << " runtime_unread_payload_bytes=" << runtime_unread_bytes
              << " runtime_ledger_peak_bytes=" << runtime_ledger_peak
              << " runtime_budget_refused_principals=" << runtime_budget_refused
              << " runtime_hwm_refused_principals=" << runtime_hwm_refused
              << " runtime_rss_baseline_kib=" << runtime_memory.baseline_rss
              << " runtime_rss_sampled_peak_kib=" << runtime_memory.sampled_peak_rss
              << " runtime_vmhwm_peak_kib=" << runtime_memory.sampled_peak_vmhwm
              << " runtime_fd_baseline=" << runtime_memory.baseline_fds
              << " runtime_fd_peak=" << runtime_memory.sampled_peak_fds
              << " cgroup_scope=" << (cgroup_scope.empty() ? "unavailable" : cgroup_scope)
              << " cgroup_baseline_bytes=" << (cgroup_baseline ? cgroup_baseline->bytes : 0U)
              << " cgroup_sampled_peak_bytes=" << cgroup_peak_bytes;
    if (socket_memory) {
        std::cout << " ss_endpoint_rows=" << socket_memory->rows
                  << " ss_receive_queue_bytes=" << socket_memory->receive_queue_bytes
                  << " ss_transmit_queue_bytes=" << socket_memory->transmit_queue_bytes
                  << " ss_write_allocated_bytes=" << socket_memory->write_allocated_bytes;
    } else {
        std::cout << " ss_socket_memory=unavailable";
    }
    std::cout << " parent_fd_baseline=" << baseline_parent_fds << " parent_fd_peak=" << parent_peak_fds
              << " parent_fd_final=" << fds() << '\n';
}

void ManagerConfigPressure::check_route_pressure(ipc::ResourceProfile profile) {
    const bool low_memory = profile == ipc::ResourceProfile::low_memory_256_mib;
    constexpr std::size_t slow_principals = 7;
    constexpr std::size_t manager_routes = slow_principals + 1;
    const std::size_t runtime_principals = low_memory ? ipc::low_memory::runtime_principals : manager_routes;
    const std::size_t runtime_sessions_per_principal = low_memory ? ipc::low_memory::sessions_per_principal : 4;
    const auto runtime_routes = runtime_principals * runtime_sessions_per_principal;
    const auto manager_frame_size = low_memory ? ipc::low_memory::regular_reply_bytes : mc::reply_cap;
    const auto runtime_frame_size = low_memory ? ipc::low_memory::regular_reply_bytes : ipc::limits::reply_bytes;
    ASSERT_LT(runtime_routes, std::numeric_limits<std::uint64_t>::digits);

    const auto baseline_parent_fds = fds();
    std::vector<std::string> slow_names;
    std::vector<ipc::PeerPermission> allowed;
    slow_names.reserve(slow_principals);
    allowed.reserve(slow_principals + 1);
    for (std::size_t i = 0; i < slow_principals; ++i) {
        auto name = "slow" + std::to_string(i);
        ipc::create_lab_keypair(keys_.path, name);
        allowed.push_back({keys_.path / (name + ".public"), name, true});
        slow_names.push_back(std::move(name));
    }
    allowed.push_back({keys_.path / "live.public", "live", true});
    const std::vector<std::string> runtime_slow_names(slow_names.begin(),
        std::next(slow_names.begin(), static_cast<std::ptrdiff_t>(runtime_principals - 1)));
    std::vector<ipc::PeerPermission> runtime_allowed(allowed.begin(),
        std::next(allowed.begin(), static_cast<std::ptrdiff_t>(runtime_principals - 1)));
    runtime_allowed.push_back(allowed.back());

    PressureChild manager_process, runtime_process;
    try {
        manager_process = launch_pressure_child(true, manager_.path, keys_.path, allowed, slow_names,
            {}, true, false, manager_frame_size);
        const std::array inherited{manager_process.channel()};
        runtime_process = launch_pressure_child(false, runtime_.path, keys_.path, runtime_allowed, runtime_slow_names,
            inherited, true, false, runtime_frame_size);
    } catch (const std::exception& error) {
        FAIL() << "could not start max-route pressure processes: " << error.what();
        return;
    }
    ASSERT_TRUE(manager_process.valid());
    ASSERT_TRUE(runtime_process.valid());
    auto manager_metrics = manager_process.receive();
    auto runtime_metrics = runtime_process.receive();
    ASSERT_TRUE(manager_metrics.has_value());
    ASSERT_TRUE(runtime_metrics.has_value());
    ASSERT_EQ(manager_metrics->kind, PressureProcessMessageKind::ready);
    ASSERT_EQ(runtime_metrics->kind, PressureProcessMessageKind::ready);
    ASSERT_EQ(manager_metrics->budget_used, manager_frame_size);
    ASSERT_EQ(runtime_metrics->budget_used, runtime_frame_size);

    struct RouteClient {
        zmq::socket_t socket;
        std::string principal;
        bool slow{};
        bool warm_sent{};
        std::optional<std::size_t> route_index;
    };
    auto context = transport::shared_context();
    std::vector<RouteClient> manager_clients, runtime_clients;
    manager_clients.reserve(manager_routes);
    runtime_clients.reserve(runtime_routes);
    const int slow_hwm = low_memory ? 4 : 1;
    for (const auto& name : slow_names) {
        manager_clients.push_back({dealer(*context, manager_.path, manager_frame_size, name, slow_hwm), name, true, false, {}});
    }
    for (const auto& name : runtime_slow_names) {
        for (std::size_t session = 0; session < runtime_sessions_per_principal; ++session) {
            runtime_clients.push_back({dealer(*context, runtime_.path, runtime_frame_size, name, slow_hwm), name, true, false, {}});
        }
    }
    manager_clients.push_back({dealer(*context, manager_.path, manager_frame_size, "live", slow_hwm), "live", false, false, {}});
    for (std::size_t session = 0; session < runtime_sessions_per_principal; ++session) {
        runtime_clients.push_back({dealer(*context, runtime_.path, runtime_frame_size, "live", slow_hwm), "live", false, false, {}});
    }
    ASSERT_EQ(manager_clients.size(), manager_routes);
    ASSERT_EQ(runtime_clients.size(), runtime_routes);

    bool child_failed{};
    bool manager_first = true;
    const auto pump_both = [&] {
        const auto pump_one = [&](PressureChild& process, std::optional<PressureProcessMessage>& metrics) {
            const auto next = process.pump();
            if (!next || next->kind != PressureProcessMessageKind::sample) { child_failed = true; }
            else { metrics = *next; }
        };
        if (manager_first) { pump_one(manager_process, manager_metrics); pump_one(runtime_process, runtime_metrics); }
        else { pump_one(runtime_process, runtime_metrics); pump_one(manager_process, manager_metrics); }
        manager_first = !manager_first;
    };
    std::set<std::size_t> manager_indices_seen, runtime_indices_seen;
    const auto receive_warm_indices = [&](auto& clients, std::set<std::size_t>& indices) {
        for (auto& client : clients) {
            zmq::message_t reply;
            if (client.socket.recv(reply, zmq::recv_flags::dontwait)) {
                if (reply.size() != sizeof(std::uint64_t)) { child_failed = true; continue; }
                std::uint64_t index{};
                std::memcpy(&index, reply.data(), sizeof(index));
                if (index >= clients.size() || !indices.emplace(static_cast<std::size_t>(index)).second) {
                    child_failed = true;
                    continue;
                }
                client.route_index = static_cast<std::size_t>(index);
            }
        }
    };
    ASSERT_TRUE(until([&] {
        const auto send_warm = [](auto& clients) {
            for (auto& client : clients) {
                if (!client.warm_sent) {
                    client.warm_sent = client.socket.send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
                }
            }
        };
        send_warm(manager_clients);
        send_warm(runtime_clients);
        pump_both();
        receive_warm_indices(manager_clients, manager_indices_seen);
        receive_warm_indices(runtime_clients, runtime_indices_seen);
        if (child_failed) { return true; }
        const auto all_warm = [](const auto& clients) {
            return std::all_of(clients.begin(), clients.end(), [](const auto& client) {
                return client.warm_sent && client.route_index.has_value();
            });
        };
        return all_warm(manager_clients) && all_warm(runtime_clients) &&
            manager_metrics->routes == manager_routes && runtime_metrics->routes == runtime_routes &&
            manager_metrics->warm_count == manager_routes && runtime_metrics->warm_count == runtime_principals;
    }, 8s));
    ASSERT_FALSE(child_failed);

    const auto manager_pid = manager_process.pid();
    const auto runtime_pid = runtime_process.pid();
    struct ProcessSamples {
        std::size_t rss_baseline{}, rss_peak{}, vmhwm_peak{}, fds_baseline{}, fds_peak{};
    } manager_memory, runtime_memory;
    const auto initialize_samples = [](pid_t pid, ProcessSamples& samples) {
        samples.rss_baseline = samples.rss_peak = process_rss_kib(pid);
        samples.vmhwm_peak = process_status_kib(pid, "VmHWM:");
        samples.fds_baseline = samples.fds_peak = process_fds(pid);
    };
    initialize_samples(manager_pid, manager_memory);
    initialize_samples(runtime_pid, runtime_memory);
    const auto cgroup_baseline = cgroup_memory_current(::getpid());
    auto cgroup_peak = cgroup_baseline ? cgroup_baseline->bytes : 0;
    const auto cgroup_scope = cgroup_baseline ? cgroup_baseline->path : std::string{};
    std::size_t parent_peak_fds = fds();
    auto next_sample = Clock::now();
    const auto sample_process = [&](pid_t pid, ProcessSamples& samples) {
        samples.rss_peak = std::max(samples.rss_peak, process_rss_kib(pid));
        samples.vmhwm_peak = std::max(samples.vmhwm_peak, process_status_kib(pid, "VmHWM:"));
        samples.fds_peak = std::max(samples.fds_peak, process_fds(pid));
        parent_peak_fds = std::max(parent_peak_fds, fds());
        if (const auto current = cgroup_memory_current(::getpid()); current && current->path == cgroup_scope) {
            cgroup_peak = std::max(cgroup_peak, current->bytes);
        }
    };
    const auto route_is_decided = [](const PressureProcessMessage& metrics, std::size_t index) {
        const auto bit = std::uint64_t{1} << index;
        return ((metrics.budget_route_mask | metrics.hwm_route_mask) & bit) != 0;
    };
    const auto slow_route_mask = [](const auto& clients) {
        std::uint64_t mask{};
        for (const auto& client : clients) {
            if (client.slow && client.route_index) { mask |= std::uint64_t{1} << *client.route_index; }
        }
        return mask;
    };
    const auto manager_slow_mask = slow_route_mask(manager_clients);
    const auto runtime_slow_mask = slow_route_mask(runtime_clients);
    bool manager_fast_sent{}, runtime_fast_sent{};
    bool manager_fast_alive{}, runtime_fast_alive{};
    const auto send_slow_loads = [&](auto& clients, const PressureProcessMessage& metrics) {
        for (auto& client : clients) {
            if (client.slow && client.route_index && !route_is_decided(metrics, *client.route_index)) {
                (void)client.socket.send(zmq::buffer("load", 4), zmq::send_flags::dontwait);
            }
        }
    };
    const auto manager_fast = std::find_if(manager_clients.begin(), manager_clients.end(), [](const auto& client) { return !client.slow; });
    const auto runtime_fast = std::find_if(runtime_clients.begin(), runtime_clients.end(), [](const auto& client) { return !client.slow; });
    ASSERT_NE(manager_fast, manager_clients.end());
    ASSERT_NE(runtime_fast, runtime_clients.end());
    ASSERT_TRUE(until([&] {
        send_slow_loads(manager_clients, *manager_metrics);
        send_slow_loads(runtime_clients, *runtime_metrics);
        if ((manager_metrics->budget_route_mask | manager_metrics->hwm_route_mask) && !manager_fast_sent) {
            manager_fast_sent = manager_fast->socket.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
        }
        if ((runtime_metrics->budget_route_mask | runtime_metrics->hwm_route_mask) && !runtime_fast_sent) {
            runtime_fast_sent = runtime_fast->socket.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
        }
        pump_both();
        if (child_failed) { return true; }
        zmq::message_t reply;
        if (!manager_fast_alive && manager_fast->socket.recv(reply, zmq::recv_flags::dontwait)) {
            manager_fast_alive = bytes(reply) == "live";
        }
        if (!runtime_fast_alive && runtime_fast->socket.recv(reply, zmq::recv_flags::dontwait)) {
            runtime_fast_alive = bytes(reply) == "live";
        }
        if (Clock::now() >= next_sample) {
            try { sample_process(manager_pid, manager_memory); sample_process(runtime_pid, runtime_memory); }
            catch (...) { child_failed = true; }
            next_sample = Clock::now() + 10ms;
        }
        return child_failed ||
            (((manager_metrics->budget_route_mask | manager_metrics->hwm_route_mask) & manager_slow_mask) == manager_slow_mask &&
             ((runtime_metrics->budget_route_mask | runtime_metrics->hwm_route_mask) & runtime_slow_mask) == runtime_slow_mask &&
             manager_fast_alive && runtime_fast_alive);
    }, 12s));
    ASSERT_FALSE(child_failed);
    EXPECT_EQ(manager_metrics->routes, manager_routes);
    EXPECT_EQ(runtime_metrics->routes, runtime_routes);
    EXPECT_EQ((manager_metrics->budget_route_mask | manager_metrics->hwm_route_mask) & manager_slow_mask, manager_slow_mask);
    EXPECT_EQ((runtime_metrics->budget_route_mask | runtime_metrics->hwm_route_mask) & runtime_slow_mask, runtime_slow_mask);
    EXPECT_GT(manager_metrics->sent, 0U);
    EXPECT_GT(runtime_metrics->sent, 0U);
    EXPECT_TRUE(manager_fast_alive);
    EXPECT_TRUE(runtime_fast_alive);
    const auto manager_sent = manager_metrics->sent;
    const auto runtime_sent = runtime_metrics->sent;
    const auto manager_unread = manager_sent * manager_frame_size;
    const auto runtime_unread = runtime_sent * runtime_frame_size;
    if (low_memory) { EXPECT_LE(manager_unread + runtime_unread, 16U * 1024U * 1024U); }
    const auto manager_budget_routes = static_cast<std::size_t>(std::popcount(manager_metrics->budget_route_mask & manager_slow_mask));
    const auto runtime_budget_routes = static_cast<std::size_t>(std::popcount(runtime_metrics->budget_route_mask & runtime_slow_mask));
    const auto manager_hwm_routes = static_cast<std::size_t>(std::popcount(manager_metrics->hwm_route_mask & manager_slow_mask));
    const auto runtime_hwm_routes = static_cast<std::size_t>(std::popcount(runtime_metrics->hwm_route_mask & runtime_slow_mask));
    const auto socket_memory = ss_unix_socket_memory(manager_.path / "query.sock", runtime_.path / "query.sock");

    const auto manager_stopped = manager_process.stop();
    const auto runtime_stopped = runtime_process.stop();
    ASSERT_TRUE(manager_stopped.has_value());
    ASSERT_TRUE(runtime_stopped.has_value());
    EXPECT_EQ(manager_stopped->budget_used, 0U);
    EXPECT_EQ(runtime_stopped->budget_used, 0U);
    EXPECT_LE(manager_metrics->observed_budget_peak, ipc::encoded_budget_bytes);
    EXPECT_LE(runtime_metrics->observed_budget_peak, ipc::encoded_budget_bytes);

    for (auto& client : manager_clients) { client.socket.close(); }
    for (auto& client : runtime_clients) { client.socket.close(); }
    manager_clients.clear();
    runtime_clients.clear();
    context.reset();
    EXPECT_TRUE(until([&] { return fds() <= baseline_parent_fds; }));

    std::cout << (low_memory ? "[CP03F_ROUTE_PRESSURE]" : "[MAX_ROUTE_BUDGETED_PRESSURE]")
              << " manager_routes=" << manager_routes
              << " manager_sent=" << manager_sent << " manager_unread_payload_bytes=" << manager_unread
              << " manager_ledger_peak_bytes=" << manager_metrics->observed_budget_peak
              << " manager_budget_refused_slow_routes=" << manager_budget_routes
              << " manager_hwm_refused_slow_routes=" << manager_hwm_routes
              << " manager_rss_baseline_kib=" << manager_memory.rss_baseline
              << " manager_rss_sampled_peak_kib=" << manager_memory.rss_peak
              << " manager_vmhwm_peak_kib=" << manager_memory.vmhwm_peak
              << " manager_fd_baseline=" << manager_memory.fds_baseline
              << " manager_fd_peak=" << manager_memory.fds_peak
              << " runtime_routes=" << runtime_routes << " runtime_sent=" << runtime_sent
              << " runtime_unread_payload_bytes=" << runtime_unread
              << " runtime_ledger_peak_bytes=" << runtime_metrics->observed_budget_peak
              << " runtime_budget_refused_slow_routes=" << runtime_budget_routes
              << " runtime_hwm_refused_slow_routes=" << runtime_hwm_routes
              << " runtime_rss_baseline_kib=" << runtime_memory.rss_baseline
              << " runtime_rss_sampled_peak_kib=" << runtime_memory.rss_peak
              << " runtime_vmhwm_peak_kib=" << runtime_memory.vmhwm_peak
              << " runtime_fd_baseline=" << runtime_memory.fds_baseline
              << " runtime_fd_peak=" << runtime_memory.fds_peak
              << " cgroup_scope=" << (cgroup_scope.empty() ? "unavailable" : cgroup_scope)
              << " cgroup_baseline_bytes=" << (cgroup_baseline ? cgroup_baseline->bytes : 0U)
              << " cgroup_sampled_peak_bytes=" << cgroup_peak;
    if (socket_memory) {
        std::cout << " ss_endpoint_rows=" << socket_memory->rows
                  << " ss_receive_queue_bytes=" << socket_memory->receive_queue_bytes
                  << " ss_transmit_queue_bytes=" << socket_memory->transmit_queue_bytes
                  << " ss_write_allocated_bytes=" << socket_memory->write_allocated_bytes;
    } else {
        std::cout << " ss_socket_memory=unavailable";
    }
    std::cout << " parent_fd_baseline=" << baseline_parent_fds << " parent_fd_peak=" << parent_peak_fds
              << " parent_fd_final=" << fds() << '\n';
}

TEST_F(ManagerConfigPressure, MaximumRouteTopologyKeepsFastPeersResponsive) {
    check_route_pressure(ipc::ResourceProfile::standard);
}

TEST_F(ManagerConfigPressure, LowMemoryProfileCapsQueuePayloadAtMaximumTopology) {
    check_route_pressure(ipc::ResourceProfile::low_memory_256_mib);
}

TEST_F(ManagerConfigPressure, RuntimeRpcAndStatusShareBudgetAtMaximumTopology) {
    constexpr std::size_t slow_principals = 7;
    constexpr std::size_t sessions_per_principal = 4;
    constexpr std::size_t total_routes = (slow_principals + 1) * sessions_per_principal;
    constexpr std::size_t status_pressure_publications = 8;
    static_assert(total_routes < std::numeric_limits<std::uint64_t>::digits);

    const auto baseline_parent_fds = fds();
    std::vector<std::string> slow_names;
    std::vector<ipc::PeerPermission> allowed;
    slow_names.reserve(slow_principals);
    allowed.reserve(slow_principals + 1);
    for (std::size_t i = 0; i < slow_principals; ++i) {
        auto name = "slow" + std::to_string(i);
        ipc::create_lab_keypair(keys_.path, name);
        allowed.push_back({keys_.path / (name + ".public"), name, true});
        slow_names.push_back(std::move(name));
    }
    allowed.push_back({keys_.path / "live.public", "live", true});

    PressureChild runtime_process;
    try {
        runtime_process = launch_pressure_child(false, runtime_.path, keys_.path, allowed, slow_names, {}, true, true);
    } catch (const std::exception& error) {
        FAIL() << "could not start combined Runtime pressure process: " << error.what();
        return;
    }
    ASSERT_TRUE(runtime_process.valid());
    auto metrics = runtime_process.receive();
    ASSERT_TRUE(metrics.has_value());
    ASSERT_EQ(metrics->kind, PressureProcessMessageKind::ready);
    ASSERT_EQ(metrics->budget_used, 2U * ipc::limits::reply_bytes);

    struct RouteClient {
        zmq::socket_t socket;
        bool slow{};
        bool warm_sent{};
        std::optional<std::size_t> route_index;
    };
    auto rpc_context = transport::shared_context();
    auto status_context = std::make_unique<zmq::context_t>(1);
    status_context->set(zmq::ctxopt::max_sockets, 64);
    std::vector<RouteClient> rpc_clients;
    rpc_clients.reserve(total_routes);
    for (const auto& name : slow_names) {
        for (std::size_t session = 0; session < sessions_per_principal; ++session) {
            rpc_clients.push_back({dealer(*rpc_context, runtime_.path, ipc::limits::reply_bytes, name, 1), true, false, {}});
        }
    }
    for (std::size_t session = 0; session < sessions_per_principal; ++session) {
        rpc_clients.push_back({dealer(*rpc_context, runtime_.path, ipc::limits::reply_bytes, "live", 1), false, false, {}});
    }
    std::vector<zmq::socket_t> status_clients;
    status_clients.reserve(total_routes);
    status_clients.push_back(status_subscriber(*status_context, runtime_.path, "live"));
    for (const auto& name : slow_names) {
        for (std::size_t session = 0; session < sessions_per_principal; ++session) {
            status_clients.push_back(status_subscriber(*status_context, runtime_.path, name));
        }
    }
    for (std::size_t session = 1; session < sessions_per_principal; ++session) {
        status_clients.push_back(status_subscriber(*status_context, runtime_.path, "live"));
    }
    ASSERT_EQ(rpc_clients.size(), total_routes);
    ASSERT_EQ(status_clients.size(), total_routes);

    bool child_failed{};
    std::set<std::size_t> route_indices_seen;
    std::vector<bool> status_warmed(status_clients.size());
    std::size_t fast_status_received{};
    const auto drain_status = [&](bool all_clients) {
        const auto limit = all_clients ? status_clients.size() : std::size_t{1};
        for (std::size_t i = 0; i < limit; ++i) {
            zmq::message_t event;
            while (status_clients[i].recv(event, zmq::recv_flags::dontwait)) {
                if (!ipc::decode(bytes(event), ipc::Channel::status_feed).successful()) { child_failed = true; }
                else if (i == 0) { ++fast_status_received; }
                if (all_clients) { status_warmed[i] = true; }
            }
        }
    };
    std::this_thread::sleep_for(150ms);
    ASSERT_TRUE(until([&] {
        for (auto& client : rpc_clients) {
            if (!client.warm_sent) {
                client.warm_sent = client.socket.send(zmq::buffer("warm", 4), zmq::send_flags::dontwait).has_value();
            }
        }
        const auto next = runtime_process.pump();
        if (!next || next->kind != PressureProcessMessageKind::sample) { child_failed = true; }
        else { metrics = *next; }
        for (auto& client : rpc_clients) {
            zmq::message_t reply;
            if (!client.route_index && client.socket.recv(reply, zmq::recv_flags::dontwait)) {
                if (reply.size() != sizeof(std::uint64_t)) { child_failed = true; continue; }
                std::uint64_t index{};
                std::memcpy(&index, reply.data(), sizeof(index));
                if (index >= rpc_clients.size() || !route_indices_seen.emplace(static_cast<std::size_t>(index)).second) {
                    child_failed = true;
                    continue;
                }
                client.route_index = static_cast<std::size_t>(index);
            }
        }
        drain_status(true);
        const bool all_routes_warm = std::all_of(rpc_clients.begin(), rpc_clients.end(), [](const auto& client) {
            return client.warm_sent && client.route_index.has_value();
        });
        return child_failed || (all_routes_warm && metrics->routes == total_routes &&
            metrics->warm_count == slow_principals + 1 &&
            std::all_of(status_warmed.begin(), status_warmed.end(), [](bool value) { return value; }));
    }, 8s));
    ASSERT_FALSE(child_failed);

    struct ProcessSamples {
        std::size_t rss_baseline{}, rss_peak{}, vmhwm_peak{}, fds_baseline{}, fds_peak{};
    } server_memory;
    const auto server_pid = runtime_process.pid();
    server_memory.rss_baseline = server_memory.rss_peak = process_rss_kib(server_pid);
    server_memory.vmhwm_peak = process_status_kib(server_pid, "VmHWM:");
    server_memory.fds_baseline = server_memory.fds_peak = process_fds(server_pid);
    std::size_t parent_peak_fds = fds();
    const auto sample_process = [&] {
        server_memory.rss_peak = std::max(server_memory.rss_peak, process_rss_kib(server_pid));
        server_memory.vmhwm_peak = std::max(server_memory.vmhwm_peak, process_status_kib(server_pid, "VmHWM:"));
        server_memory.fds_peak = std::max(server_memory.fds_peak, process_fds(server_pid));
        parent_peak_fds = std::max(parent_peak_fds, fds());
    };
    const auto before_status_pressure = metrics->status_published;
    const auto before_status_drops = metrics->status_drops;
    for (std::size_t i = 0; i < status_pressure_publications; ++i) {
        const auto prior_published = metrics->status_published;
        const auto prior_drops = metrics->status_drops;
        ASSERT_TRUE(until([&] {
            const auto next = runtime_process.pump();
            if (!next || next->kind != PressureProcessMessageKind::sample) { child_failed = true; return true; }
            metrics = *next;
            drain_status(false);
            try { sample_process(); } catch (...) { child_failed = true; }
            return child_failed || metrics->status_published > prior_published || metrics->status_drops > prior_drops;
        }, 1s));
        ASSERT_FALSE(child_failed);
    }
    const auto status_pressure_published = metrics->status_published - before_status_pressure;
    const auto status_pressure_drops = metrics->status_drops - before_status_drops;
    ASSERT_GT(status_pressure_published + status_pressure_drops, 0U);

    const auto route_is_decided = [](const PressureProcessMessage& value, std::size_t index) {
        const auto bit = std::uint64_t{1} << index;
        return ((value.budget_route_mask | value.hwm_route_mask) & bit) != 0;
    };
    std::uint64_t slow_route_mask{};
    for (const auto& client : rpc_clients) {
        if (client.slow && client.route_index) { slow_route_mask |= std::uint64_t{1} << *client.route_index; }
    }
    const auto fast_rpc = std::find_if(rpc_clients.begin(), rpc_clients.end(), [](const auto& client) { return !client.slow; });
    ASSERT_NE(fast_rpc, rpc_clients.end());
    bool fast_rpc_sent{}, fast_rpc_alive{};
    auto next_sample = Clock::now();
    ASSERT_TRUE(until([&] {
        for (auto& client : rpc_clients) {
            if (client.slow && client.route_index && !route_is_decided(*metrics, *client.route_index)) {
                (void)client.socket.send(zmq::buffer("load", 4), zmq::send_flags::dontwait);
            }
        }
        if ((metrics->budget_route_mask | metrics->hwm_route_mask) && !fast_rpc_sent) {
            fast_rpc_sent = fast_rpc->socket.send(zmq::buffer("live", 4), zmq::send_flags::dontwait).has_value();
        }
        const auto next = runtime_process.pump();
        if (!next || next->kind != PressureProcessMessageKind::sample) { child_failed = true; return true; }
        metrics = *next;
        drain_status(false);
        zmq::message_t reply;
        if (!fast_rpc_alive && fast_rpc->socket.recv(reply, zmq::recv_flags::dontwait)) { fast_rpc_alive = bytes(reply) == "live"; }
        if (Clock::now() >= next_sample) {
            try { sample_process(); } catch (...) { child_failed = true; }
            next_sample = Clock::now() + 10ms;
        }
        return child_failed || (((metrics->budget_route_mask | metrics->hwm_route_mask) & slow_route_mask) == slow_route_mask && fast_rpc_alive);
    }, 8s));
    ASSERT_FALSE(child_failed);

    std::this_thread::sleep_for(20ms);
    std::size_t status_unread_messages{}, status_min_pending = std::numeric_limits<std::size_t>::max(), status_max_pending{};
    for (std::size_t i = 1; i < status_clients.size(); ++i) {
        std::size_t pending{};
        zmq::message_t event;
        while (status_clients[i].recv(event, zmq::recv_flags::dontwait)) { ++pending; }
        status_unread_messages += pending;
        status_min_pending = std::min(status_min_pending, pending);
        status_max_pending = std::max(status_max_pending, pending);
    }
    const auto rpc_sent = metrics->sent;
    const auto rpc_unread_payload_bytes = rpc_sent * ipc::limits::reply_bytes;
    const auto rpc_budget_routes = static_cast<std::size_t>(std::popcount(metrics->budget_route_mask & slow_route_mask));
    const auto rpc_hwm_routes = static_cast<std::size_t>(std::popcount(metrics->hwm_route_mask & slow_route_mask));
    EXPECT_EQ(metrics->routes, total_routes);
    EXPECT_EQ((metrics->budget_route_mask | metrics->hwm_route_mask) & slow_route_mask, slow_route_mask);
    EXPECT_GT(status_unread_messages, 0U);
    EXPECT_GT(status_min_pending, 0U);
    EXPECT_GT(fast_status_received, 0U);
    EXPECT_TRUE(fast_rpc_alive);
    EXPECT_LE(metrics->observed_budget_peak, ipc::encoded_budget_bytes);
    const auto socket_memory = ss_unix_socket_memory(runtime_.path / "query.sock", runtime_.path / "status.sock");

    for (auto& client : rpc_clients) { client.socket.close(); }
    rpc_clients.clear();
    for (auto& subscriber : status_clients) { subscriber.close(); }
    status_clients.clear();
    rpc_context.reset();
    status_context.reset();
    const auto stopped = runtime_process.stop();
    ASSERT_TRUE(stopped.has_value());
    EXPECT_EQ(stopped->budget_used, 0U);
    EXPECT_TRUE(until([&] { return fds() <= baseline_parent_fds; }));

    std::cout << "[RUNTIME_RPC_PUB_COMBINED_PRESSURE] routes=" << total_routes
              << " status_subscribers=" << total_routes << " status_slow_subscribers=" << (total_routes - 1)
              << " status_published_during_pressure=" << status_pressure_published
              << " status_drops_during_pressure=" << status_pressure_drops
              << " status_fast_received=" << fast_status_received
              << " status_slow_unread_messages=" << status_unread_messages
              << " status_slow_pending_min=" << status_min_pending << " status_slow_pending_max=" << status_max_pending
              << " rpc_sent=" << rpc_sent << " rpc_unread_payload_bytes=" << rpc_unread_payload_bytes
              << " rpc_budget_refused_slow_routes=" << rpc_budget_routes << " rpc_hwm_refused_slow_routes=" << rpc_hwm_routes
              << " app_ledger_peak_bytes=" << metrics->observed_budget_peak
              << " server_rss_baseline_kib=" << server_memory.rss_baseline
              << " server_rss_sampled_peak_kib=" << server_memory.rss_peak
              << " server_vmhwm_peak_kib=" << server_memory.vmhwm_peak
              << " server_fd_baseline=" << server_memory.fds_baseline << " server_fd_peak=" << server_memory.fds_peak
              << " ss_endpoint_rows=" << (socket_memory ? socket_memory->rows : 0U)
              << " ss_transmit_queue_bytes=" << (socket_memory ? socket_memory->transmit_queue_bytes : 0U)
              << " parent_fd_baseline=" << baseline_parent_fds << " parent_fd_peak=" << parent_peak_fds
              << " parent_fd_final=" << fds() << '\n';
}

class HeldProjection final : public mc::Handler {
public:
    HeldProjection() {
        desired.owner = {test_id(4), 2, mc::Lifecycle::running, mc::Readiness::ready,
            mc::Version{test_id(1), "local", test_id(2), 1, test_id(3)}, mc::ApplyPhase::pending, mc::ResetPhase::idle};
        mc::Network network;
        for (unsigned i = 0; i < 64; ++i) {
            auto port = std::string(61, 'p') + std::to_string(100 + i);
            auto host = "192.168." + std::to_string(100 + i) + ".20";
            network.ports.push_back({std::move(port), mc::EthernetRole::lan,
                mc::StaticIpv4{std::move(host), 24, {}, std::vector<std::string>{"8.8.8.8", "8.8.4.4", "1.1.1.1", "9.9.9.9"}}});
        }
        desired.projection = {{9}, {}, std::move(network)};
        desired.projection.digest = mc::projection_digest(desired.projection).value.value();
    }
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx, const mc::Payload& request) override {
        if (std::holds_alternative<mc::GetOwnerStatus>(request)) { return desired.owner; }
        if (std::holds_alternative<mc::GetDesired>(request)) {
            requests_.insert(ctx.request_id);
            pending_seen.store(requests_.size());
            if (release.load()) { return desired; }
        }
        return {};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
    std::atomic<std::size_t> pending_seen{};
    std::atomic<bool> release{};
private:
    mc::Desired desired;
    std::set<ipc::Uuid> requests_;
};

void ManagerConfigPressure::check_pending_limit(ipc::ResourceProfile profile) {
    const bool low_memory = profile == ipc::ResourceProfile::low_memory_256_mib;
    const auto baseline_fd = fds();
    const auto baseline_rss = rss_kib();
    auto context = transport::shared_context();
    auto handler = std::make_shared<HeldProjection>();
    constexpr auto read = static_cast<unsigned>(mc::Role::status_reader);
    mc::Server manager({manager_.path, keys_.path / "server.secret",
        {{keys_.path / "slow.public", "slow", read | static_cast<unsigned>(mc::Role::network_owner)},
         {keys_.path / "live.public", "live", read}}, handler, {}, "queue-test", {}, profile});
    ipc::QueryServerOptions runtime_options{runtime_.path, keys_.path / "server.secret",
        {{keys_.path / "live.public", "live", true}},
        {[] { return std::shared_ptr<const platform::HardwareViewEnvelope>{}; }, [] { return runtime::RuntimeDiagnostics{}; }},
        {}, "queue-test"};
    runtime_options.resource_profile = profile;
    ipc::QueryServer runtime(std::move(runtime_options));
    runtime.start(); manager.start();
    const auto live_keys = keys("live", manager_.path);
    mc::Client live({manager_.path, live_keys.secret_key_file, live_keys.public_key_file, live_keys.server_key_file, {}, {}});
    ipc::QueryClient runtime_client(keys("live", runtime_.path));
    auto slow = dealer(*context, manager_.path, mc::reply_cap, "slow");
    transport::Clock clock({});
    std::optional<ipc::Uuid> server;
    const auto send = [&](std::uint8_t request_id, mc::Payload payload) {
        const auto now = clock.check();
        if (!now) { return false; }
        ipc::Header h;
        h.request_id = test_id(request_id); h.client_instance = test_id(102);
        h.expected_server = server; h.host_boot = clock.boot(); h.clock = clock.identity();
        h.sampled_ns = *now; h.deadline_ns = *now + 4'000'000'000LL;
        std::array<char, mc::request_cap> frame{};
        const auto size = mc::encode_into({h, std::move(payload)}, ipc::MessageKind::request, frame);
        return size.successful() && slow.send(zmq::buffer(frame.data(), *size.value), zmq::send_flags::dontwait).has_value();
    };
    zmq::message_t received;
    const auto next_reply = [&] { return until([&] { return slow.recv(received, zmq::recv_flags::dontwait).has_value(); }); };
    mc::HelloRequest hello;
    hello.supported = {std::string(mc::features[0]), std::string(mc::features[2])};
    ASSERT_TRUE(until([&] { return send(1, hello); }));
    ASSERT_TRUE(next_reply());
    const auto offer = mc::decode(bytes(received), ipc::MessageKind::reply);
    ASSERT_TRUE(offer.value && std::holds_alternative<mc::HelloReply>(offer.value->payload));
    const auto reply_cap = low_memory ? ipc::low_memory::regular_reply_bytes : mc::legacy_reply_cap;
    EXPECT_EQ(std::get<mc::HelloReply>(offer.value->payload).limits.reply, reply_cap);
    server = offer.value->header.server_instance;
    ASSERT_TRUE(server);
    const std::uint8_t last_admitted = low_memory ? 2 : 5;
    const auto refused = static_cast<std::uint8_t>(last_admitted + 1);
    const auto pending = static_cast<std::size_t>(last_admitted - 1);
    for (std::uint8_t i = 2; i <= last_admitted; ++i) {
        ASSERT_TRUE(until([&] { return send(i, mc::GetDesired{mc::ProjectionKind::network, {}}); }));
    }
    ASSERT_TRUE(until([&] { return handler->pending_seen.load() == pending; }));
    ASSERT_TRUE(until([&] { return send(refused, mc::GetDesired{mc::ProjectionKind::network, {}}); }));
    ASSERT_TRUE(next_reply());
    const auto busy = mc::decode(bytes(received), ipc::MessageKind::reply);
    ASSERT_TRUE(busy.value && std::holds_alternative<mc::Error>(busy.value->payload));
    EXPECT_EQ(busy.value->header.request_id, test_id(refused));
    EXPECT_EQ(std::get<mc::Error>(busy.value->payload).code, ipc::ErrorCode::busy);
    EXPECT_EQ(handler->pending_seen.load(), pending);

    const auto manager_status = live.call(mc::GetOwnerStatus{}, Clock::now() + 500ms, true);
    ASSERT_TRUE(manager_status.value && std::holds_alternative<mc::OwnerStatus>(manager_status.value->payload));
    const auto runtime_status = runtime_client.query(ipc::Query::service_status, Clock::now() + 1s);
    ASSERT_TRUE(runtime_status.message && std::holds_alternative<ipc::ServiceStatus>(runtime_status.message->payload));
    handler->release.store(true);
    const auto active_fd = fds();
    const auto active_rss = rss_kib();
    std::set<ipc::Uuid> replies;
    std::size_t delivered_bytes = 0;
    for (std::size_t i = 0; i < pending; ++i) {
        ASSERT_TRUE(next_reply());
        const auto desired = mc::decode(bytes(received), ipc::MessageKind::reply);
        ASSERT_TRUE(desired.value && desired.value->header.request_id && std::holds_alternative<mc::Desired>(desired.value->payload));
        EXPECT_GT(received.size(), 4096U);
        EXPECT_LE(received.size(), reply_cap);
        delivered_bytes += received.size();
        const auto& projection = std::get<mc::Desired>(desired.value->payload).projection;
        EXPECT_EQ(std::get<mc::Network>(projection.payload).ports.size(), 64U);
        replies.insert(*desired.value->header.request_id);
    }
    EXPECT_EQ(replies.size(), pending);
    for (std::uint8_t i = 2; i <= last_admitted; ++i) {
        EXPECT_TRUE(replies.contains(test_id(i)));
    }
    slow.close();
    received.rebuild();
    live.stop(); runtime_client.stop(); manager.stop(); runtime.stop();
    context.reset();
    EXPECT_FALSE(runtime.metrics().failed);
    EXPECT_EQ(transport::process_budget().used(), 0U);
    if (low_memory) {
        EXPECT_EQ(fds(), baseline_fd);
        std::cout << "[CP03F_PENDING] admitted=" << pending << " delivered_payload_bytes=" << delivered_bytes
                  << " baseline_rss_kib=" << baseline_rss << " active_rss_kib=" << active_rss
                  << " baseline_fd=" << baseline_fd << " active_fd=" << active_fd << " final_fd=" << fds() << '\n';
    }
}

TEST_F(ManagerConfigPressure, PendingLimitKeepsIndependentManagerAndRuntimeStatusResponsive) {
    check_pending_limit(ipc::ResourceProfile::standard);
}

TEST_F(ManagerConfigPressure, LowMemoryProfileBoundsPendingAndKeepsFastPeersResponsive) {
    check_pending_limit(ipc::ResourceProfile::low_memory_256_mib);
}
}
