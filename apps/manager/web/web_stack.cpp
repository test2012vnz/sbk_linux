#include <sbk_edge/manager/web/web_stack.hpp>

#include <sbk_edge/platform/linux/durable_files.hpp>

#include <stdexcept>
#include <string_view>
#include <utility>

namespace sbk::edge::manager::web {
namespace {

[[nodiscard]] commissioning::CommissioningLimits default_lab_limits() {
    commissioning::CommissioningLimits limits;
    limits.max_devices = 16;
    limits.max_devices_per_rs485_bus = 8;
    limits.allowed_bus_ids = {"rs485_1", "rs485_2"};
    limits.max_rtt_ms = 500;
    limits.min_consecutive_good_cycles = 3;
    limits.power_tolerance_ratio = 0.1;
    return limits;
}

}  // namespace

WebStack::WebStack(WebStackConfig config) {
    if (config.sessions == nullptr) { throw std::invalid_argument("web_stack_sessions_required"); }
    if (config.ota_state_dir && config.external_ota_jobs != nullptr) { throw std::invalid_argument("web_stack_ota_conflict"); }
    if (config.ota_state_dir && config.ota_state_dir->empty()) { throw std::invalid_argument("web_stack_ota_state_dir_empty"); }
    if (config.enable_commissioning && config.external_commissioning != nullptr) {
        throw std::invalid_argument("web_stack_commissioning_conflict");
    }

    if (config.ota_state_dir) {
        auto files = platform::linux::open_durable_files(*config.ota_state_dir);
        if (!files.ok()) { throw std::runtime_error("web_stack_ota_store_open_failed"); }  // không đưa đường dẫn vào lỗi
        auto opened = update::OtaJobService::open(std::move(files.files), config.ota_initial_slots, config.ota_maintenance);
        if (!opened.ok()) { throw std::runtime_error("web_stack_ota_open_failed:" + opened.detail); }
        owned_ota_ = std::move(opened.service);
        ota_ = owned_ota_.get();
    } else {
        ota_ = config.external_ota_jobs;
    }

    if (config.enable_commissioning) {
        owned_engine_ = std::make_unique<commissioning::CommissioningEngine>(
            config.commissioning_limits ? *config.commissioning_limits : default_lab_limits());
        engine_ = owned_engine_.get();
    } else {
        engine_ = config.external_commissioning;
    }

    if (config.web_dist_dir) { spa_ = std::make_unique<SpaAssetServer>(std::filesystem::path(*config.web_dist_dir)); }

    WebApiServices services;
    services.sessions = config.sessions;
    services.commissioning = engine_;
    services.ota_jobs = ota_;
    services.site_id = std::move(config.site_id);
    services.telemetry = config.telemetry;
    services.devices = config.devices;
    services.control_intents = config.control_intents;
    services.history = config.history;
    router_ = std::make_unique<WebApiRouter>(std::move(services));
}

WebStack::~WebStack() = default;

WebHttpResponse WebStack::handle_http(const WebHttpRequest& request) {
    std::string_view path = request.path;
    if (const auto q = path.find('?'); q != std::string_view::npos) { path = path.substr(0, q); }
    if (path == "/api" || path.starts_with("/api/") || router_->handles_path(path)) { return router_->dispatch(request); }
    if (spa_) {
        auto asset = spa_->serve(request.method, path);
        WebHttpResponse out;
        out.status = asset.status;
        out.content_type = std::move(asset.content_type);
        out.body = std::move(asset.body);
        return out;
    }
    return WebHttpResponse{};  // 404 {"error":"not_found"}
}

}  // namespace sbk::edge::manager::web
