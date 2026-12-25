#pragma once

#include <drogon/drogon.h>
#include <drogon/RequestStream.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <sys/types.h>

namespace sbk::edge::manager::web {
inline constexpr std::string_view ota_upload_path = "/api/v1/ota/upload";
inline constexpr std::string_view ota_status_path = "/api/v1/ota/status";
inline constexpr std::string_view ota_install_path = "/api/v1/ota/install";
#ifdef SBK_EDGE_HORUS_WEB
inline constexpr std::uint64_t ota_web_limit = 50ULL * 1024 * 1024;
inline constexpr std::string_view horus_ota_socket = "/run/horus/web-ota/ingress.sock";
#endif
struct OtaEndpoint { std::string socket; uid_t uid; };
using OtaResponse = std::function<void(const drogon::HttpResponsePtr&)>;
using OtaSubmit = std::function<bool(std::function<void()>)>;
[[nodiscard]] drogon::HttpResponsePtr ota_body_limit(const drogon::HttpRequestPtr&);
void upload_ota(const drogon::HttpRequestPtr&, const drogon::RequestStreamPtr&, OtaResponse,
    const OtaEndpoint&, const std::shared_ptr<std::atomic_bool>& busy, const OtaSubmit&);
[[nodiscard]] drogon::HttpResponsePtr read_ota_status(const OtaEndpoint&, std::string_view job,
    std::chrono::steady_clock::time_point deadline, bool install = false);
}
