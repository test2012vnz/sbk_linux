#include <sbk_edge/modbus/tcp_pool.hpp>

#include <modbus.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace sbk::edge::modbus {
namespace {
using namespace std::chrono_literals;
using TimePoint = platform::MonotonicClock::TimePoint;

static_assert(LIBMODBUS_VERSION_MAJOR == 3 && LIBMODBUS_VERSION_MINOR == 1 && LIBMODBUS_VERSION_MICRO == 10);

ReadStatus check_operation(const platform::ResourceOperation& operation) {
    const auto error = operation.interruption();
    if (!error) { return ReadStatus::ok; }
    if (*error == domain::ResourceErrorCode::resource_operation_cancelled) { return ReadStatus::cancelled; }
    if (*error == domain::ResourceErrorCode::resource_deadline_exceeded) { return ReadStatus::timeout; }
    return ReadStatus::invalid_request;
}

struct Peer {
    sockaddr_in address{};
    std::unique_ptr<modbus_t, decltype(&modbus_free)> context{nullptr, modbus_free};
    std::mutex transaction;
    TimePoint retry_at{TimePoint::min()};
    int socket{-1};

    explicit Peer(const TcpEndpoint& endpoint, const sockaddr_in& target)
        : address(target), context(modbus_new_tcp(endpoint.ipv4.c_str(), endpoint.port), modbus_free) {
        if (!context) { throw std::runtime_error("allocate lab TCP context"); }
        if (modbus_set_byte_timeout(context.get(), 0, 0) < 0 ||
            modbus_set_error_recovery(context.get(), MODBUS_ERROR_RECOVERY_NONE) < 0) {
            throw std::runtime_error("configure lab TCP context");
        }
    }

    ~Peer() { disconnect(); }

    void disconnect() noexcept {
        if (socket < 0) { return; }
        ::close(std::exchange(socket, -1));
        (void)modbus_set_socket(context.get(), -1);
    }

    ReadStatus connect(const platform::ResourceOperation& operation) {
        socket = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
        constexpr int enabled = 1;
        if (socket < 0 || socket >= FD_SETSIZE ||
            ::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) < 0) {
            return ReadStatus::io_error;
        }
        if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
            if (errno != EINPROGRESS && errno != EINTR) { return ReadStatus::io_error; }
            constexpr auto cancellation_interval = 10ms;
            for (;;) {
                if (const auto status = check_operation(operation); status != ReadStatus::ok) { return status; }
                const auto remaining = operation.deadline - operation.clock.now();
                if (remaining <= 0ns) { return ReadStatus::timeout; }
                const auto step = std::min(std::chrono::ceil<std::chrono::milliseconds>(remaining), cancellation_interval);
                pollfd pending{socket, POLLOUT, 0};
                const int ready = ::poll(&pending, 1, static_cast<int>(step.count()));
                if (ready < 0 && errno != EINTR) { return ReadStatus::io_error; }
                if (ready <= 0) { continue; }
                int error = 0;
                socklen_t size = sizeof(error);
                if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error != 0) {
                    return ReadStatus::io_error;
                }
                break;
            }
        }
        if (modbus_set_socket(context.get(), socket) < 0) { return ReadStatus::io_error; }
        return check_operation(operation);
    }
};
}  // namespace

struct TcpPool::Impl {
    const platform::MonotonicClock& clock;
    TcpPoolPolicy policy;
    std::map<std::string, std::unique_ptr<Peer>, std::less<>> peers;
};

TcpPool::TcpPool(const platform::MonotonicClock& clock, std::span<const TcpEndpoint> endpoints, TcpPoolPolicy policy)
    : impl_(std::make_unique<Impl>(Impl{clock, policy, {}})) {
    if (policy.max_endpoints == 0 || endpoints.size() > policy.max_endpoints || policy.retry_delay <= 0ms ||
        policy.retry_delay > 1min) {
        throw std::invalid_argument("invalid lab TCP pool budget");
    }
    std::set<std::pair<in_addr_t, std::uint16_t>> addresses;
    for (const auto& endpoint : endpoints) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(endpoint.port);
        if (endpoint.id.empty() || endpoint.port == 0 || endpoint.ipv4.find('\0') != std::string::npos ||
            ::inet_pton(AF_INET, endpoint.ipv4.c_str(), &address.sin_addr) != 1 ||
            !addresses.emplace(address.sin_addr.s_addr, endpoint.port).second || impl_->peers.contains(endpoint.id)) {
            throw std::invalid_argument("invalid or duplicate lab TCP endpoint");
        }
        impl_->peers.emplace(endpoint.id, std::make_unique<Peer>(endpoint, address));
    }
}

TcpPool::~TcpPool() = default;

ReadStatus TcpPool::read_holding(std::string_view id, std::uint8_t unit, std::uint16_t first,
    std::span<std::uint16_t> output, const platform::ResourceOperation& operation) {
    return read_registers(false, id, unit, first, output, operation);
}

ReadStatus TcpPool::read_input(std::string_view id, std::uint8_t unit, std::uint16_t first,
    std::span<std::uint16_t> output, const platform::ResourceOperation& operation) {
    return read_registers(true, id, unit, first, output, operation);
}

ReadStatus TcpPool::read_registers(bool input, std::string_view id, std::uint8_t unit, std::uint16_t first,
    std::span<std::uint16_t> output, const platform::ResourceOperation& operation) {
    if (&operation.clock != &impl_->clock || unit == 0 || unit > 247 || output.empty() ||
        output.size() > MODBUS_MAX_READ_REGISTERS ||
        output.size() - 1 > static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max() - first)) {
        return ReadStatus::invalid_request;
    }
    const auto found = impl_->peers.find(id);
    if (found == impl_->peers.end()) { return ReadStatus::unknown_endpoint; }
    if (const auto status = check_operation(operation); status != ReadStatus::ok) { return status; }
    auto& peer = *found->second;
    const std::unique_lock lock(peer.transaction, std::try_to_lock);
    if (!lock) { return ReadStatus::busy; }
    if (const auto status = check_operation(operation); status != ReadStatus::ok) { return status; }
    if (operation.clock.now() < peer.retry_at) { return ReadStatus::backoff; }

    const auto disconnect = [&] {
        peer.disconnect();
        const auto now = operation.clock.now();
        peer.retry_at = std::min(now, TimePoint::max() - impl_->policy.retry_delay) + impl_->policy.retry_delay;
    };
    if (peer.socket < 0) {
        const auto status = peer.connect(operation);
        if (status != ReadStatus::ok) {
            disconnect();
            return status;
        }
    }

    if (const auto status = check_operation(operation); status != ReadStatus::ok) { return status; }
    const auto now = operation.clock.now();
    if (now >= operation.deadline) { return ReadStatus::timeout; }
    const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(operation.deadline - now);
    if (remaining < 1us) { return ReadStatus::timeout; }
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(remaining);
    if (seconds.count() > std::numeric_limits<std::uint32_t>::max()) { return ReadStatus::invalid_request; }
    if (modbus_set_slave(peer.context.get(), unit) < 0 || modbus_set_response_timeout(peer.context.get(),
        static_cast<std::uint32_t>(seconds.count()), static_cast<std::uint32_t>((remaining - seconds).count())) < 0) {
        return ReadStatus::io_error;
    }

    std::array<std::uint16_t, MODBUS_MAX_READ_REGISTERS> response{};
    const auto read = input ? modbus_read_input_registers : modbus_read_registers;
    const int count = read(peer.context.get(), first, static_cast<int>(output.size()), response.data());
    const int error = errno;
    const bool complete = count == static_cast<int>(output.size());
    const bool exception = count == -1 && error >= EMBXILFUN && error <= EMBXGTAR;
    if (!complete && !exception) { disconnect(); }
    if (const auto status = check_operation(operation); status != ReadStatus::ok) { return status; }
    if (complete) {
        std::copy_n(response.begin(), output.size(), output.begin());
        return ReadStatus::ok;
    }
    if (exception) { return ReadStatus::exception; }
    return error == ETIMEDOUT ? ReadStatus::timeout : ReadStatus::io_error;
}

}  // namespace sbk::edge::modbus
