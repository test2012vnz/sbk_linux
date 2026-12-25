#pragma once

// OP06 · Bounded scanner: quét thiết bị có giới hạn, rate-limit, cancel tức thời.
// Scanner không mở RS485/socket: mọi thăm dò đi qua ScanProbeBackend do bus owner
// (Runtime) cung cấp (AGENTS.md §4). Thời gian dùng đồng hồ monotonic (ms).

#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::commissioning {

enum class EndpointTransport : std::uint8_t { rs485, modbus_tcp };

// Định danh endpoint dùng chung cho scan và DeviceBinding.
//  - rs485: bus_id + unit_id (1..247); host rỗng, port = 0.
//  - modbus_tcp: host + port (1..65535) + unit_id (0..255); bus_id rỗng.
struct Endpoint {
    EndpointTransport transport{EndpointTransport::rs485};
    std::string bus_id;
    std::string host;
    std::uint16_t port{0};
    std::uint16_t unit_id{0};
    bool operator==(const Endpoint&) const = default;
};

inline constexpr std::size_t kMaxEndpointFieldLength = 128;

// Khóa định danh chuẩn: hai endpoint trùng khi và chỉ khi khóa bằng nhau.
[[nodiscard]] std::string endpoint_key(const Endpoint& endpoint);
// Hợp lệ khi đúng dạng của transport (xem Endpoint), chuỗi không rỗng/không quá dài,
// không có ký tự điều khiển.
[[nodiscard]] bool endpoint_valid(const Endpoint& endpoint) noexcept;

struct ScanLimits {
    std::size_t max_targets{0};
    std::uint32_t max_probes_per_sec{0};
    std::uint32_t per_probe_timeout_ms{0};
    std::uint64_t max_duration_ms{0};
};

// Kết quả một lần thăm dò do backend trả về. rtt_ms > timeout bị scanner coi là timeout.
struct ProbeResult {
    bool reachable{false};
    std::string model_hint;
    std::string firmware_hint;
    std::uint32_t rtt_ms{0};
    std::string error_code;
};

// Giao diện bus owner. Backend phải tôn trọng timeout và dừng sớm khi stop được yêu cầu.
class ScanProbeBackend {
public:
    virtual ~ScanProbeBackend() = default;
    [[nodiscard]] virtual ProbeResult probe(const Endpoint& endpoint, std::uint32_t timeout_ms,
                                            std::stop_token stop) = 0;
};

// Đồng hồ monotonic (ms) có thể thay bằng đồng hồ giả trong test.
class ScanClock {
public:
    virtual ~ScanClock() = default;
    [[nodiscard]] virtual std::uint64_t now_ms() = 0;
    // Chờ tới deadline_ms; trả false nếu bị cancel trước khi tới hạn.
    [[nodiscard]] virtual bool wait_until_ms(std::uint64_t deadline_ms, std::stop_token stop) = 0;
};

class SteadyScanClock final : public ScanClock {
public:
    [[nodiscard]] std::uint64_t now_ms() override;
    [[nodiscard]] bool wait_until_ms(std::uint64_t deadline_ms, std::stop_token stop) override;
};

enum class ScanStatus : std::uint8_t { completed, cancelled, duration_exceeded, invalid_request };
[[nodiscard]] const char* scan_status_name(ScanStatus status) noexcept;

struct DiscoveredEndpoint {
    Endpoint endpoint;
    bool reachable{false};
    std::string model_hint;
    std::string firmware_hint;
    std::uint32_t rtt_ms{0};
    std::string error_code;
};

struct ScanResult {
    ScanStatus status{ScanStatus::invalid_request};
    // Mã lỗi khi invalid_request: empty_targets, too_many_targets, duplicate_endpoint,
    // invalid_endpoint, invalid_limits.
    std::string error_code;
    std::vector<DiscoveredEndpoint> endpoints;
    std::size_t probed_count{0};
    std::size_t found_count{0};
    std::uint64_t elapsed_ms{0};
};

class BoundedScanner {
public:
    BoundedScanner(ScanProbeBackend& backend, ScanClock& clock) noexcept
        : backend_(backend), clock_(clock) {}

    // Kiểm tra yêu cầu trước khi chạy; trả mã lỗi hoặc chuỗi rỗng nếu hợp lệ.
    [[nodiscard]] static std::string validate(const std::vector<Endpoint>& targets,
                                              const ScanLimits& limits);

    // Chạy tuần tự (một probe tại một thời điểm) theo thứ tự danh sách. Kết quả thu được tới
    // lúc cancel/hết thời gian luôn được trả về.
    [[nodiscard]] ScanResult scan(const std::vector<Endpoint>& targets, const ScanLimits& limits,
                                  std::stop_token stop);

private:
    ScanProbeBackend& backend_;
    ScanClock& clock_;
};

}  // namespace sbk::edge::commissioning
