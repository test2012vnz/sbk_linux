#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <sbk_edge/manager/config_ipc_adapter.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include "manager/owner_fixture.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <openssl/rand.h>
#include <optional>
#include <poll.h>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
using namespace owner_test;
namespace mc = ipc::manager_config;
constexpr auto request_budget = 2s;
constexpr auto write_budget = 400ms;
constexpr auto poll_slice = 25ms;
constexpr int socket_buffer_bytes = 4096;

struct LinkError : std::runtime_error { using std::runtime_error::runtime_error; };
struct Timeout : LinkError { Timeout() : LinkError("timeout") {} };

void require(bool value, const char* message) {
    if (!value) { throw std::runtime_error(message); }
}

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) { require(fd_ >= 0, "socket descriptor"); }
    ~Fd() { (void)::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
private:
    int fd_;
};

void emit(const Json& value) { std::cout << value.dump() << std::endl; }

ipc::Uuid new_identity() {
    ipc::Uuid id{};
    require(RAND_bytes(id.data(), static_cast<int>(id.size())) == 1, "random identity");
    return id;
}

std::int64_t nanos(Clock::time_point at) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}

class HostTime {
public:
    std::int64_t now() {
        const auto sample = source_.sample();
        require(sample && !guard_.observe({sample->monotonic_before_ns, sample->boottime_ns, sample->monotonic_after_ns}),
                "host clock");
        const ipc::ClockIdentity observed{ipc::ClockMode::time_namespace, sample->namespace_device, sample->namespace_inode};
        if (!clock_) { clock_ = observed; boot_ = sample->boot; }
        require(*clock_ == observed && boot_ == sample->boot, "clock identity changed");
        return sample->monotonic_after_ns;
    }

    void stamp(ipc::Header& h) {
        h.sampled_ns = now();
        h.clock = *clock_;
        h.host_boot = boot_;
    }

    bool fresh(const ipc::Header& h) {
        const auto sampled = now();
        return h.host_boot == boot_ && h.clock == *clock_ && h.deadline_ns &&
            !ipc::check_deadline(h.sampled_ns, *h.deadline_ns, sampled) &&
            *h.deadline_ns - sampled > ipc::limits::age_guard_ns;
    }
private:
    platform::linux::LinuxHostClock source_;
    ipc::ClockGuard guard_;
    ipc::Uuid boot_{};
    std::optional<ipc::ClockIdentity> clock_;
};

uid_t parse_uid(std::string_view text) {
    uid_t result{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && result != 0, "lab UID");
    return result;
}

uid_t peer_uid(int fd) {
    ucred credentials{};
    socklen_t bytes = sizeof(credentials);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &bytes) != 0 ||
        bytes != sizeof(credentials) || credentials.pid <= 0) {
        throw LinkError("peer credentials unavailable");
    }
    return credentials.uid;
}

sockaddr_un address(std::string_view path) {
    sockaddr_un result{};
    require(path.starts_with('/') && path.size() < sizeof(result.sun_path), "socket path");
    result.sun_family = AF_UNIX;
    path.copy(result.sun_path, path.size());
    return result;
}

bool ready(int fd, short events, std::chrono::milliseconds timeout) {
    pollfd item{fd, events, 0};
    const auto rc = ::poll(&item, 1, static_cast<int>(timeout.count()));
    if (rc < 0 && errno != EINTR) { throw LinkError("poll"); }
    return rc > 0;
}

void wait_ready(int fd, short events, Clock::time_point end, std::stop_token stop = {}) {
    while (!stop.stop_requested() && Clock::now() < end) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now());
        if (left > 0ms && ready(fd, events, std::min(poll_slice, left))) { return; }
    }
    throw Timeout{};
}

void read_exact(int fd, std::span<char> out, Clock::time_point end, std::stop_token stop = {}) {
    while (!out.empty()) {
        wait_ready(fd, POLLIN, end, stop);
        const auto got = ::recv(fd, out.data(), out.size(), 0);
        if (got > 0) { out = out.subspan(static_cast<std::size_t>(got)); }
        else if (got == 0 || (errno != EINTR && errno != EAGAIN)) { throw LinkError("receive closed"); }
    }
}

void write_exact(int fd, std::span<const char> data, Clock::time_point end, std::stop_token stop = {}) {
    while (!data.empty()) {
        wait_ready(fd, POLLOUT, end, stop);
        const auto sent = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (sent > 0) { data = data.subspan(static_cast<std::size_t>(sent)); }
        else if (sent == 0 || (errno != EINTR && errno != EAGAIN)) { throw LinkError("send closed"); }
    }
}

mc::Message read_frame(int fd, ipc::MessageKind kind, mc::Limits limits, Clock::time_point end,
                       std::stop_token stop = {}) {
    std::uint32_t size{};
    read_exact(fd, {reinterpret_cast<char*>(&size), sizeof(size)}, end, stop);
    size = ntohl(size);
    const auto maximum = kind == ipc::MessageKind::request ? limits.request : limits.reply;
    if (size == 0 || size > maximum) { throw LinkError("frame length"); }
    std::string bytes(size, '\0');
    read_exact(fd, {bytes.data(), bytes.size()}, end, stop);
    auto decoded = mc::decode(bytes, kind, limits);
    if (!decoded.value) { throw LinkError("invalid frame"); }
    return std::move(*decoded.value);
}

std::vector<char> encode_frame(const mc::Message& msg, mc::Limits limits) {
    const auto size = mc::encoded_size(msg, msg.header.kind, limits);
    require(size.value.has_value(), "encoded size");
    const auto length = htonl(static_cast<std::uint32_t>(*size.value));
    std::vector<char> bytes(sizeof(length) + *size.value);
    std::memcpy(bytes.data(), &length, sizeof(length));
    require(mc::encode_into(msg, msg.header.kind, std::span(bytes).subspan(sizeof(length)), limits).successful(),
            "encode frame");
    return bytes;
}

struct Metrics {
    std::atomic<unsigned> rejected{}, slow_readers{}, request_count{};
    std::atomic<std::size_t> reply_bytes_peak{};
};

mc::Payload dispatch(mc::Handler& handler, const mc::Message& msg, const ipc::Uuid& session,
                     HostTime& clock, Clock::time_point end, std::stop_token stop) {
    const auto* desired = std::get_if<mc::GetDesired>(&msg.payload);
    if (desired && desired->kind != mc::ProjectionKind::network) { return mc::Error{ipc::ErrorCode::forbidden}; }
    while (!stop.stop_requested() && Clock::now() < end && clock.fresh(msg.header)) {
        if (auto result = handler.handle({"network", session, *msg.header.request_id, clock.now(),
                                           *msg.header.deadline_ns}, msg.payload)) {
            return std::move(*result);
        }
        std::this_thread::sleep_for(1ms);
    }
    throw Timeout{};
}

void serve_connection(int fd, mc::Handler& handler, const ipc::Uuid& instance, Metrics& metrics,
                      std::stop_token stop) {
    HostTime clock;
    const auto session = new_identity();
    std::optional<ipc::Uuid> client;
    mc::Limits limits;
    while (!stop.stop_requested()) {
        auto req = read_frame(fd, ipc::MessageKind::request, limits, Clock::now() + 5s, stop);
        if (!clock.fresh(req.header)) { throw LinkError("stale request"); }
        const auto end = Clock::time_point{std::chrono::nanoseconds{*req.header.deadline_ns}};
        mc::Payload payload;
        if (const auto* hello = std::get_if<mc::HelloRequest>(&req.payload)) {
            if (client) { throw LinkError("duplicate hello"); }
            auto choice = mc::negotiate(*hello, "manager-unix-lab");
            if (!choice) { throw LinkError("hello negotiation"); }
            client = req.header.client_instance;
            limits = choice->limits;
            payload = std::move(*choice);
        } else if (!client || client != req.header.client_instance || req.header.expected_server != instance) {
            payload = mc::Error{ipc::ErrorCode::server_changed};
        } else {
            ++metrics.request_count;
            payload = dispatch(handler, req, session, clock, end, stop);
        }
        if (!clock.fresh(req.header)) { throw Timeout{}; }
        auto reply = req.header;
        reply.kind = ipc::MessageKind::reply;
        reply.expected_server.reset();
        reply.server_instance = instance;
        clock.stamp(reply);
        const auto bytes = encode_frame({reply, std::move(payload)}, limits);
        metrics.reply_bytes_peak = std::max(metrics.reply_bytes_peak.load(), bytes.size());
        try {
            write_exact(fd, bytes, std::min(end, Clock::now() + write_budget), stop);
        } catch (const Timeout&) {
            if (!stop.stop_requested()) { ++metrics.slow_readers; }
            throw;
        }
    }
}

void listen(int listener, mc::Handler& handler, uid_t allowed, const ipc::Uuid& instance,
            Metrics& metrics, std::stop_token stop) {
    while (!stop.stop_requested()) {
        if (!ready(listener, POLLIN, poll_slice)) { continue; }
        const auto fd = ::accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0 && (errno == EAGAIN || errno == EINTR)) { continue; }
        Fd peer(fd);
        try {
            if (peer_uid(peer.get()) != allowed) { ++metrics.rejected; continue; }
            require(::setsockopt(peer.get(), SOL_SOCKET, SO_SNDBUF, &socket_buffer_bytes,
                                sizeof(socket_buffer_bytes)) == 0, "send buffer");
            serve_connection(peer.get(), handler, instance, metrics, stop);
        } catch (const LinkError&) {
            // Close the only connection and invalidate its owner session.
        }
        handler.closed();
    }
}

std::optional<AuthContext> authorize(std::string_view principal, OwnerAction action) {
    if (principal != "network") { return {}; }
    switch (action) {
    case OwnerAction::read_view:
    case OwnerAction::register_session:
    case OwnerAction::revoke_session: return admin();
    case OwnerAction::take_apply:
    case OwnerAction::receive_receipt: return peer(Participant::network);
    default: return {};
    }
}

void serve(const std::string& endpoint, const std::filesystem::path& root, uid_t allowed) {
    require(::geteuid() != 0 && ::geteuid() != allowed, "manager UID must differ from client");
    auto h = std::make_shared<Harness>(root);
    h->real_identities = true;
    h->start();
    const auto startup = Clock::now() + request_budget;
    auto initial = h->view();
    while (!initial.lease && Clock::now() < startup) {
        std::this_thread::sleep_for(1ms);
        initial = h->view();
    }
    require(static_cast<bool>(initial.lease), "owner view");
    const auto readiness = initial.lease.view().status().readiness;
    initial = {};
    if (readiness == ConfigReadiness::uninitialized) { require(h->provision().outcome == OwnerOutcome::saved, "provision"); }
    const ParticipantSession site{Participant::site, id(700)};
    auto registration = h->request(OwnerAction::register_session, 702);
    registration.session = &site;
    require(h->call(registration).outcome == OwnerOutcome::accepted, "site participant");

    const auto socket_address = address(endpoint);
    Fd listener(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    require(::bind(listener.get(), reinterpret_cast<const sockaddr*>(&socket_address), sizeof(socket_address)) == 0, "bind");
    // The supervisor owns the test directory. Allow other fixture UIDs to
    // connect here so rejection is proven at SO_PEERCRED, not just at the inode.
    require(::chmod(endpoint.c_str(), 0666) == 0 && ::listen(listener.get(), 4) == 0, "listen");
    auto adapter = make_config_ipc_adapter({[h] { return std::shared_ptr<ConfigOwner>(h, h->owner.get()); }, h->hardware, authorize});
    const auto instance = new_identity();
    Metrics metrics;
    std::atomic<bool> failed{};
    std::jthread worker([&](std::stop_token stop) {
        try { listen(listener.get(), *adapter, allowed, instance, metrics, stop); }
        catch (const std::exception&) { failed = true; adapter->closed(); }
    });
    emit({{"event", "listening"}});
    std::string command;
    for (unsigned operation = 900; std::getline(std::cin, command) && command != "quit"; ++operation) {
        require(!failed, "listener failed");
        if (command == "apply") {
            const auto started = h->apply_start(operation);
            if (started.outcome == OwnerOutcome::accepted) {
                const auto lease = h->owner->take_apply(peer(Participant::site), site);
                require(lease && lease.envelope().site() && h->receipt(lease.envelope()).outcome == OwnerOutcome::accepted,
                        "site apply");
            }
            emit({{"event", "apply"}, {"accepted", started.outcome == OwnerOutcome::accepted}});
        } else if (command == "status") {
            emit({{"event", "status"}, {"applied", h->status().apply_phase == ApplyPhase::applied},
                  {"revision", h->version().revision}, {"rejected", metrics.rejected.load()},
                  {"slow_readers", metrics.slow_readers.load()}, {"requests", metrics.request_count.load()},
                  {"reply_bytes_peak", metrics.reply_bytes_peak.load()}});
        }
    }
    worker.request_stop();
    worker.join();
    require(!failed, "listener failed");
}

class Client {
public:
    Client(const std::string& endpoint, uid_t expected)
        : fd_(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) {
        const auto dest = address(endpoint);
        if (::connect(fd_.get(), reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)) != 0) {
            throw LinkError("connect failed");
        }
        if (peer_uid(fd_.get()) != expected) { throw LinkError("wrong manager UID"); }
    }

    void hello() {
        auto reply = call(mc::HelloRequest{0, 0, {std::string(mc::features[2]), std::string(mc::features[3])},
                                           {std::string(mc::features[3])}, {}});
        const auto* choice = std::get_if<mc::HelloReply>(&reply.payload);
        require(choice && std::find(choice->features.begin(), choice->features.end(), mc::features[3]) != choice->features.end(),
                "manager hello feature");
        server_ = reply.header.server_instance;
        limits_ = choice->limits;
    }

    mc::Message call(mc::Payload payload) {
        const auto end = Clock::now() + request_budget;
        auto req = request(std::move(payload), end);
        const auto bytes = encode_frame(req, limits_);
        write_exact(fd_.get(), bytes, end);
        auto reply = read_frame(fd_.get(), ipc::MessageKind::reply, limits_, end);
        if (!clock_.fresh(reply.header) || !mc::correlates(req, reply)) { throw LinkError("reply binding"); }
        return reply;
    }

    template<class T> T call_as(mc::Payload payload) {
        auto reply = call(std::move(payload));
        auto* value = std::get_if<T>(&reply.payload);
        require(value != nullptr, "unexpected response");
        return std::move(*value);
    }

    mc::ParticipantSession open() {
        const auto end = Clock::now() + request_budget;
        do {
            const auto response = call(mc::OpenParticipant{});
            if (const auto* ready = std::get_if<mc::ParticipantSession>(&response.payload)) { return *ready; }
            const auto* error = std::get_if<mc::Error>(&response.payload);
            require(error && error->code == ipc::ErrorCode::busy, "open participant");
            std::this_thread::sleep_for(10ms);
        } while (Clock::now() < end);
        throw Timeout{};
    }

    unsigned flood_without_reading() {
        const auto end = Clock::now() + request_budget;
        const auto bytes = encode_frame(request(mc::GetDesired{mc::ProjectionKind::network, {}}, end), limits_);
        unsigned completed{};
        for (; completed < 128; ++completed) {
            try { write_exact(fd_.get(), bytes, end); }
            catch (const LinkError&) { break; }
        }
        return completed;
    }

private:
    mc::Message request(mc::Payload payload, Clock::time_point end) {
        ipc::Header header;
        header.client_instance = instance_;
        header.request_id = new_identity();
        header.expected_server = server_;
        header.deadline_ns = nanos(end);
        clock_.stamp(header);
        return {header, std::move(payload)};
    }

    Fd fd_;
    HostTime clock_;
    ipc::Uuid instance_{new_identity()};
    std::optional<ipc::Uuid> server_;
    mc::Limits limits_;
};

template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string out;
    for (auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; }
    return out;
}

void network(const std::string& endpoint, uid_t manager) {
    auto client = std::make_unique<Client>(endpoint, manager);
    client->hello();
    auto session = client->open();
    emit({{"event", "registered"}, {"owner", hex(session.owner)}, {"session", hex(session.epoch)}});
    std::optional<mc::DeliveryKey> delivery;
    std::string command;
    while (std::getline(std::cin, command) && command != "quit") {
        require(client || command == "reconnect", "reconnect before using the session");
        if (command == "take") {
            const auto reply = client->call_as<mc::ApplyDelivery>(mc::GetApply{session});
            require(reply.delivery && reply.owner.current == reply.delivery->key.version, "expected apply delivery");
            const auto& p = reply.delivery->projection;
            const auto hash = mc::projection_digest(p);
            const auto& roles = std::get<mc::Network>(p.payload).ports;
            const Harness fixture;
            const auto wan = std::find_if(roles.begin(), roles.end(), [](const auto& port) { return port.port_id == "eth_wan"; });
            const auto lan = std::find_if(roles.begin(), roles.end(), [](const auto& port) { return port.port_id == "eth_lan"; });
            require(hash.value == std::optional{p.digest} && hex(p.hardware) == fixture.hardware->sha256() &&
                    roles.size() == 2 && wan != roles.end() && lan != roles.end() &&
                    wan->role == mc::EthernetRole::wan && lan->role == mc::EthernetRole::lan, "network projection");
            delivery = reply.delivery->key;
            emit({{"event", "delivery"}, {"revision", delivery->version.revision}, {"apply", hex(delivery->apply)}});
        } else if (command == "complete") {
            require(delivery.has_value(), "missing delivery");
            const mc::SubmitReceipt accepted{*delivery, 1, mc::Outcome::accepted};
            const mc::SubmitReceipt applied{*delivery, 2, mc::Outcome::applied};
            require(client->call_as<mc::ReceiptAck>(accepted).receipt == accepted &&
                    client->call_as<mc::ReceiptAck>(applied).receipt == applied, "receipts");
            emit({{"event", "applied"}, {"revision", delivery->version.revision}});
        } else if (command == "lost") {
            try { (void)client->call(mc::GetOwnerStatus{}); }
            catch (const LinkError&) { client.reset(); emit({{"event", "lost"}}); continue; }
            throw std::runtime_error("expected disconnected socket");
        } else if (command == "reconnect") {
            require(!client, "disconnect must precede reconnect");
            client = std::make_unique<Client>(endpoint, manager);
            client->hello();
            require(client->call_as<mc::Error>(mc::GetApply{session}).code == ipc::ErrorCode::forbidden, "old participant");
            if (delivery) {
                const auto stale = client->call_as<mc::Error>(mc::SubmitReceipt{*delivery, 1, mc::Outcome::accepted});
                require(stale.code == ipc::ErrorCode::forbidden, "old receipt");
            }
            const auto old = session;
            session = client->open();
            require(session.owner != old.owner && session.epoch != old.epoch, "fresh manager and participant");
            const auto apply = client->call_as<mc::ApplyDelivery>(mc::GetApply{session});
            require(!apply.delivery && apply.owner.current.has_value(), "no replayed delivery");
            delivery.reset();
            emit({{"event", "reconnected"}, {"owner", hex(session.owner)}, {"session", hex(session.epoch)},
                  {"revision", apply.owner.current->revision}});
        } else if (command == "check-role") {
            const auto denied = client->call_as<mc::Error>(mc::GetDesired{mc::ProjectionKind::site, {}});
            require(denied.code == ipc::ErrorCode::forbidden, "network peer cannot read site");
            emit({{"event", "role_checked"}});
        } else if (command == "empty") {
            require(!client->call_as<mc::ApplyDelivery>(mc::GetApply{session}).delivery, "unexpected pending work");
            emit({{"event", "empty"}});
        }
    }
}
}  // namespace

int main(int argc, char** argv) {
    ::umask(0077);
    try {
        if (argc == 5 && std::string_view(argv[1]) == "serve") {
            serve(argv[2], argv[3], parse_uid(argv[4]));
            return 0;
        }
        if (argc != 4) { return 2; }
        const std::string_view mode = argv[1];
        const auto manager = parse_uid(argv[3]);
        if (mode == "network") { network(argv[2], manager); return 0; }
        if (mode == "denied") {
            try { Client client(argv[2], manager); client.hello(); }
            catch (const LinkError&) { emit({{"event", "denied"}}); return 0; }
            return 4;
        }
        if (mode == "pressure") {
            Client client(argv[2], manager);
            client.hello();
            const auto sent = client.flood_without_reading();
            emit({{"event", "flood_done"}, {"sent", sent}});
            std::string command;
            std::getline(std::cin, command);
            return 0;
        }
        return 2;
    } catch (const std::exception& e) {
        emit({{"event", "lab_failure"}, {"reason", e.what()}});
        return 3;
    }
}
