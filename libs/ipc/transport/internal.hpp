#pragma once
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <zmq.hpp>
#include <array>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>

namespace sbk::edge::ipc::transport {
inline constexpr char zap_endpoint[] = "inproc://zeromq.zap.01";
inline constexpr char rpc_domain[] = "sbk-edge.runtime.read.v1.rpc";
inline constexpr char status_domain[] = "sbk-edge.runtime.read.v1.status";
inline constexpr char manager_domain[] = "sbk-edge.manager.config.v1.rpc";
struct Permission { std::array<unsigned char, 32> key{}; std::string principal; bool reader{}; };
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
struct Buffer {
    ByteBudget* budget{}; std::size_t size{}; std::unique_ptr<char[]> data;
    Buffer() = default;
    Buffer(ByteBudget&, const Message&, Channel, const FrameLimits& = {}, bool control = false);
    ~Buffer() { reset(); }
    Buffer(Buffer&& other) noexcept : budget(other.budget), size(other.size), data(std::move(other.data)) { other.budget = nullptr; }
    Buffer& operator=(Buffer&& other) noexcept {
        if (this != &other) { reset(); budget = other.budget; size = other.size; data = std::move(other.data); other.budget = nullptr; } return *this;
    }
    void reset() noexcept { data.reset(); if (budget) { budget->release(size); budget = nullptr; } }
    Buffer(const Buffer&) = delete; Buffer& operator=(const Buffer&) = delete;
};
}  // namespace sbk::edge::ipc::transport
