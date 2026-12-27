#pragma once
// Chặng 3B: tầng HTTP API router độc lập Drogon cho OP04, MX10, OP06/MX01 và RL07.
// Chỉ nhận/trả kiểu thuần (WebHttpRequest/WebHttpResponse) nên build và test được trên mọi preset Linux;
// adapter Drogon trong https_main.cpp chỉ chuyển đổi request/response và cookie.
#include <sbk_edge/manager/web/operational_providers.hpp>
#include <sbk_edge/manager/web/session_authority.hpp>

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

namespace sbk::edge::commissioning { class CommissioningEngine; }
namespace sbk::edge::update { class OtaJobService; }

namespace sbk::edge::manager::web {

inline constexpr std::size_t max_api_body_bytes = 64 * 1024;

struct WebHttpRequest {
    std::string method;  // "GET", "POST", "DELETE"
    std::string path;    // "/api/v1/..." (phần query, nếu có, bị bỏ qua khi định tuyến)
    std::string token;   // session cookie hoặc support bearer token
    AccessZone zone{AccessZone::local_lan};
    std::string body;
    SessionAuthority::Clock::time_point now{};
    SessionAuthority::Clock::time_point deadline{};
    std::chrono::system_clock::time_point now_utc{};
};

struct WebHttpResponse {
    int status{404};
    std::string content_type{"application/json"};
    std::string body{"{\"error\":\"not_found\"}"};
    // Chỉ có giá trị khi POST /api/v1/auth/password thành công để lớp HTTP cập nhật cookie HttpOnly;
    // TUYỆT ĐỐI KHÔNG đưa token này vào body JSON.
    std::string rotated_session_token{};
};

struct WebApiServices {
    SessionAuthority* sessions{};                         // bắt buộc khác nullptr
    commissioning::CommissioningEngine* commissioning{};  // tùy chọn (nullptr -> 503 service_unavailable)
    update::OtaJobService* ota_jobs{};                    // tùy chọn (nullptr -> 503 service_unavailable)
    std::string site_id{"site"};                          // site_id ghi vào báo cáo commissioning
    // Chặng 4B: 4 provider vận hành tùy chọn (nullptr -> 503 service_unavailable). Provider phải sống lâu hơn router.
    TelemetryProvider* telemetry{};
    DeviceStatusProvider* devices{};
    ControlIntentProvider* control_intents{};
    HistoryQueryProvider* history{};
};

// Không giữ trạng thái thay đổi: an toàn để gọi đồng thời từ nhiều luồng (đồng bộ nằm trong các dịch vụ bên dưới).
class WebApiRouter final {
public:
    explicit WebApiRouter(WebApiServices services);  // ném std::invalid_argument nếu sessions == nullptr
    [[nodiscard]] bool handles_path(std::string_view path) const noexcept;
    [[nodiscard]] WebHttpResponse dispatch(const WebHttpRequest& request);

private:
    WebApiServices services_;
};

}  // namespace sbk::edge::manager::web
