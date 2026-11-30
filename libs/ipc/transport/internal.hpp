#pragma once
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <zmq.hpp>
#include <array>
#include <atomic>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::ipc::transport {
inline constexpr char zap_endpoint[] = "inproc://zeromq.zap.01";
inline constexpr char rpc_domain[] = "sbk-edge.runtime.read.v1.rpc";
inline constexpr char status_domain[] = "sbk-edge.runtime.read.v1.status";
inline constexpr char manager_domain[] = "sbk-edge.manager.config.v1.rpc";
struct Permission { std::array<unsigned char, 32> key{}; std::string principal; bool reader{}, telemetry_reader{}; };
[[nodiscard]] std::vector<Permission> permissions(const std::vector<PeerPermission>&);
void configure(zmq::socket_t&, std::int64_t max_message);
void server_key(zmq::socket_t&, const std::filesystem::path&, std::string_view domain = rpc_domain);
void client_keys(zmq::socket_t&, const QueryClientOptions&);
[[nodiscard]] Uuid uuid();
[[nodiscard]] std::shared_ptr<zmq::context_t> shared_context();
class Zap final {
public:
    Zap(zmq::context_t&, const std::vector<Permission>&, bool status_enabled = false);
    Zap(zmq::context_t&, const std::vector<Permission>&, std::string_view domain);
    ~Zap();
    void stop() noexcept;
    [[nodiscard]] bool failed() const noexcept;
private:
    struct Broker;
    static std::mutex registry_mutex_;
    static std::shared_ptr<Broker> broker_;
    std::vector<std::string> domains_;
    void register_domains(zmq::context_t&, const std::vector<Permission>&, std::vector<std::string>);
};
enum class ClockFailure { none, sample_unavailable, bracket_too_wide, invalid_sample, discontinuity, identity };

class Clock final {
public:
    explicit Clock(std::shared_ptr<const platform::linux::HostClockSource> source);
    [[nodiscard]] std::optional<std::int64_t> check() noexcept;
    [[nodiscard]] const Uuid& boot() const noexcept { return boot_; }
    [[nodiscard]] const ClockIdentity& identity() const noexcept { return identity_; }
    [[nodiscard]] ClockFailure failure() const noexcept { return failure_.load(); }
    [[nodiscard]] bool failed() const noexcept { return failure() != ClockFailure::none; }
private:
    std::shared_ptr<const platform::linux::HostClockSource> source_;
    ClockGuard guard_; Uuid boot_{}; ClockIdentity identity_;
    std::mutex guard_mutex_;
    bool initialized_{false};
    std::atomic<ClockFailure> failure_{ClockFailure::none};
};
struct Credit final {
    ByteBudget& budget; std::size_t size;
    Credit(ByteBudget& b, std::size_t n, bool control = false) : budget(b), size(b.reserve(n, control) ? n : 0) {}
    [[nodiscard]] explicit operator bool() const noexcept { return size != 0; }
    ~Credit() { budget.release(size); }
    Credit(const Credit&) = delete; Credit& operator=(const Credit&) = delete;
    Credit(Credit&& other) noexcept : budget(other.budget), size(std::exchange(other.size, 0)) {}
    Credit& operator=(Credit&&) = delete;
};
namespace message_detail {
struct BudgetedMessageBacking final {
    Credit credit;
    std::unique_ptr<char[]> bytes;
    BudgetedMessageBacking(Credit&& value, std::unique_ptr<char[]>&& data) noexcept
        : credit(std::move(value)), bytes(std::move(data)) {}
};
inline void release_budgeted_message(void*, void* hint) noexcept {
    delete static_cast<BudgetedMessageBacking*>(hint);
}
}
// Transfer a charged frame to ZeroMQ. Keep its lease until the final libzmq
// reference releases the external backing.
inline std::optional<zmq::message_t> make_budgeted_message(
    Credit&& credit, std::unique_ptr<char[]>&& bytes) noexcept {
    if (!credit || !bytes) { return std::nullopt; }
    auto owner = std::unique_ptr<message_detail::BudgetedMessageBacking>(
        new (std::nothrow) message_detail::BudgetedMessageBacking(std::move(credit), std::move(bytes)));
    if (!owner) { return std::nullopt; }
    std::optional<zmq::message_t> message;
    try {
        // Pinned libzmq installs the callback only after its backing metadata
        // allocation succeeds; on failure owner still owns the frame.
        message.emplace(owner->bytes.get(), owner->credit.size,
                        message_detail::release_budgeted_message, owner.get());
    } catch (...) { return std::nullopt; }
    owner.release();
    return message;
}
inline std::optional<zmq::message_t> make_budgeted_message_copy(
    ByteBudget& budget, std::span<const char> source, bool control = false) noexcept {
    if (source.empty()) { return std::nullopt; }
    Credit credit(budget, source.size(), control);
    if (!credit) { return std::nullopt; }
    std::unique_ptr<char[]> bytes(new (std::nothrow) char[source.size()]);
    if (!bytes) { return std::nullopt; }
    std::memcpy(bytes.get(), source.data(), source.size());
    return make_budgeted_message(std::move(credit), std::move(bytes));
}
struct Buffer {
    std::optional<Credit> credit; std::size_t size{}; std::unique_ptr<char[]> data;
    Buffer() = default;
    Buffer(ByteBudget&, const Message&, Channel, const FrameLimits& = {}, bool control = false);
    Buffer(ByteBudget&, const Header&, const Payload&, Channel, const FrameLimits&, bool control = false);
    ~Buffer() { reset(); }
    Buffer(Buffer&& other) noexcept : size(other.size), data(std::move(other.data)) {
        if (other.credit) { credit.emplace(std::move(*other.credit)); other.credit.reset(); }
        other.size = 0;
    }
    Buffer& operator=(Buffer&& other) noexcept {
        if (this != &other) {
            reset();
            if (other.credit) { credit.emplace(std::move(*other.credit)); other.credit.reset(); }
            size = other.size; data = std::move(other.data); other.size = 0;
        }
        return *this;
    }
    [[nodiscard]] std::optional<zmq::message_t> take_message() noexcept {
        if (!credit || !*credit || !data) { return std::nullopt; }
        auto message = make_budgeted_message(std::move(*credit), std::move(data));
        credit.reset(); size = 0;
        return message;
    }
    void reset() noexcept { data.reset(); credit.reset(); size = 0; }
    Buffer(const Buffer&) = delete; Buffer& operator=(const Buffer&) = delete;
};
}  // namespace sbk::edge::ipc::transport
