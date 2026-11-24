#include "internal.hpp"
#include <sbk_edge/platform/linux/runtime_identity.hpp>
#include <sodium.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::ipc::transport {
namespace {
bool identifier(std::string_view id) {
    return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}
struct Secret {
    std::array<char, 41> bytes;
    explicit Secret(const std::filesystem::path& p) : bytes(platform::linux::read_curve_key(p)) {}
    ~Secret() { sodium_memzero(bytes.data(), bytes.size()); }
};
}
std::vector<Permission> permissions(const std::vector<PeerPermission>& peers) {
    if (peers.empty() || peers.size() > 8) { throw std::runtime_error("ipc_peer_policy"); }
    std::vector<Permission> result; result.reserve(peers.size());
    for (const auto& peer : peers) {
        if (!identifier(peer.principal)) { throw std::runtime_error("ipc_peer_policy"); }
        const auto key = platform::linux::read_curve_key(peer.public_key_file);
        Permission p; p.principal = peer.principal; p.reader = peer.status_reader;
        if (!zmq_z85_decode(p.key.data(), key.data()) || std::any_of(result.begin(), result.end(), [&](const auto& existing) {
            return existing.key == p.key || existing.principal == p.principal;
        })) { throw std::runtime_error("ipc_peer_policy"); }
        result.push_back(std::move(p));
    }
    return result;
}
void configure(zmq::socket_t& socket, std::int64_t max_message) {
    socket.set(zmq::sockopt::linger, 0); socket.set(zmq::sockopt::sndhwm, 4); socket.set(zmq::sockopt::rcvhwm, 4);
    socket.set(zmq::sockopt::sndtimeo, 0); socket.set(zmq::sockopt::rcvtimeo, 0);
    // Pinned v2_decoder checks encrypted ZMTP body before CURVE unwrap:
    // 8-byte MESSAGE + 8-byte nonce + 16-byte MAC + 1-byte flags = 33.
    // The codec still enforces the exact plaintext cap after receive.
    constexpr std::int64_t curve_overhead = 33;
    socket.set(zmq::sockopt::maxmsgsize, max_message + curve_overhead); socket.set(zmq::sockopt::handshake_ivl, 1000);
    socket.set(zmq::sockopt::reconnect_ivl, 100); socket.set(zmq::sockopt::reconnect_ivl_max, 1000);
}
void server_key(zmq::socket_t& socket, const std::filesystem::path& path, std::string_view domain) {
    Secret key(path); std::array<unsigned char, 32> decoded{};
    if (!zmq_z85_decode(decoded.data(), key.bytes.data())) { throw std::runtime_error("ipc_key_policy"); }
    sodium_memzero(decoded.data(), decoded.size());
    socket.set(zmq::sockopt::curve_secretkey, std::string_view(key.bytes.data(), 40)); socket.set(zmq::sockopt::curve_server, 1);
    socket.set(zmq::sockopt::zap_domain, domain);
}
void client_keys(zmq::socket_t& socket, const QueryClientOptions& options) {
    Secret key(options.secret_key_file);
    const auto pub = platform::linux::read_curve_key(options.public_key_file);
    const auto server = platform::linux::read_curve_key(options.server_key_file);
    std::array<unsigned char, 32> decoded{}, public_key{}, derived{};
    if (!zmq_z85_decode(decoded.data(), key.bytes.data()) || !zmq_z85_decode(public_key.data(), pub.data()) ||
        crypto_scalarmult_base(derived.data(), decoded.data()) != 0 || public_key != derived || !zmq_z85_decode(derived.data(), server.data())) {
        sodium_memzero(decoded.data(), decoded.size()); throw std::runtime_error("ipc_key_policy");
    }
    sodium_memzero(decoded.data(), decoded.size());
    socket.set(zmq::sockopt::curve_secretkey, std::string_view(key.bytes.data(), 40));
    socket.set(zmq::sockopt::curve_publickey, std::string_view(pub.data(), 40));
    socket.set(zmq::sockopt::curve_serverkey, std::string_view(server.data(), 40));
}
Uuid uuid() {
    platform::linux::LinuxRuntimeEpochProvider provider;
    platform::SteadyClock clock;
    const auto result = provider.create({clock, clock.now() + std::chrono::milliseconds(100), {}});
    if (!result.epoch) { throw std::runtime_error("ipc_entropy_unavailable"); }
    return result.epoch->bytes;
}
std::shared_ptr<zmq::context_t> shared_context() {
    struct Registry { std::mutex mutex; std::unique_ptr<zmq::context_t> context; std::size_t users{}; };
    static Registry registry;
    zmq::context_t* borrowed{};
    {
        std::lock_guard lock(registry.mutex);
        if (!registry.context) {
            auto candidate = std::make_unique<zmq::context_t>(1); candidate->set(zmq::ctxopt::max_sockets, 64);
            registry.context = std::move(candidate);
        }
        ++registry.users; borrowed = registry.context.get();
    }
    // Serialize final termination against creation of the next context; a weak
    // pointer alone can expire before its asynchronous destructor has finished.
    // Construct the control block after unlocking: shared_ptr invokes its
    // deleter on allocation failure, which must be able to acquire this mutex.
    return {borrowed, [](zmq::context_t*) {
        std::lock_guard final_lock(registry.mutex);
        if (--registry.users == 0) { registry.context.reset(); }
    }};
}
Clock::Clock(std::shared_ptr<const platform::linux::HostClockSource> source)
    : source_(source ? std::move(source) : std::make_shared<platform::linux::LinuxHostClock>()) {}
std::optional<std::int64_t> Clock::check() noexcept {
    if (failed_) { return {}; }
    const auto sample = source_->sample();
    std::lock_guard lock(guard_mutex_);
    if (failed_) { return {}; }
    if (!sample || guard_.observe({sample->monotonic_before_ns, sample->boottime_ns, sample->monotonic_after_ns})) {
        failed_ = true; return {};
    }
    ClockIdentity current; current.namespace_device = sample->namespace_device; current.namespace_inode = sample->namespace_inode;
    if (!initialized_) { boot_ = sample->boot; identity_ = current; initialized_ = true; }
    if (sample->boot != boot_ || current != identity_ || sample->namespace_inode == 0 ||
        std::all_of(boot_.begin(), boot_.end(), [](auto v) { return v == 0; })) { failed_ = true; return {}; }
    return sample->monotonic_after_ns;
}
Buffer::Buffer(ByteBudget& ledger, const Message& message, Channel channel, const FrameLimits& frame_limits, bool control) {
    const auto count = encoded_size(message, channel, frame_limits);
    if (!count.successful() || !ledger.reserve(*count.value, control)) { return; }
    size = *count.value; budget = &ledger;
    try {
        data = std::make_unique<char[]>(size);
        if (!encode_into(message, channel, {data.get(), size}, frame_limits).successful()) { reset(); }
    } catch (...) { reset(); throw; }
}
Zap::Zap(zmq::context_t& context, const std::vector<Permission>& peers, bool status_enabled) {
    std::promise<void> ready; auto future = ready.get_future();
    thread_ = std::jthread([this, &context, &peers, status_enabled, signal = std::move(ready)](std::stop_token stop) mutable {
        try {
            zmq::socket_t rep(context, zmq::socket_type::rep); configure(rep, 4096); rep.bind(zap_endpoint); signal.set_value();
            while (!stop.stop_requested()) {
                try {
                    zmq_pollitem_t item{rep.handle(), 0, ZMQ_POLLIN, 0};
                    const auto rc = ::zmq_poll(&item, 1, 10);
                    if (rc < 0 && errno != EINTR) { throw std::runtime_error("zap_poll"); }
                    if (!(item.revents & ZMQ_POLLIN)) { continue; }
                    std::array<zmq::message_t, 7> frames; bool valid = true;
                    for (std::size_t i = 0; i < frames.size(); ++i) {
                        if (!rep.recv(frames[i], zmq::recv_flags::dontwait) || frames[i].size() > 1024 ||
                            frames[i].more() != (i + 1 < frames.size())) { valid = false; break; }
                    }
                    if (!valid) { throw std::runtime_error("zap_framing"); }
                    const auto view = [&](std::size_t i) { return std::string_view(static_cast<const char*>(frames[i].data()), frames[i].size()); };
                    const Permission* peer = nullptr;
                    const bool status = view(2) == status_domain;
                    if (view(0) == "1.0" && (view(2) == rpc_domain || (status && status_enabled)) && view(5) == "CURVE" && frames[6].size() == 32) {
                        for (const auto& candidate : peers) {
                            if (sodium_memcmp(candidate.key.data(), frames[6].data(), 32) == 0 && (!status || candidate.reader)) { peer = &candidate; break; }
                        }
                    }
                    const std::array<std::string_view, 6> reply{"1.0", view(1), peer ? "200" : "400", peer ? "OK" : "DENIED",
                        peer ? std::string_view(peer->principal) : std::string_view{}, ""};
                    for (std::size_t i = 0; i < reply.size(); ++i) {
                        const auto flags = zmq::send_flags::dontwait | (i + 1 < reply.size() ? zmq::send_flags::sndmore : zmq::send_flags::none);
                        if (!rep.send(zmq::buffer(reply[i]), flags)) { throw std::runtime_error("zap_send"); }
                    }
                } catch (...) {
                    // Never unbind REP on an auth fault while a listener exists.
                    failed_ = true;
                    while (!stop.stop_requested()) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
                }
            }
        } catch (...) {
            failed_ = true; try { signal.set_exception(std::make_exception_ptr(std::runtime_error("ipc_zap_start"))); } catch (...) {}
        }
    });
    future.get();
}
Zap::~Zap() { stop(); }
void Zap::stop() noexcept { thread_.request_stop(); if (thread_.joinable()) { thread_.join(); } }
}  // namespace sbk::edge::ipc::transport

namespace sbk::edge::ipc {
void create_lab_keypair(const std::filesystem::path& directory, std::string_view name) {
    if (name.empty() || name.size() > 48 || !std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    })) { throw std::runtime_error("ipc_key_name"); }
    const int dir = platform::linux::open_private_directory(directory, ::geteuid(), 0700);
    std::array<char, 41> pub{}, secret{};
    if (::zmq_curve_keypair(pub.data(), secret.data())) { ::close(dir); throw std::runtime_error("ipc_key_generation"); }
    bool okay = true;
    for (const bool private_key : {false, true}) {
        const auto file = std::string(name) + (private_key ? ".secret" : ".public");
        const int fd = ::openat(dir, file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) { okay = false; break; }
        const auto written = ::write(fd, private_key ? secret.data() : pub.data(), 40);
        if (written != 40 || ::fsync(fd)) { okay = false; }
        if (::close(fd)) { okay = false; }
        if (!okay) { break; }
    }
    sodium_memzero(secret.data(), secret.size()); ::close(dir);
    if (!okay) { throw std::runtime_error("ipc_key_write"); }
}
}  // namespace sbk::edge::ipc
