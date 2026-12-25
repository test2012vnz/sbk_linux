#pragma once
#include <sbk_edge/ipc/codec.hpp>
#include <sbk_edge/ipc/resource_profile.hpp>
#include <sbk_edge/ipc/status.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>
#include <atomic>

namespace sbk::edge::runtime { struct RuntimeDiagnostics; }
namespace sbk::edge::platform { class HardwareViewEnvelope; }
namespace sbk::edge::ipc {
inline constexpr std::size_t encoded_budget_bytes = 2 * 1024 * 1024;
inline constexpr std::size_t control_reserve_bytes = 16 * 1024;
// Thread-safe ledger. Production IPC owners share the process ledger; fixtures
// may use an isolated instance. Lease outlives every byte of its output array.
class ByteBudget final {
public:
    [[nodiscard]] bool reserve(std::size_t bytes, bool control = false) noexcept {
        const auto cap = encoded_budget_bytes - (control ? 0 : control_reserve_bytes);
        auto used = used_.load(std::memory_order_relaxed);
        do { if (used > cap || bytes > cap - used) { return false; } }
        while (!used_.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
        const auto total = used + bytes; auto peak = peak_.load(std::memory_order_relaxed);
        while (peak < total && !peak_.compare_exchange_weak(peak, total, std::memory_order_relaxed)) {}
        return true;
    }
    void release(std::size_t bytes) noexcept { used_.fetch_sub(bytes, std::memory_order_relaxed); }
    [[nodiscard]] std::size_t used() const noexcept { return used_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::size_t peak() const noexcept { return peak_.load(std::memory_order_relaxed); }
private:
    std::atomic<std::size_t> used_{0}, peak_{0};
};
// Trusted local projections only: no external I/O, no mutable state escapes.
// Providers must outlive the server and remain callable during server.stop().
struct RuntimeReadSource {
    std::function<std::shared_ptr<const platform::HardwareViewEnvelope>()> view;
    std::function<runtime::RuntimeDiagnostics()> diagnostics;
    std::function<std::shared_ptr<const TelemetrySnapshot>()> telemetry{};
    struct PortObservation {
        Snapshot snapshot;
        domain::MonotonicTime observed_at;
    };
    std::function<std::shared_ptr<const PortObservation>()> linux_ports{};
    // A revoked or not-yet-ready source returns null. The transport also
    // checks this immediately before sending an already prepared reply.
    std::function<std::shared_ptr<const platform::HardwareViewEnvelope>()> production_ports{};
    bool production_uart{};
};
struct PeerPermission {
    std::filesystem::path public_key_file;
    std::string principal;
    bool status_reader{true};
    bool telemetry_reader{false};
};
struct QueryServerOptions {
    std::filesystem::path endpoint_directory, secret_key_file;
    std::vector<PeerPermission> peers;
    RuntimeReadSource runtime;
    std::shared_ptr<const platform::linux::HostClockSource> clock;
    std::string build_id{"development"};
    std::int64_t resource_max_age_ns{600'000'000};
    bool status_enabled{true};
    ResourceProfile resource_profile{ResourceProfile::standard};
};
struct QueryClientOptions {
    std::filesystem::path endpoint_directory, secret_key_file, public_key_file, server_key_file;
    std::shared_ptr<const platform::linux::HostClockSource> clock;
    bool status_subscription{false};
    ResourceProfile resource_profile{ResourceProfile::standard};
    bool require_telemetry{};
    bool require_linux_ports{};
    bool require_production_ports{};
    bool require_production_uart{};
};
struct QueryMetrics {
    std::uint64_t received{}, replied{}, denied{}, busy{}, expired{}, malformed{}, resets{}, captures{};
    std::uint64_t published{}, publication_drops{};
    std::size_t pending_peak{}, encoded_peak{}, encoded_live{};
    bool clock_failed{}, failed{}, listener_closed{}, zap_stopped{};
};
class QueryServer final {
public:
    explicit QueryServer(QueryServerOptions);
    ~QueryServer();
    QueryServer(const QueryServer&) = delete;
    QueryServer& operator=(const QueryServer&) = delete;
    // One-shot; must complete before Runtime.start(). Throws a redacted error.
    void start();
    void stop() noexcept;
    [[nodiscard]] QueryMetrics metrics() const noexcept;
private:
    class Impl; std::unique_ptr<Impl> impl_;
};
enum class QueryFailure { unavailable, busy, deadline_expired, stopped, clock_failed, invalid_request, protocol_error };
struct QueryResult {
    std::optional<Message> message;
    std::optional<QueryFailure> failure;
    [[nodiscard]] bool successful() const noexcept { return message.has_value() && !failure; }
};
class QueryClient final {
public:
    explicit QueryClient(QueryClientOptions);
    ~QueryClient();
    QueryClient(const QueryClient&) = delete;
    QueryClient& operator=(const QueryClient&) = delete;
    // Bounded mailbox (4 including active); subscription reserves one context
    // for resync. Its public calls may time out earlier (<=500 ms / next resync)
    // than the caller's upper deadline. Calls may come from several threads.
    [[nodiscard]] QueryResult query(Query operation, domain::MonotonicTime deadline =
                                     std::chrono::steady_clock::now() + std::chrono::milliseconds(500),
                                     std::optional<ViewIdentity> expected = {});
    void stop() noexcept;
    [[nodiscard]] ConsumerView view();
    [[nodiscard]] ConsumerMetrics status_metrics() const noexcept;
private:
    class Impl; std::unique_ptr<Impl> impl_;
};
// Lab provisioning only. Refuses existing files; writes 40-byte Z85 files 0600.
void create_lab_keypair(const std::filesystem::path& directory, std::string_view name);
}  // namespace sbk::edge::ipc
