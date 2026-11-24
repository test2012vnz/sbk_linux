#include <zmq.h>
#include <sodium.h>

#ifdef ZMQ_BUILD_DRAFT_API
#error "The spike must use only stable ZeroMQ APIs."
#endif
#ifdef ZMQ_ZAP_ENFORCE_DOMAIN
#error "Do not enable the draft ZAP enforcement option."
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
constexpr std::string_view domain = "sbk-edge.runtime.read.v1.status";
constexpr int handshake_ms = 400;
constexpr std::size_t max_frame_bytes = 4096;

void require(bool condition) { if (!condition) { throw std::runtime_error("Spike contract failure."); } }
std::int64_t tick() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::size_t fd_count() {
    std::size_t count = 0;
    for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) { ++count; }
    return count;
}
class Fd {
public:
    explicit Fd(int value) : value_(value) { require(value_ >= 0); }
    ~Fd() { ::close(value_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return value_; }
private:
    int value_;
};
class KeyDirectory {
public:
    explicit KeyDirectory(const char* path) : fd_(::open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
        struct stat info{};
        require(::fstat(fd_.get(), &info) == 0 && info.st_uid == ::geteuid() && (info.st_mode & 0777) == 0700);
    }
    std::array<char, 41> read(const std::string& name) const {
        Fd file(::openat(fd_.get(), name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        struct stat info{};
        require(::fstat(file.get(), &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid() &&
            (info.st_mode & 0777) == 0600 && info.st_size == 40);
        std::array<char, 41> value{};
        std::size_t offset = 0;
        while (offset < 40) {
            const auto n = ::read(file.get(), value.data() + offset, 40 - offset);
            if (n < 0 && errno == EINTR) { continue; }
            require(n > 0); offset += static_cast<std::size_t>(n);
        }
        std::array<unsigned char, 32> decoded{};
        require(zmq_z85_decode(decoded.data(), value.data()) != nullptr);
        sodium_memzero(decoded.data(), decoded.size());
        return value;
    }
    void write(const std::string& name, const char* data) const {
        Fd file(::openat(fd_.get(), name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        std::size_t offset = 0;
        while (offset < 40) {
            const auto n = ::write(file.get(), data + offset, 40 - offset);
            if (n < 0 && errno == EINTR) { continue; }
            require(n > 0); offset += static_cast<std::size_t>(n);
        }
    }
private:
    Fd fd_;
};
struct KeyPair {
    std::array<char, 41> public_key{}, secret_key{};
    KeyPair(const KeyDirectory& directory, const std::string& name)
        : public_key(directory.read(name + ".pub")), secret_key(directory.read(name + ".sec")) {}
    ~KeyPair() { sodium_memzero(secret_key.data(), secret_key.size()); }
    KeyPair(const KeyPair&) = delete;
    KeyPair& operator=(const KeyPair&) = delete;
};
void keygen(const KeyDirectory& directory) {
    for (const auto* name : {"server", "allowed", "unknown"}) {
        std::array<char, 41> pub{}, sec{};
        require(zmq_curve_keypair(pub.data(), sec.data()) == 0);
        try { directory.write(std::string(name) + ".pub", pub.data()); directory.write(std::string(name) + ".sec", sec.data()); }
        catch (...) { sodium_memzero(sec.data(), sec.size()); throw; }
        sodium_memzero(sec.data(), sec.size());
    }
}
class Context {
public:
    Context() : ptr_(zmq_ctx_new()) { require(ptr_ != nullptr); }
    ~Context() { close(); }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    void* get() const { return ptr_; }
    void close() noexcept {
        if (ptr_) { zmq_ctx_shutdown(ptr_); while (zmq_ctx_term(ptr_) != 0 && errno == EINTR) {} ptr_ = nullptr; }
    }
private:
    void* ptr_;
};
class Socket {
public:
    Socket(void* context, int type) : ptr_(zmq_socket(context, type)) {
        require(ptr_ != nullptr);
        const int zero = 0;
        if (zmq_setsockopt(ptr_, ZMQ_LINGER, &zero, sizeof(zero)) != 0) { close(); require(false); }
    }
    ~Socket() { close(); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    void* get() const { return ptr_; }
    void option(int name, int value) { require(zmq_setsockopt(ptr_, name, &value, sizeof(value)) == 0); }
    void bytes(int name, std::string_view value) { require(zmq_setsockopt(ptr_, name, value.data(), value.size()) == 0); }
    void close() noexcept { if (ptr_) { zmq_close(ptr_); ptr_ = nullptr; } }
private:
    void* ptr_;
};
std::vector<std::string> receive(void* socket) {
    std::vector<std::string> parts;
    std::size_t total = 0;
    do {
        zmq_msg_t msg;
        require(zmq_msg_init(&msg) == 0);
        const auto n = zmq_msg_recv(&msg, socket, ZMQ_DONTWAIT);
        if (n < 0) { zmq_msg_close(&msg); require(false); }
        total += zmq_msg_size(&msg);
        if (parts.size() >= 8 || total > max_frame_bytes) { zmq_msg_close(&msg); require(false); }
        parts.emplace_back(static_cast<const char*>(zmq_msg_data(&msg)), zmq_msg_size(&msg));
        const bool more = zmq_msg_more(&msg) != 0;
        require(zmq_msg_close(&msg) == 0);
        if (!more) { break; }
    } while (true);
    return parts;
}
void send_parts(void* socket, const std::vector<std::string>& parts) {
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto flags = ZMQ_DONTWAIT | (i + 1 < parts.size() ? ZMQ_SNDMORE : 0);
        require(zmq_send(socket, parts[i].data(), parts[i].size(), flags) == static_cast<int>(parts[i].size()));
    }
}
struct AuthStats {
    std::uint64_t requests{}, allowed{}, denied{}, errors{}, stalled{};
    bool last_curve{}, last_domain{}, last_known{};
    int last_status{};
};
enum class Policy { allow, error, stall };
class ZapHandler {
public:
    ZapHandler(void* context, const std::array<char, 41>& allowed) {
        require(zmq_z85_decode(allowed_key_.data(), allowed.data()) != nullptr);
        auto ready = ready_.get_future();
        thread_ = std::jthread([this, context](std::stop_token stop) { run(context, stop); });
        require(ready.wait_for(2s) == std::future_status::ready);
        ready.get();
    }
    ~ZapHandler() { stop(); }
    void policy(Policy mode) { policy_.store(mode); }
    AuthStats stats() const { std::lock_guard lock(mutex_); return stats_; }
    bool faulted() const { return faulted_.load(); }
    void stop() { thread_.request_stop(); if (thread_.joinable()) { thread_.join(); } }
    std::int64_t closed_at() const { return closed_at_.load(); }
private:
    void run(void* context, std::stop_token stop) noexcept {
        bool announced = false;
        try {
            Socket rep(context, ZMQ_REP);
            // Keep rep outside the processing catch: errors must not unbind ZAP
            // before the controller has closed its listening socket.
            try {
                require(zmq_bind(rep.get(), "inproc://zeromq.zap.01") == 0);
                ready_.set_value(); announced = true;
                while (!stop.stop_requested()) {
                    zmq_pollitem_t item{rep.get(), 0, ZMQ_POLLIN, 0};
                    const auto polled = zmq_poll(&item, 1, 10);
                    if (polled < 0 && errno == EINTR) { continue; }
                    require(polled >= 0);
                    if ((item.revents & ZMQ_POLLIN) == 0) { continue; }
                    const auto request = receive(rep.get());
                    require(request.size() == 7 && request[0] == "1.0" && request[1].size() <= 255);
                    const bool curve = request[5] == "CURVE";
                    const bool correct_domain = request[2] == domain;
                    const bool known = request[6].size() == allowed_key_.size() &&
                        std::equal(request[6].begin(), request[6].end(), allowed_key_.begin(),
                            [](char a, unsigned char b) { return static_cast<unsigned char>(a) == b; });
                    {
                        std::lock_guard lock(mutex_);
                        ++stats_.requests; stats_.last_curve = curve; stats_.last_domain = correct_domain;
                        stats_.last_known = known; stats_.last_status = 0;
                        if (policy_.load() == Policy::stall) { ++stats_.stalled; }
                    }
                    while (!stop.stop_requested() && policy_.load() == Policy::stall) { std::this_thread::sleep_for(2ms); }
                    if (stop.stop_requested()) { break; }
                    const int status = policy_.load() == Policy::error ? 500 : curve && correct_domain && known ? 200 : 400;
                    send_parts(rep.get(), {"1.0", request[1], std::to_string(status), "", status == 200 ? "reader-a" : "", ""});
                    {
                        std::lock_guard lock(mutex_);
                        stats_.last_status = status;
                        if (status == 200) { ++stats_.allowed; }
                        else if (status == 400) { ++stats_.denied; }
                        else { ++stats_.errors; }
                    }
                }
            } catch (...) {
                faulted_.store(true);
                if (!announced) { ready_.set_exception(std::current_exception()); announced = true; }
                // No processing exception may open an unauthenticated window.
                while (!stop.stop_requested()) { std::this_thread::sleep_for(2ms); }
            }
            rep.close(); closed_at_.store(tick());
        } catch (...) {
            faulted_.store(true);
            if (!announced) { try { ready_.set_exception(std::current_exception()); } catch (...) {} }
        }
    }
    std::array<unsigned char, 32> allowed_key_{};
    std::atomic<Policy> policy_{Policy::allow};
    std::atomic_bool faulted_{false};
    std::atomic_int64_t closed_at_{0};
    mutable std::mutex mutex_;
    AuthStats stats_;
    std::promise<void> ready_;
    std::jthread thread_;
};
class Monitor {
public:
    Monitor(void* context, void* observed, const char* address) : socket_(context, ZMQ_PAIR) {
        require(zmq_socket_monitor(observed, address, ZMQ_EVENT_ALL) == 0);
        require(zmq_connect(socket_.get(), address) == 0);
    }
    void* get() const { return socket_.get(); }
    std::uint16_t emit() {
        const auto event = receive(get());
        require(event.size() == 2 && event[0].size() == 6);
        std::uint16_t code{}; std::int32_t value{};
        std::memcpy(&code, event[0].data(), sizeof(code));
        std::memcpy(&value, event[0].data() + sizeof(code), sizeof(value));
        std::cout << "{\"event\":\"monitor\",\"id\":" << code << ",\"value\":" << value << "}\n" << std::flush;
        return code;
    }
private:
    Socket socket_;
};
class Commands {
public:
    std::vector<std::string> read() {
        std::array<char, 256> buffer{};
        const auto n = ::read(STDIN_FILENO, buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR) { return {}; }
        require(n >= 0);
        if (n == 0) { return {"stop"}; }
        pending_.append(buffer.data(), static_cast<std::size_t>(n));
        require(pending_.size() <= 512);
        std::vector<std::string> result;
        while (true) {
            const auto newline = pending_.find('\n');
            if (newline == std::string::npos) { break; }
            require(newline <= 128); result.push_back(pending_.substr(0, newline)); pending_.erase(0, newline + 1);
        }
        require(pending_.size() <= 128);
        return result;
    }
private:
    std::string pending_;
};
void emit_stats(const ZapHandler* zap) {
    const auto s = zap ? zap->stats() : AuthStats{};
    std::cout << "{\"event\":\"stats\",\"zap_bound\":" << (zap ? "true" : "false")
        << ",\"requests\":" << s.requests << ",\"allowed\":" << s.allowed << ",\"denied\":" << s.denied
        << ",\"errors\":" << s.errors << ",\"stalled\":" << s.stalled << ",\"last_status\":" << s.last_status
        << ",\"curve\":" << (s.last_curve ? "true" : "false") << ",\"domain_ok\":" << (s.last_domain ? "true" : "false")
        << ",\"known\":" << (s.last_known ? "true" : "false") << ",\"fds\":" << fd_count() << "}\n" << std::flush;
}
std::string endpoint(const char* directory) {
    const auto path = std::filesystem::absolute(directory) / "status.sock";
    require(path.string().size() <= 100);
    return "ipc://" + path.string();
}
void server(const char* directory, std::string_view initial) {
    KeyDirectory keys(directory);
    KeyPair server_key(keys, "server"), allowed_key(keys, "allowed");
    const auto baseline_fds = fd_count();
    Context context;
    std::unique_ptr<ZapHandler> zap;
    std::unique_ptr<Socket> pub;
    std::unique_ptr<Monitor> monitor;
    bool listener_bound = false;
    std::int64_t pub_closed_at = 0, listener_closed_at = 0, zap_closed_at = 0;
    auto close_pub = [&] {
        if (pub) {
            pub->close(); pub_closed_at = tick(); pub.reset();
            // zmq_close is asynchronous. Keep ZAP bound until the monitor has
            // observed the listening FD close, rather than relying on API order.
            if (listener_bound) {
                const auto deadline = std::chrono::steady_clock::now() + 1s;
                bool closed = false;
                while (!closed && std::chrono::steady_clock::now() < deadline) {
                    zmq_pollitem_t item{monitor->get(), 0, ZMQ_POLLIN, 0};
                    const auto n = zmq_poll(&item, 1, 10);
                    if (n < 0 && errno == EINTR) { continue; }
                    require(n >= 0);
                    if (item.revents & ZMQ_POLLIN) { closed = monitor->emit() == ZMQ_EVENT_CLOSED; }
                }
                require(closed);
                listener_bound = false;
                listener_closed_at = tick();
                std::cout << "{\"event\":\"listener_closed\",\"at\":" << listener_closed_at << "}\n" << std::flush;
            }
        }
        monitor.reset();
    };
    auto close_zap = [&] {
        if (zap) { zap->stop(); zap_closed_at = zap->closed_at(); zap.reset(); }
    };
    auto start = [&](std::string_view mode) {
        require(mode == "allow" || mode == "missing" || mode == "error" || mode == "stall");
        if (mode != "missing") {
            zap = std::make_unique<ZapHandler>(context.get(), allowed_key.public_key);
            zap->policy(mode == "error" ? Policy::error : mode == "stall" ? Policy::stall : Policy::allow);
        }
        pub = std::make_unique<Socket>(context.get(), ZMQ_PUB);
        pub->option(ZMQ_CURVE_SERVER, 1); pub->bytes(ZMQ_CURVE_SECRETKEY, {server_key.secret_key.data(), 40});
        pub->bytes(ZMQ_ZAP_DOMAIN, domain); pub->option(ZMQ_HANDSHAKE_IVL, handshake_ms); pub->option(ZMQ_SNDHWM, 4);
        monitor = std::make_unique<Monitor>(context.get(), pub->get(), "inproc://spike.server.monitor");
        require(zmq_bind(pub->get(), endpoint(directory).c_str()) == 0);
        listener_bound = true;
        std::cout << "{\"event\":\"ready\",\"fds\":" << fd_count() << "}\n" << std::flush;
    };
    try {
        start(initial);
        Commands commands;
        bool running = true;
        const auto deadline = std::chrono::steady_clock::now() + 25s;
        while (running) {
            require(std::chrono::steady_clock::now() < deadline);
            if (zap && zap->faulted()) { close_pub(); require(false); }
            std::array<zmq_pollitem_t, 2> items{{{nullptr, STDIN_FILENO, ZMQ_POLLIN, 0},
                {monitor ? monitor->get() : nullptr, -1, ZMQ_POLLIN, 0}}};
            const auto count = monitor ? 2 : 1;
            const auto n = zmq_poll(items.data(), count, 20);
            if (n < 0 && errno == EINTR) { continue; }
            require(n >= 0);
            if (monitor && (items[1].revents & ZMQ_POLLIN)) { monitor->emit(); }
            if (!(items[0].revents & ZMQ_POLLIN)) { continue; }
            for (const auto& command : commands.read()) {
                if (command == "stop") { running = false; break; }
                if (command == "stats") { emit_stats(zap.get()); continue; }
                if (command == "zap_missing") { close_zap(); }
                else if (command == "zap_error") { require(zap != nullptr); zap->policy(Policy::error); }
                else if (command == "zap_stall") { require(zap != nullptr); zap->policy(Policy::stall); }
                else if (command == "controller_stop") {
                    require(zap != nullptr); zap->policy(Policy::stall); close_pub(); close_zap();
                } else if (command == "reset") { close_pub(); close_zap(); start("allow"); }
                else if (command.starts_with("publish ")) {
                    const auto nonce = command.substr(8);
                    require(!nonce.empty() && nonce.size() <= 64 && std::all_of(nonce.begin(), nonce.end(),
                        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
                    const auto sent = pub ? zmq_send(pub->get(), nonce.data(), nonce.size(), ZMQ_DONTWAIT) : -1;
                    std::cout << "{\"event\":\"published\",\"open\":" << (pub ? "true" : "false")
                        << ",\"queued\":" << (sent == static_cast<int>(nonce.size()) ? "true" : "false") << "}\n" << std::flush;
                    continue;
                } else { require(false); }
                std::cout << "{\"event\":\"ack\",\"command\":\"" << command << "\"}\n" << std::flush;
            }
        }
    } catch (...) { close_pub(); close_zap(); throw; }
    close_pub(); close_zap(); context.close();
    std::cout << "{\"event\":\"stopped\",\"fds_before\":" << baseline_fds << ",\"fds_after\":" << fd_count()
        << ",\"pub_closed_at\":" << pub_closed_at << ",\"listener_closed_at\":" << listener_closed_at
        << ",\"zap_closed_at\":" << zap_closed_at << "}\n" << std::flush;
}
void client(const char* directory, std::string_view identity, std::string_view mode) {
    require(identity == "allowed" || identity == "unknown");
    require(mode == "curve" || mode == "wrong-pin" || mode == "null" || mode == "plain");
    KeyDirectory keys(directory);
    KeyPair key(keys, std::string(identity));
    const auto pin = keys.read(mode == "wrong-pin" ? "unknown.pub" : "server.pub");
    const auto baseline_fds = fd_count();
    Context context;
    Socket sub(context.get(), ZMQ_SUB);
    if (mode == "curve" || mode == "wrong-pin") {
        sub.bytes(ZMQ_CURVE_SERVERKEY, {pin.data(), 40});
        sub.bytes(ZMQ_CURVE_PUBLICKEY, {key.public_key.data(), 40});
        sub.bytes(ZMQ_CURVE_SECRETKEY, {key.secret_key.data(), 40});
    } else if (mode == "plain") {
        std::array<unsigned char, 16> random{}; std::array<char, 33> password{};
        randombytes_buf(random.data(), random.size()); sodium_bin2hex(password.data(), password.size(), random.data(), random.size());
        sub.bytes(ZMQ_PLAIN_USERNAME, "spike"); sub.bytes(ZMQ_PLAIN_PASSWORD, {password.data(), 32});
        sodium_memzero(random.data(), random.size()); sodium_memzero(password.data(), password.size());
    }
    sub.option(ZMQ_HANDSHAKE_IVL, handshake_ms); sub.option(ZMQ_RECONNECT_IVL, -1); sub.option(ZMQ_RCVHWM, 4);
    sub.bytes(ZMQ_SUBSCRIBE, "");
    auto monitor = std::make_unique<Monitor>(context.get(), sub.get(), "inproc://spike.client.monitor");
    require(zmq_connect(sub.get(), endpoint(directory).c_str()) == 0);
    std::cout << "{\"event\":\"ready\"}\n" << std::flush;
    Commands commands;
    bool running = true;
    const auto deadline = std::chrono::steady_clock::now() + 25s;
    while (running) {
        require(std::chrono::steady_clock::now() < deadline);
        std::array<zmq_pollitem_t, 3> items{{{nullptr, STDIN_FILENO, ZMQ_POLLIN, 0},
            {monitor->get(), 0, ZMQ_POLLIN, 0}, {sub.get(), 0, ZMQ_POLLIN, 0}}};
        const auto n = zmq_poll(items.data(), 3, 20);
        if (n < 0 && errno == EINTR) { continue; }
        require(n >= 0);
        if (items[1].revents & ZMQ_POLLIN) { monitor->emit(); }
        if (items[2].revents & ZMQ_POLLIN) {
            const auto frames = receive(sub.get());
            require(frames.size() == 1 && frames[0].size() <= 64 && std::all_of(frames[0].begin(), frames[0].end(),
                [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
            std::cout << "{\"event\":\"data\",\"nonce\":\"" << frames[0] << "\"}\n" << std::flush;
        }
        if (items[0].revents & ZMQ_POLLIN) {
            for (const auto& command : commands.read()) { require(command == "stop"); running = false; }
        }
    }
    sub.close(); monitor.reset(); context.close();
    std::cout << "{\"event\":\"stopped\",\"fds_before\":" << baseline_fds << ",\"fds_after\":" << fd_count() << "}\n" << std::flush;
}
void info() {
    int major{}, minor{}, patch{}; zmq_version(&major, &minor, &patch);
    std::cout << "{\"zmq_version\":\"" << major << '.' << minor << '.' << patch
        << "\",\"sodium_version\":\"" << sodium_version_string() << "\",\"ipc\":" << zmq_has("ipc")
        << ",\"curve\":" << zmq_has("curve") << ",\"draft\":" << zmq_has("draft")
        << ",\"zmq_commit\":\"" << SBK_SPIKE_ZMQ_COMMIT << "\",\"sodium_commit\":\"" << SBK_SPIKE_SODIUM_COMMIT
        << "\",\"handshake_ms\":" << handshake_ms
        << ",\"handshake_succeeded\":" << ZMQ_EVENT_HANDSHAKE_SUCCEEDED
        << ",\"closed\":" << ZMQ_EVENT_CLOSED << ",\"disconnected\":" << ZMQ_EVENT_DISCONNECTED
        << ",\"handshake_failed_auth\":" << ZMQ_EVENT_HANDSHAKE_FAILED_AUTH
        << ",\"handshake_failed_protocol\":" << ZMQ_EVENT_HANDSHAKE_FAILED_PROTOCOL
        << ",\"handshake_failed_no_detail\":" << ZMQ_EVENT_HANDSHAKE_FAILED_NO_DETAIL << "}\n";
}
}  // namespace

int main(int argc, char** argv) {
    ::umask(0077);
    try {
        require(sodium_init() >= 0 && zmq_has("ipc") && zmq_has("curve") && !zmq_has("draft"));
        if (argc == 2 && std::string_view(argv[1]) == "--info") { info(); }
        else if (argc == 3 && std::string_view(argv[1]) == "--keygen") { keygen(KeyDirectory(argv[2])); }
        else if (argc == 4 && std::string_view(argv[1]) == "--server") { server(argv[2], argv[3]); }
        else if (argc == 5 && std::string_view(argv[1]) == "--client") { client(argv[2], argv[3], argv[4]); }
        else { require(false); }
        return std::cout.good() ? 0 : 2;
    } catch (...) {
        std::cerr << "Spike setup, protocol or IO failure; details redacted.\n";
        return 2;
    }
}
