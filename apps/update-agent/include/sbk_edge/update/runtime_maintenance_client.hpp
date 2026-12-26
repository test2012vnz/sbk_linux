#pragma once
#include <sbk_edge/update/job_service.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace sbk::edge::update {

// Domain separators for normalize_maintenance_token (wire protocol seqpacket-lab-v1 needs 32 lowercase hex tokens).
inline constexpr std::string_view maintenance_job_domain = "sbk.ota.maintenance.job.v1";
inline constexpr std::string_view maintenance_operation_domain = "sbk.ota.maintenance.op.v1";

// Already 32 lowercase hex and not all zeros: returned unchanged. Otherwise the first 16 bytes of
// SHA-256(domain + ":" + id), as 32 lowercase hex (never all zeros).
[[nodiscard]] std::string normalize_maintenance_token(std::string_view domain, std::string_view id);

struct SeqpacketMaintenanceOptions {
    std::string boot_id{};                  // empty: read /proc/sys/kernel/random/boot_id (dashes removed)
    std::int64_t max_hold_window_ms{1000};  // matches LabOtaMaintenance::maximum_hold_capture; accepted 10..10000
    std::int64_t poll_interval_ms{20};      // delay before re-asking after "pending"; accepted 1..250
    std::int64_t io_timeout_ms{200};        // wait for one reply; accepted 5..1000
    bool verify_peer_uid{false};
    std::uint32_t expected_peer_uid{0};
    bool close_fd_on_destroy{true};
    std::int64_t (*steady_now_ms)() noexcept{nullptr};  // nullptr: std::chrono::steady_clock
};

// Runtime maintenance hold over an AF_UNIX/SOCK_SEQPACKET channel. Request:
//   {"op":"hold","boot":<32hex>,"job":<32hex>,"operation":<32hex>,"deadline_ms":<steady ms>}
// Reply: the same five fields echoed plus "state" in {held, pending, expired, denied}. Only "held" with every echoed
// field identical counts as granted; everything else fails closed. One request at a time (internal mutex).
class SeqpacketMaintenanceClient final : public MaintenanceHandshakeClient {
public:
    // Throws std::invalid_argument for a bad fd/channel/options; the fd is closed first when close_fd_on_destroy.
    explicit SeqpacketMaintenanceClient(int socket_fd, SeqpacketMaintenanceOptions options = {});
    ~SeqpacketMaintenanceClient() override;
    SeqpacketMaintenanceClient(const SeqpacketMaintenanceClient&) = delete;
    SeqpacketMaintenanceClient& operator=(const SeqpacketMaintenanceClient&) = delete;

    [[nodiscard]] MaintenanceHandshakeOutcome request_hold(const MaintenanceHoldRequest&) override;
    // Wire protocol v1 has no release operation (any other op is answered "denied"), and the Runtime drops the hold
    // when its boot ends. So this only records the release locally and never touches the channel or throws.
    void release_hold(std::string_view job_id, std::string_view operation_id, std::string_view reason) noexcept override;

    [[nodiscard]] std::uint64_t release_count() const noexcept { return releases_.load(); }
    [[nodiscard]] std::string last_released_operation() const;

private:
    [[nodiscard]] std::int64_t now_ms() const noexcept;

    int fd_{-1};
    SeqpacketMaintenanceOptions options_;
    std::string boot_;
    std::mutex io_mutex_;
    mutable std::mutex release_mutex_;
    std::string last_released_;
    std::atomic<std::uint64_t> releases_{0};
};

}  // namespace sbk::edge::update
