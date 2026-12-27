#pragma once
// Chặng 4A: lớp composition độc lập Drogon. Nối SessionAuthority + WebApiRouter + SpaAssetServer, và tùy chọn
// OtaJobService (trên LinuxDurableFiles) + CommissioningEngine, rồi cung cấp một điểm điều phối handle_http().
// Header không lộ nlohmann/json hay OpenSSL.
#include <sbk_edge/commissioning/commissioning_engine.hpp>
#include <sbk_edge/manager/web/api_router.hpp>
#include <sbk_edge/manager/web/spa_assets.hpp>
#include <sbk_edge/update/job_service.hpp>

#include <memory>
#include <optional>
#include <string>

namespace sbk::edge::manager::web {

struct WebStackConfig {
    SessionAuthority* sessions{nullptr};  // bắt buộc; nullptr -> std::invalid_argument
    std::string site_id{"site"};

    // OTA (opt-in). Không đặt gì -> ota_jobs() == nullptr -> /api/v1/ota/jobs* trả 503 service_unavailable.
    // ota_state_dir phải là thư mục đã tồn tại, chủ sở hữu euid, mode 0700 (WebStack không tự tạo, không tự xóa file hỏng).
    std::optional<std::string> ota_state_dir;
    update::OtaSlotState ota_initial_slots{};
    update::MaintenanceHandshakeClient* ota_maintenance{nullptr};  // nullptr -> POST .../maintenance trả 503
    update::OtaJobService* external_ota_jobs{nullptr};             // caller tự sở hữu; loại trừ với ota_state_dir

    // Commissioning (opt-in). Không đặt gì -> commissioning() == nullptr -> /api/v1/commissioning/* trả 503.
    bool enable_commissioning{false};
    // Giới hạn cho engine nội bộ; nullopt -> mặc định thận trọng dùng cho lab (production nên truyền
    // external_commissioning dựng từ hardware profile).
    std::optional<commissioning::CommissioningLimits> commissioning_limits;
    commissioning::CommissioningEngine* external_commissioning{nullptr};  // loại trừ với enable_commissioning

    // Chặng 4B: provider vận hành (opt-in, caller sở hữu và phải sống lâu hơn WebStack). nullptr -> route tương ứng trả 503.
    TelemetryProvider* telemetry{nullptr};
    DeviceStatusProvider* devices{nullptr};
    ControlIntentProvider* control_intents{nullptr};
    HistoryQueryProvider* history{nullptr};

    // SPA (opt-in): thư mục web_ui/dist.
    std::optional<std::string> web_dist_dir;
};

// Không sao chép. handle_http() gọi đồng thời được (đồng bộ nằm trong các dịch vụ bên dưới).
class WebStack final {
public:
    // Ném std::invalid_argument với cấu hình sai/xung đột, std::runtime_error khi mở kho OTA hoặc dist thất bại (fail-closed).
    explicit WebStack(WebStackConfig config);
    ~WebStack();
    WebStack(const WebStack&) = delete;
    WebStack& operator=(const WebStack&) = delete;

    [[nodiscard]] WebApiRouter& api_router() noexcept { return *router_; }
    [[nodiscard]] const SpaAssetServer* spa_assets() const noexcept { return spa_.get(); }
    [[nodiscard]] update::OtaJobService* ota_jobs() noexcept { return ota_; }
    [[nodiscard]] commissioning::CommissioningEngine* commissioning() noexcept { return engine_; }

    // /api/* (hoặc path router nhận) -> chỉ WebApiRouter, không bao giờ rơi sang SPA. Còn lại -> SpaAssetServer nếu có,
    // nếu không 404 {"error":"not_found"}.
    [[nodiscard]] WebHttpResponse handle_http(const WebHttpRequest& request);

private:
    std::unique_ptr<update::OtaJobService> owned_ota_;
    std::unique_ptr<commissioning::CommissioningEngine> owned_engine_;
    update::OtaJobService* ota_{nullptr};
    commissioning::CommissioningEngine* engine_{nullptr};
    std::unique_ptr<SpaAssetServer> spa_;
    std::unique_ptr<WebApiRouter> router_;
};

}  // namespace sbk::edge::manager::web
