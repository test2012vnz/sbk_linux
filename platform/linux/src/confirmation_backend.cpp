#include <sbk_edge/platform/linux/confirmation_backend.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <sbk_edge/update/development/confirmation_channel.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
namespace {
using namespace update;
using namespace update::development;
void require(bool ok) { if (!ok) { throw std::runtime_error("confirmation_channel_unavailable"); } }
class DeadlineExpired final : public std::runtime_error {
public:
    DeadlineExpired() : std::runtime_error("confirmation_channel_deadline") {}
};
bool continuous(ClockPair first, ClockPair current, std::int64_t tolerance) {
    constexpr auto maximum = std::numeric_limits<std::int64_t>::max() / 4;
    if (current.monotonic_ms < first.monotonic_ms || current.monotonic_ms > maximum ||
        current.boottime_ms < first.boottime_ms || current.boottime_ms > maximum ||
        current.boottime_ms - current.monotonic_ms < -2) { return false; }
    const auto elapsed = current.monotonic_ms - first.monotonic_ms;
    const auto awake = current.boottime_ms - first.boottime_ms;
    return awake >= elapsed - tolerance && awake <= elapsed + tolerance;
}
class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { if (value_ >= 0) { ::close(value_); } }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return value_; }
    void reset() { if (value_ >= 0) { ::close(value_); value_ = -1; } }
private:
    int value_;
};
using Namespaces = std::array<std::pair<std::uint64_t, std::uint64_t>, 3>;
Namespaces namespaces(pid_t pid) {
    Namespaces out{}; std::size_t index{};
    for (const auto* name : {"time", "mnt", "pid"}) {
        struct stat info{}; const auto path = "/proc/" + std::to_string(pid) + "/ns/" + name;
        require(!::stat(path.c_str(), &info) && info.st_ino != 0);
        out[index++] = {info.st_dev, info.st_ino};
    }
    return out;
}
template<class Bytes> bool present(const Bytes& x) { return std::any_of(x.begin(), x.end(), [](auto b) { return b != 0; }); }
}
class ConfirmationChannelBackend::Impl {
public:
    Impl(int channel, const UpdateWindow& window) : endpoint(::fcntl(channel, F_DUPFD_CLOEXEC, 3)) {
        require(endpoint.get() >= 0 && window.live());
        int type{}, domain{}; socklen_t size = sizeof(type);
        require(!::getsockopt(endpoint.get(), SOL_SOCKET, SO_TYPE, &type, &size) && size == sizeof(type) && type == SOCK_SEQPACKET);
        size = sizeof(domain); require(!::getsockopt(endpoint.get(), SOL_SOCKET, SO_DOMAIN, &domain, &size) && size == sizeof(domain) && domain == AF_UNIX);
        size = sizeof(peer); require(!::getsockopt(endpoint.get(), SOL_SOCKET, SO_PEERCRED, &peer, &size) && size == sizeof(peer) && peer.pid > 0 && peer.uid == 0 && peer.gid == 0);
        int descriptor{-1}; size = sizeof(descriptor);
        require(!::getsockopt(endpoint.get(), SOL_SOCKET, SO_PEERPIDFD, &descriptor, &size));
        // Own the returned fd before any subsequent validation can throw.
        const Fd received(descriptor);
        require(size == sizeof(descriptor) && descriptor >= 0);
        peer_pidfd = std::make_unique<Fd>(::fcntl(descriptor, F_DUPFD_CLOEXEC, 3)); require(peer_pidfd->get() >= 0);
        int yes = 1, capacity = 8192;
        require(!::setsockopt(endpoint.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)) &&
            !::setsockopt(endpoint.get(), SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity)) &&
            !::setsockopt(endpoint.get(), SOL_SOCKET, SO_RCVBUF, &capacity, sizeof(capacity)));
        const auto flags = ::fcntl(endpoint.get(), F_GETFL); require(flags >= 0 && !::fcntl(endpoint.get(), F_SETFL, flags | O_NONBLOCK));
        const auto host = LinuxHostClock{}.sample(); require(host.has_value()); actual_boot = host->boot;
        ns = namespaces(::getpid());
        std::size_t offset{};
        for (unsigned calls = 0; calls < 32 && offset < session.size(); ++calls) {
            live(window); const auto count = ::getrandom(session.data() + offset, session.size() - offset, GRND_NONBLOCK);
            if (count < 0 && errno == EINTR) { continue; }
            require(count > 0); offset += static_cast<std::size_t>(count);
        }
        require(offset == session.size() && present(session)); live(window);
    }
    ~Impl() { fence(); }
    void fence() noexcept {
        if (endpoint.get() >= 0) { (void)::shutdown(endpoint.get(), SHUT_RDWR); endpoint.reset(); }
    }
    ClockPair live(const UpdateWindow& window) const {
        // Classify expiry only after cancellation, clock continuity and the
        // authenticated peer/context have passed. None of these checks grants
        // a new effect window or changes the deadline sent to Root.
        require(endpoint.get() >= 0 && window.contains(window.issued));
        pollfd process{peer_pidfd->get(), POLLIN, 0}; require(::poll(&process, 1, 0) == 0);
        const auto now = window.clock.now();
        require(now && continuous(window.issued, *now, window.suspend_ms));
        const auto host = LinuxHostClock{}.sample();
        require(host && host->boot == actual_boot && host->monotonic_after_ns >= host->monotonic_before_ns &&
            host->monotonic_after_ns - host->monotonic_before_ns <= 5000000);
        const ClockPair before{host->monotonic_before_ns / 1000000, host->boottime_ns / 1000000};
        const ClockPair after{host->monotonic_after_ns / 1000000, host->boottime_ns / 1000000};
        require(continuous(window.issued, before, window.suspend_ms) && continuous(window.issued, after, window.suspend_ms));
        require(ns == namespaces(::getpid()));
        if (now->monotonic_ms >= window.deadline_ms || after.monotonic_ms >= window.deadline_ms) { throw DeadlineExpired{}; }
        return *now;
    }
    void wait(short event, const UpdateWindow& window) const {
        for (;;) {
            const auto now = live(window);
            const auto remaining = std::min<std::int64_t>(10, window.deadline_ms - now.monotonic_ms);
            pollfd descriptors[]{{endpoint.get(), event, 0}, {peer_pidfd->get(), POLLIN, 0}};
            const auto result = ::poll(descriptors, 2, static_cast<int>(remaining));
            if (result < 0 && errno == EINTR) { continue; }
            require(result >= 0 && !descriptors[1].revents && !(descriptors[0].revents & (POLLERR | POLLNVAL)));
            // A final queued packet is not accepted after the authority exits.
            require(!(descriptors[0].revents & POLLHUP));
            if (descriptors[0].revents & event) { live(window); return; }
        }
    }
    ConfirmationResponse exchange(ConfirmationRequest request, const UpdateWindow& window) {
        live(window);
        if (pending) {
            require(reconcile_only && request.method == ConfirmationMethod::inspect);
            // Authenticate and consume exactly the outstanding response. Its
            // ACK/observation is never the result of this new read-only call.
            (void)receive(window);
        }
        live(window); require(!pending && sequence < confirmation_max_sequence && window.deadline_ms - window.issued.monotonic_ms <= 1000);
        request.session = session; request.sequence = ++sequence; request.boot = actual_boot;
        request.issued = window.issued; request.deadline_ms = window.deadline_ms; request.suspend_ms = window.suspend_ms;
        const auto body = encode_confirmation_request(request);
        for (;;) {
            live(window); const auto count = ::send(endpoint.get(), body.data(), body.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            if (count < 0 && errno == EINTR) { continue; }
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { wait(POLLOUT, window); continue; }
            require(count == static_cast<ssize_t>(body.size()));
            pending = request;
            if (request.method == ConfirmationMethod::confirm) { reconcile_only = true; }
            break;
        }
        auto response = receive(window);
        if (response.observation) { admitted = response.observation; reconcile_only = false; }
        return response;
    }
    ConfirmationResponse receive(const UpdateWindow& window) {
        require(pending.has_value());
        wait(POLLIN, window);
        std::array<char, confirmation_frame_bytes + 1> buffer{};
        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred)) + CMSG_SPACE(4 * sizeof(int))> control{};
        iovec data{buffer.data(), buffer.size()}; msghdr message{}; message.msg_iov = &data; message.msg_iovlen = 1;
        message.msg_control = control.data(); message.msg_controllen = control.size();
        const auto count = ::recvmsg(endpoint.get(), &message, MSG_TRUNC | MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        unsigned credentials{}; bool foreign{};
        for (auto* item = CMSG_FIRSTHDR(&message); item; item = CMSG_NXTHDR(&message, item)) {
            if (item->cmsg_level == SOL_SOCKET && item->cmsg_type == SCM_RIGHTS) {
                const auto length = item->cmsg_len >= CMSG_LEN(0) ? item->cmsg_len - CMSG_LEN(0) : 0;
                for (std::size_t at = 0; at + sizeof(int) <= length; at += sizeof(int)) {
                    int fd{-1}; std::memcpy(&fd, reinterpret_cast<char*>(CMSG_DATA(item)) + at, sizeof(fd)); if (fd >= 0) { ::close(fd); }
                }
                foreign = true;
            } else if (item->cmsg_level == SOL_SOCKET && item->cmsg_type == SCM_CREDENTIALS && item->cmsg_len == CMSG_LEN(sizeof(ucred))) {
                ucred sender{}; std::memcpy(&sender, CMSG_DATA(item), sizeof(sender)); ++credentials;
                foreign = foreign || sender.pid != peer.pid || sender.uid != 0 || sender.gid != 0;
            } else { foreign = true; }
        }
        require(count > 0 && static_cast<std::size_t>(count) <= confirmation_frame_bytes && !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) && credentials == 1 && !foreign);
        auto response = decode_confirmation_response({buffer.data(), static_cast<std::size_t>(count)});
        require(response && response->session == session && response->sequence == pending->sequence && response->method == pending->method);
        if (response->observation) {
            const auto& value = *response->observation;
            require(value.current_boot == actual_boot && value.sampled_ms >= pending->issued.monotonic_ms && value.sampled_ms < pending->deadline_ms);
            if (admitted) { require(value.binding == admitted->binding && value.policy == admitted->policy && value.begin == admitted->begin && value.max_attempts == admitted->max_attempts); }
        }
        // Clear the consumed frame before checking the waiter's deadline: an
        // expiry at this boundary must not leave a phantom response to drain.
        pending.reset();
        const auto now = live(window);
        if (response->observation) { require(response->observation->sampled_ms <= now.monotonic_ms); }
        return *response;
    }
    Fd endpoint; std::unique_ptr<Fd> peer_pidfd; ucred peer{}; Identity actual_boot{}, session{};
    Namespaces ns{}; std::uint64_t sequence{}; std::optional<BackendObservation> admitted;
    std::optional<ConfirmationRequest> pending;
    bool reconcile_only{};
};
ConfirmationChannelBackend::ConfirmationChannelBackend(int channel, const UpdateWindow& window) : impl_(std::make_unique<Impl>(channel, window)) {}
ConfirmationChannelBackend::~ConfirmationChannelBackend() = default;
BackendObservation ConfirmationChannelBackend::inspect(const UpdateWindow& window) {
    try { return impl_->exchange({}, window).observation.value_or(BackendObservation{}); }
    catch (const DeadlineExpired&) { if (!impl_->reconcile_only) { impl_->fence(); } return {}; }
    catch (...) { impl_->fence(); return {}; }
}
BackendAction ConfirmationChannelBackend::confirm(const TrialBinding& binding, const Identity& operation, const UpdateWindow& window) {
    if (!impl_->admitted || impl_->admitted->binding != binding || impl_->admitted->phase == BackendPhase::not_applied || !present(operation)) { return BackendAction::rejected; }
    try {
        impl_->live(window);
        if (impl_->reconcile_only) { return BackendAction::indeterminate; }
        ConfirmationRequest request; request.method = ConfirmationMethod::confirm; request.binding = binding; request.operation = operation;
        return impl_->exchange(request, window).action.value_or(BackendAction::indeterminate);
    } catch (const DeadlineExpired&) { if (!impl_->reconcile_only) { impl_->fence(); } return BackendAction::indeterminate; }
    catch (...) { impl_->fence(); return BackendAction::indeterminate; }
}
BackendAction ConfirmationChannelBackend::request_rollback(const TrialBinding&, const Identity&, const UpdateWindow&) { return BackendAction::rejected; }
const Identity& ConfirmationChannelBackend::boot() const noexcept { return impl_->actual_boot; }
bool ConfirmationChannelBackend::available() const noexcept { return impl_->endpoint.get() >= 0; }
}
