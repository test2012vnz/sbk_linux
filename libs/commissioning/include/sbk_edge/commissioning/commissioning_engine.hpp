#pragma once

// MX01 · Commissioning engine: inventory binding, preflight gate, shadow gate và report có
// SHA-256 hash. Thư viện thuần C++20, không mở transport; dữ liệu đầu vào là mẫu do Runtime
// cung cấp. Thread-safe (một mutex bảo vệ toàn bộ trạng thái, không gọi ngoài khi đang giữ lock).
//
// Quy ước dấu công suất (kW): pv_inverter phát điện >= 0; pcc_meter nhập từ lưới > 0, xuất
// lên lưới < 0; bess_pcs xả > 0, sạc < 0; weather_sensor không có công suất.

#include <sbk_edge/commissioning/bounded_scanner.hpp>
#include <sbk_edge/domain/device_snapshot.hpp>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::commissioning {

enum class DeviceRole : std::uint8_t { pcc_meter, pv_inverter, bess_pcs, weather_sensor };
[[nodiscard]] const char* device_role_name(DeviceRole role) noexcept;

struct DeviceBinding {
    std::string device_id;  // ổn định, duy nhất
    DeviceRole role{DeviceRole::pv_inverter};
    std::string profile_id;
    std::string profile_version;
    EndpointTransport transport{EndpointTransport::rs485};
    std::string bus_id;  // rs485
    std::string host;    // modbus_tcp
    std::uint16_t port{0};
    std::uint16_t unit_id{0};
    double rated_kw{0.0};  // >= 0, hữu hạn

    [[nodiscard]] Endpoint endpoint() const {
        return Endpoint{transport, bus_id, host, port, unit_id};
    }
};

struct CommissioningLimits {
    std::size_t max_devices{0};
    std::size_t max_devices_per_rs485_bus{0};
    std::vector<std::string> allowed_bus_ids;  // từ hardware profile
    std::uint32_t max_rtt_ms{0};               // ngưỡng đọc preflight
    std::size_t min_consecutive_good_cycles{0};
    double power_tolerance_ratio{0.1};  // sai số cho phép quanh [0, rated_kw]
};

enum class BindingError : std::uint8_t {
    none,
    invalid_limits,
    invalid_hardware_profile_hash,
    empty_bindings,
    empty_device_id,
    empty_profile_id,
    invalid_field,  // chuỗi quá dài/ký tự điều khiển, role/profile_version không hợp lệ
    invalid_endpoint,
    invalid_rated_kw,
    duplicate_device_id,
    duplicate_endpoint,
    unknown_bus_id,
    max_devices_exceeded,
    max_devices_per_bus_exceeded
};
[[nodiscard]] const char* binding_error_name(BindingError error) noexcept;

struct BindingResult {
    bool ok{false};
    BindingError error{BindingError::none};
    std::string detail;          // device_id/endpoint gây lỗi (không chứa secret)
    std::string binding_digest;  // SHA-256 hex thường, chỉ khi ok
    bool digest_changed{false};  // gate preflight/shadow đã bị invalidated
};

enum class GateStatus : std::uint8_t { pending, passed, invalidated };
[[nodiscard]] const char* gate_status_name(GateStatus status) noexcept;

struct PreflightSample {
    domain::PointQuality quality{domain::PointQuality::unknown};
    bool stale{true};
    bool unit_and_sign_verified{false};
    std::uint32_t read_rtt_ms{0};
};

enum class PreflightOutcome : std::uint8_t {
    passed,
    rejected_quality,
    rejected_stale,
    rejected_unit_sign_unverified,
    rejected_rtt,
    unknown_device,
    no_bindings
};
[[nodiscard]] const char* preflight_outcome_name(PreflightOutcome outcome) noexcept;

struct ShadowDeviceSample {
    std::string device_id;
    domain::PointQuality quality{domain::PointQuality::unknown};
    bool stale{true};
    bool communication_error{false};
    std::optional<double> active_power_kw;  // thiếu giá trị = không hợp lệ (trừ weather_sensor)
};

struct ShadowObservation {
    std::vector<ShadowDeviceSample> devices;  // phải đúng một mẫu cho mỗi thiết bị đã bind
};

enum class ShadowOutcome : std::uint8_t {
    good_cycle,           // chu kỳ tốt, bộ đếm tăng
    bad_cycle_reset,      // chu kỳ xấu, bộ đếm về 0
    preflight_not_passed, // chưa được vào shadow
    no_bindings
};
[[nodiscard]] const char* shadow_outcome_name(ShadowOutcome outcome) noexcept;

struct DeviceGateState {
    std::string device_id;
    bool preflight_passed{false};
    std::uint32_t preflight_rtt_ms{0};
    std::string preflight_reason;  // rỗng khi passed hoặc chưa có mẫu
};

struct CommissioningStatus {
    std::string hardware_profile_hash;
    std::string binding_digest;
    GateStatus inventory{GateStatus::pending};
    GateStatus preflight{GateStatus::pending};
    GateStatus shadow{GateStatus::pending};
    std::string invalidation_reason;  // "binding_changed" khi gate bị vô hiệu
    std::size_t consecutive_good_cycles{0};
    std::size_t required_good_cycles{0};
    bool control_enable_eligible{false};
    std::uint64_t last_update_ms{0};  // monotonic ms của lần cập nhật gần nhất
    std::vector<DeviceGateState> devices;  // sắp theo device_id
};

class CommissioningEngine {
public:
    explicit CommissioningEngine(CommissioningLimits limits);

    // Giao dịch: khi từ chối, trạng thái hiện hành giữ nguyên. Digest đổi (kể cả hardware
    // hash) thì preflight/shadow thành invalidated với lý do "binding_changed" và mọi mẫu bị xóa.
    // Gọi lại với cùng nội dung (mọi thứ tự) không đổi gì.
    [[nodiscard]] BindingResult set_bindings(std::string hardware_profile_hash,
                                             std::vector<DeviceBinding> bindings,
                                             std::uint64_t now_ms);

    [[nodiscard]] PreflightOutcome record_preflight_sample(std::string_view device_id,
                                                           const PreflightSample& sample,
                                                           std::uint64_t now_ms);

    [[nodiscard]] ShadowOutcome record_shadow_cycle(const ShadowObservation& observation,
                                                    std::uint64_t now_ms);

    // true chỉ khi inventory, preflight và shadow đều passed trên cùng binding_digest hiện tại.
    [[nodiscard]] bool control_enable_eligible() const;
    [[nodiscard]] CommissioningStatus status() const;

    // Báo cáo JSON chuẩn hóa kèm report_sha256. nullopt nếu đối số rỗng hoặc
    // generated_at_utc không phải UTC (không kết thúc bằng 'Z').
    [[nodiscard]] std::optional<std::string> export_report_json(std::string_view site_id,
                                                                std::string_view report_id,
                                                                std::string_view generated_at_utc) const;

private:
    struct DeviceRecord {
        DeviceBinding binding;
        bool preflight_passed{false};
        std::uint32_t preflight_rtt_ms{0};
        std::string preflight_reason;
    };

    [[nodiscard]] bool shadow_passed_locked() const noexcept;
    [[nodiscard]] bool preflight_passed_locked() const noexcept;
    [[nodiscard]] CommissioningStatus status_locked() const;

    const CommissioningLimits limits_;
    mutable std::mutex mutex_;
    std::string hardware_profile_hash_;
    std::string binding_digest_;
    std::vector<DeviceRecord> devices_;  // sắp theo device_id
    bool preflight_invalidated_{false};
    bool shadow_invalidated_{false};
    std::size_t consecutive_good_cycles_{0};
    std::uint64_t last_update_ms_{0};
};

// Kiểm tra report_sha256 trên payload chuẩn hóa (hằng thời gian). false nếu thiếu trường,
// JSON lỗi hoặc bất kỳ byte nào bị sửa.
[[nodiscard]] bool verify_commissioning_report_hash(std::string_view report_json);

}  // namespace sbk::edge::commissioning
