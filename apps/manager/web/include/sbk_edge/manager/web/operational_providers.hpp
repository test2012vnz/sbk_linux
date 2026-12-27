#pragma once
// Chặng 4B: hợp đồng dữ liệu thuần cho 5 endpoint vận hành (telemetry, devices, control/intents, history).
// Chỉ dùng kiểu chuẩn C++: không lộ nlohmann/json, SQLite, OpenSSL hay Drogon. WebApiRouter tự serialize JSON.
// Mọi provider phải an toàn khi gọi đồng thời từ nhiều luồng.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sbk::edge::manager::web {

enum class DataQuality { good, stale, bad, unavailable };

enum class TelemetryGroup { pv, pcc, load, bess };

struct TelemetryPointView {
    std::string id;
    TelemetryGroup group{TelemetryGroup::pv};
    std::string unit;
    std::optional<double> value;  // nullopt hoặc không hữu hạn -> JSON null, không bao giờ thành 0
    DataQuality quality{DataQuality::unavailable};
    std::optional<std::int64_t> age_ms;
};

struct TelemetrySnapshotView {
    std::int64_t sampled_utc_ms{};
    std::vector<TelemetryPointView> points;
};

enum class PollState { polling, idle, error };

struct DeviceStatusView {
    std::string id;
    std::string bus_id;
    std::string profile;
    PollState poll_state{PollState::idle};
    DataQuality quality{DataQuality::unavailable};
    std::optional<std::int64_t> age_ms;
};

// Bốn giai đoạn điều khiển tách biệt (AGENTS.md §6). Router không tự đặt giá trị nào thành done.
enum class StageState { pending, done, failed, unknown };

struct ControlIntentView {
    std::string id;
    StageState accepted{StageState::pending};
    StageState dispatched{StageState::pending};
    StageState readback_verified{StageState::pending};
    StageState effect_observed{StageState::pending};
};

struct ControlIntentSubmitResult {
    int status{503};  // 200 = đã nhận; 400/409/503 = từ chối kèm reason
    std::string reason{"service_unavailable"};
    ControlIntentView intent;  // chỉ có nghĩa khi status == 200
};

struct HistoryRowView {
    std::int64_t utc_ms{};
    std::optional<double> value;
    DataQuality quality{DataQuality::unavailable};
};

struct HistoryQueryRequest {
    std::string series;
    std::int64_t from_utc_ms{};
    std::int64_t to_utc_ms{};  // bao gồm cả mốc này
    std::size_t limit{};
    std::optional<std::string> cursor;
};

enum class HistoryQueryStatus { ok, unknown_series, invalid_cursor, invalid_request, unavailable };

struct HistoryQueryResult {
    HistoryQueryStatus status{HistoryQueryStatus::unavailable};
    std::vector<HistoryRowView> rows;
    std::optional<std::string> next_cursor;
};

class TelemetryProvider {
public:
    virtual ~TelemetryProvider() = default;
    [[nodiscard]] virtual std::optional<TelemetrySnapshotView> snapshot() = 0;  // nullopt -> 503
};

class DeviceStatusProvider {
public:
    virtual ~DeviceStatusProvider() = default;
    [[nodiscard]] virtual std::optional<std::vector<DeviceStatusView>> devices() = 0;  // nullopt -> 503
};

class ControlIntentProvider {
public:
    virtual ~ControlIntentProvider() = default;
    // target/setpoint đã được router kiểm tra cú pháp; provider kiểm tra ngữ nghĩa (target có thật, giới hạn công suất...).
    [[nodiscard]] virtual ControlIntentSubmitResult submit(const std::string& target, double setpoint_kw) = 0;
    [[nodiscard]] virtual std::optional<ControlIntentView> get(const std::string& id) = 0;  // nullopt -> 404
};

class HistoryQueryProvider {
public:
    virtual ~HistoryQueryProvider() = default;
    [[nodiscard]] virtual HistoryQueryResult query(const HistoryQueryRequest& request) = 0;
};

}  // namespace sbk::edge::manager::web
