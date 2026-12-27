#include <sbk_edge/manager/web/hardware_capabilities.hpp>
#include <sbk_edge/manager/web/session_authority.hpp>
#ifdef SBK_EDGE_WEB_API_ROUTER
#include <sbk_edge/manager/web/api_router.hpp>
#include <sbk_edge/manager/web/spa_assets.hpp>
#include <sbk_edge/manager/web/web_stack.hpp>
#endif
#include <sbk_edge/manager/web/secure_input.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <drogon/drogon.h>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <iostream>
#include <limits>
#include <thread>
#include "bounded_executor.hpp"
#ifndef SBK_EDGE_HORUS_WEB
#include "config_backup_web.hpp"
#endif
#ifdef SBK_EDGE_ENABLE_MX05_WEB
#include "mx05_alarms.hpp"
#endif
#if !defined(SBK_EDGE_HORUS_WEB) || defined(SBK_EDGE_HORUS_WAN_BENCH)
#define SBK_EDGE_WEB_NETWORK 1
#include "network_view.hpp"
#include "wan_view.hpp"
#endif
#include "strict_json.hpp"
#ifdef SBK_EDGE_OTA_UPLOAD
#include "ota_upload.hpp"
#include <sbk_edge/update/ota_ingress.hpp>
#endif

namespace {
using namespace sbk::edge;
using namespace sbk::edge::manager::web;
using namespace std::chrono_literals;
using WebJson = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Callback = std::function<void(const drogon::HttpResponsePtr&)>;
constexpr const char* cookie_name = "__Host-sbk_session";
#ifdef SBK_EDGE_ENABLE_MX05_WEB
constexpr std::string_view alarms_path = "/api/v1/alarms/current";
constexpr std::string_view ack_path = "/api/v1/alarms/ack";
#endif
#ifdef SBK_EDGE_WEB_NETWORK
constexpr std::string_view network_path = "/api/v1/network";
constexpr std::string_view observed_network_path = "/api/v2/network";
#endif
constexpr std::string_view capabilities_path = "/api/v1/hardware/capabilities";
constexpr std::string_view linux_ports_path = "/api/v2/hardware/capabilities";
constexpr std::string_view production_ports_path = "/api/v3/hardware/capabilities";
constexpr std::string_view production_uart_path = "/api/v4/hardware/capabilities";

struct WebListener {
    std::string address{"127.0.0.1"};
    std::string interface;
};

WebListener web_listener(const WebJson& settings, std::uint64_t port, const std::string& origin) {
    const auto authority_port = ":" + std::to_string(port);
    if (!settings.contains("lan")) {
        if (origin != "https://localhost" + authority_port && origin != "https://127.0.0.1" + authority_port) {
            throw std::runtime_error("web_config_invalid");
        }
        return {};
    }
    const auto& lan = settings.at("lan");
    if (!lan.is_object() || lan.size() != 2
#ifndef SBK_EDGE_ENABLE_MX05_LAN
        || settings.contains("mx05")
#endif
#ifndef SBK_EDGE_HORUS_WEB
        || settings.contains("ota_upload")
#endif
        ) {
        throw std::runtime_error("web_config_invalid");
    }
    WebListener listener{lan.at("address").get<std::string>(), lan.at("interface").get<std::string>()};
    in_addr address{};
    if (listener.address.find('\0') != std::string::npos ||
        ::inet_pton(AF_INET, listener.address.c_str(), &address) != 1 ||
        listener.interface.empty() || listener.interface.size() >= IFNAMSIZ ||
        listener.interface.find('\0') != std::string::npos ||
        origin != "https://" + listener.address + (port == 443 ? "" : authority_port)) {
        throw std::runtime_error("web_config_invalid");
    }
    const auto first_octet = ntohl(address.s_addr) >> 24;
    if (first_octet == 0 || first_octet == 127 || first_octet >= 224) {
        throw std::runtime_error("web_config_invalid");
    }
    return listener;
}

void require_lan_address(const WebListener& listener) {
    ifaddrs* interfaces = nullptr;
    if (::getifaddrs(&interfaces) != 0) { throw std::runtime_error("lan_interface_unavailable"); }
    const std::unique_ptr<ifaddrs, decltype(&::freeifaddrs)> owner(interfaces, ::freeifaddrs);
    for (auto* entry = owner.get(); entry; entry = entry->ifa_next) {
        if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET || listener.interface != entry->ifa_name ||
            (entry->ifa_flags & (IFF_UP | IFF_LOOPBACK)) != IFF_UP) { continue; }
        const auto* local = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
        char address[INET_ADDRSTRLEN]{};
        if (::inet_ntop(AF_INET, &local->sin_addr, address, sizeof(address)) && listener.address == address) {
            return;
        }
    }
    throw std::runtime_error("lan_interface_unavailable");
}

drogon::HttpResponsePtr response(int status, std::string body) {
    auto out = drogon::HttpResponse::newHttpResponse();
    out->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
    out->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    out->setBody(std::move(body));
    out->addHeader("Cache-Control", "no-store");
    out->addHeader("X-Content-Type-Options", "nosniff");
    out->addHeader("Referrer-Policy", "no-referrer");
    out->addHeader("Content-Security-Policy", "default-src 'none'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
    if (status == 429) { out->addHeader("Retry-After", "1"); }
    return out;
}
drogon::HttpResponsePtr error(int status, const char* reason, CapabilitiesSource source = CapabilitiesSource::simulated) {
#ifdef SBK_EDGE_HORUS_WEB
#ifdef SBK_EDGE_WEB_NETWORK
    if (source == CapabilitiesSource::linux_observer) { return response(status, capabilities_unavailable(reason, source).body); }
#else
    (void)source;
#endif
    return response(status, WebJson{{"error", reason}}.dump());
#else
    return response(status, capabilities_unavailable(reason, source).body);
#endif
}
#ifdef SBK_EDGE_WEB_NETWORK
drogon::HttpResponsePtr permission_error(ReadPermission permission, CapabilitiesSource source = CapabilitiesSource::simulated) {
    if (permission == ReadPermission::forbidden) { return error(403, "forbidden", source); }
    if (permission == ReadPermission::rate_limited) { return error(429, "rate_limited", source); }
    return error(401, "unauthenticated", source);
}
ipc::QueryClientOptions runtime_options(const WebJson& runtime) {
    if (!runtime.is_object() || runtime.size() != (runtime.contains("capabilities_source") ? 6U : 5U)) {
        throw std::runtime_error("web_config_invalid");
    }
    ipc::QueryClientOptions options{runtime.at("endpoint_directory").get<std::string>(),
        runtime.at("secret_key_file").get<std::string>(), runtime.at("public_key_file").get<std::string>(),
        runtime.at("server_key_file").get<std::string>(), {}};
    if (runtime.contains("capabilities_source")) {
        const auto& source = runtime.at("capabilities_source");
        if (source == "linux_observer") { options.require_linux_ports = true; }
        else if (source == "production_runtime") { options.require_production_ports = true; }
        else if (source == "production_uart") {
            options.require_production_ports = true;
            options.require_production_uart = true;
        } else { throw std::runtime_error("web_config_invalid"); }
    }
    const auto& profile = runtime.at("resource_profile");
    if (profile == "low_memory_256_mib") { options.resource_profile = ipc::ResourceProfile::low_memory_256_mib; }
    else if (profile != "standard") { throw std::runtime_error("web_config_invalid"); }
    return options;
}
#endif
class Service final {
public:
    Service(std::string_view users, std::chrono::seconds ttl, std::chrono::seconds idle,
        std::string origin, std::string page)
        : sessions_(users, ttl, idle), origin_(std::move(origin)), page_(std::move(page)) {}
#ifdef SBK_EDGE_WEB_NETWORK
    void use_runtime(ipc::QueryClientOptions options, const WebJson& settings) {
        source_ = capabilities_source(options);
        reader_ = std::make_unique<HardwareCapabilities>(std::move(options));
        if (settings.contains("network_read")) { network_ = std::make_unique<NetworkView>(settings.at("network_read")); }
        if (settings.contains("wan_write")) { wan_ = std::make_unique<WanView>(settings.at("wan_write")); }
    }
#endif
#ifdef SBK_EDGE_ENABLE_MX05_WEB
    void use_alarms(const WebJson& settings) { alarms_ = std::make_unique<Mx05Alarms>(settings); }
#endif
#ifndef SBK_EDGE_HORUS_WEB
    void use_backup(const WebJson& settings) {
        if (!settings.is_object() || settings.size() != 2 || !settings.at("manager_uid").is_number_unsigned()) {
            throw std::runtime_error("op03_config");
        }
        const auto uid = settings.at("manager_uid").get<std::uint64_t>();
        if (uid >= std::numeric_limits<uid_t>::max()) { throw std::runtime_error("op03_config"); }
        backup_ = std::make_unique<ConfigBackupWeb>(manager::backup_ipc::Endpoint{settings.at("socket").get<std::string>(),
            static_cast<uid_t>(uid)}, sessions_, executor_, origin_);
        const auto html = page_.find("<html");
        if (html == std::string::npos) { throw std::runtime_error("op03_html"); }
        page_.insert(html + 5, " data-sbk-op03=\"1\"");
    }
    ConfigBackupWeb* backup() const { return backup_.get(); }
#endif
#ifdef SBK_EDGE_WEB_API_ROUTER
    // Chặng 4A: WebStack nối SessionAuthority + WebApiRouter + SpaAssetServer + (opt-in) OtaJobService/CommissioningEngine.
    // Không khai báo trường opt-in nào thì giữ nguyên hành vi cũ: ota_jobs/commissioning == nullptr (route trả 503),
    // không SPA (trang web_html cũ). Gọi một lần trong main() trước khi chạy Drogon.
    void use_web_stack(WebStackConfig config) {
        config.sessions = &sessions_;
        stack_ = std::make_unique<WebStack>(std::move(config));
    }
    bool has_spa() const noexcept { return stack_ != nullptr && stack_->spa_assets() != nullptr; }
    drogon::HttpResponsePtr spa_response(const drogon::HttpRequestPtr& request) const {
        const auto method = request->method() == drogon::Get ? std::string_view{"GET"} : std::string_view{"OTHER"};
        auto asset = stack_->spa_assets()->serve(method, request->path());
        auto out = drogon::HttpResponse::newHttpResponse();
        out->setStatusCode(static_cast<drogon::HttpStatusCode>(asset.status));
        out->setContentTypeString(asset.content_type);
        out->setBody(std::move(asset.body));
        out->addHeader("Cache-Control", asset.cache_control);
        out->addHeader("Content-Security-Policy", asset.csp);
        out->addHeader("X-Content-Type-Options", "nosniff");
        out->addHeader("Referrer-Policy", "no-referrer");
        if (asset.status == 405) { out->addHeader("Allow", "GET"); }
        return out;
    }
    // Adapter mỏng cho WebApiRouter (OP04/MX10/OP06-MX01/RL07): chỉ đổi kiểu request/response và cookie.
    // Listener hiện chỉ phục vụ LAN nên zone luôn là local_lan; CommissioningEngine/OtaJobService chưa được nối
    // vào Manager web trừ khi cấu hình opt-in (ota_job_store_dir / commissioning_enabled); nếu không thì các route trả 503.
    void api_request(const drogon::HttpRequestPtr& request, Callback callback) {
        const auto fail = [](int status, const char* reason) { return response(status, WebJson{{"error", reason}}.dump()); };
        if (closing_ || !request->isOnSecureConnection()) { callback(fail(503, "shutting_down")); return; }
        // Chỉ GET /api/v1/history nhận query string (WebApiRouter phân tích chặt); mọi route khác vẫn từ chối query.
        const bool history_query = request->method() == drogon::Get && request->path() == "/api/v1/history";
        if (!request->query().empty() && !history_query) { callback(fail(400, "bad_request")); return; }
        const auto method = request->method();
        if (method != drogon::Get && method != drogon::Post && method != drogon::Delete) { callback(fail(405, "method_not_allowed")); return; }
        if (method != drogon::Get && request->getHeader("origin") != origin_) { callback(fail(403, "origin_forbidden")); return; }
        if (method == drogon::Post && !request->body().empty() && request->getHeader("content-type") != "application/json") {
            callback(fail(400, "bad_request")); return;
        }
        if (request->body().size() > max_api_body_bytes) { callback(fail(413, "payload_too_large")); return; }
        const auto fallback = callback;
        if (!executor_.submit([this, request, callback = std::move(callback), fail] {
            if (closing_) { callback(fail(503, "shutting_down")); return; }
            WebHttpRequest in;
            in.method = method_name(request->method());
            in.path = request->path();
            if (!request->query().empty()) { in.path.push_back('?'); in.path.append(request->query()); }
            in.token = request->getCookie(cookie_name);
            in.zone = AccessZone::local_lan;
            in.body = request->body();
            if (!stack_) { callback(fail(503, "service_unavailable")); return; }
            auto out = stack_->handle_http(in);
            OPENSSL_cleanse(in.body.data(), in.body.size());
            auto reply = response(out.status, std::move(out.body));
            if (!out.rotated_session_token.empty()) {
                drogon::Cookie cookie(cookie_name, out.rotated_session_token); cookie.setPath("/"); cookie.setSecure(true); cookie.setHttpOnly(true);
                cookie.setSameSite(drogon::Cookie::SameSite::kStrict); reply->addCookie(cookie);
                OPENSSL_cleanse(out.rotated_session_token.data(), out.rotated_session_token.size());
            }
            callback(reply);
        })) { fallback(fail(429, "rate_limited")); }
    }
#endif
    ~Service() { stop(); }
    void stop() {
        closing_ = true;
        executor_.stop();
#ifdef SBK_EDGE_ENABLE_MX05_WEB
        if (alarms_) { alarms_->stop(); }
#endif
#ifdef SBK_EDGE_WEB_NETWORK
        if (network_) { network_->stop(); }
        if (wan_) { wan_->stop(); }
        if (reader_) { reader_->stop(); }
#endif
    }
#ifdef SBK_EDGE_OTA_UPLOAD
    void upload(const drogon::HttpRequestPtr& request, const drogon::RequestStreamPtr& stream,
            Callback callback, const OtaEndpoint& endpoint) {
        const auto reject = [&](int status, const char* reason) {
            if (stream) { stream->setStreamReader(drogon::RequestStreamReader::newNullReader()); }
            callback(error(status, reason));
        };
        if (closing_ || !request->isOnSecureConnection()) { reject(503, "shutting_down"); return; }
        if (request->getHeader("origin") != origin_) { reject(403, "origin_forbidden"); return; }
        const auto permission = sessions_.authorize(request->getCookie(cookie_name), Clock::now(), true, SessionAccess::ota_upload);
        if (permission != ReadPermission::allowed) {
            if (permission == ReadPermission::forbidden) { reject(403, "forbidden"); }
            else if (permission == ReadPermission::rate_limited) { reject(429, "rate_limited"); }
            else { reject(401, "unauthenticated"); }
            return;
        }
        upload_ota(request, stream, std::move(callback), endpoint, upload_busy_,
            [this](auto work) { return executor_.submit(std::move(work)); });
    }
    void ota_status(const drogon::HttpRequestPtr& request, Callback callback, const OtaEndpoint& endpoint) {
        if (closing_ || !request->isOnSecureConnection()) { callback(error(503, "shutting_down")); return; }
        const bool install = request->method() == drogon::Post;
        const auto& origin = request->getHeader("origin");
        if ((install || !origin.empty()) && origin != origin_) { callback(error(403, "origin_forbidden")); return; }
        const auto token = request->getCookie(cookie_name);
        const auto permission = sessions_.authorize(token, Clock::now(), true, SessionAccess::ota_upload);
        if (permission != ReadPermission::allowed) {
            if (permission == ReadPermission::forbidden) { callback(error(403, "forbidden")); }
            else if (permission == ReadPermission::rate_limited) { callback(error(429, "rate_limited")); }
            else { callback(error(401, "unauthenticated")); }
            return;
        }
        const auto& job = request->getHeader("x-ota-job");
        if (!request->body().empty() || !request->query().empty() || !update::ingress::job_identity(job)) {
            callback(error(400, "bad_request")); return;
        }
        const auto deadline = Clock::now() + 500ms;
        auto fallback = callback;
        if (!executor_.submit([this, job, token, deadline, endpoint, install, callback = std::move(callback)] {
            try {
                if (closing_ || Clock::now() >= deadline) { callback(error(503, "updater_unavailable")); return; }
                if (sessions_.authorize(token, Clock::now(), false, SessionAccess::ota_upload) != ReadPermission::allowed) {
                    callback(error(401, "unauthenticated")); return;
                }
                callback(read_ota_status(endpoint, job, deadline, install));
            } catch (const std::exception&) { callback(error(500, "internal_error")); }
        })) { fallback(error(429, "rate_limited")); }
    }
#endif
    void handle(const drogon::HttpRequestPtr& request, Callback callback) {
        const auto path = request->path();
#ifdef SBK_EDGE_WEB_NETWORK
        if (path == wan_path || std::string_view(path).starts_with(wan_operations)) {
            wan_request(request, std::move(callback), path != wan_path);
            return;
        }
        if (path == network_path || path == observed_network_path) {
            network_request(request, std::move(callback), path == observed_network_path ? 2U : 1U);
            return;
        }
#endif
        const auto source = path == production_uart_path ? CapabilitiesSource::production_uart :
            path == production_ports_path ? CapabilitiesSource::production_runtime :
            path == linux_ports_path ? CapabilitiesSource::linux_observer : CapabilitiesSource::simulated;
        const auto failure = [source](int status, const char* reason) { return error(status, reason, source); };
        if (closing_ || !request->isOnSecureConnection()) { callback(failure(503, "shutting_down")); return; }
#ifdef SBK_EDGE_ENABLE_MX05_WEB
        if (path == alarms_path || path == ack_path) { alarm_request(request, std::move(callback), path == ack_path); return; }
#endif
        const bool session = path == "/api/v1/auth/session";
        const bool login_request = session && request->method() == drogon::Post;
        if (login_request) {
            if (request->getHeader("origin") != origin_) { callback(error(403, "origin_forbidden")); return; }
            if (!request->query().empty() || request->getHeader("content-type") != "application/json" || request->body().size() > 2048) {
                callback(error(400, "bad_request")); return;
            }
            if (!sessions_.admit_login(Clock::now())) { callback(error(429, "rate_limited")); return; }
        } else if (session && request->method() == drogon::Delete) {
            if (request->getHeader("origin") != origin_ || !request->body().empty() || !request->query().empty()) {
                callback(error(403, "origin_forbidden")); return;
            }
        } else if (session && request->method() == drogon::Get) {
            // B3: khôi phục phiên khi reload; chỉ đọc cookie, không đọc body login, không tiêu rate credit.
            if (!request->body().empty() || !request->query().empty()) { callback(error(400, "bad_request")); return; }
            const auto info = sessions_.describe_session(request->getCookie(cookie_name), Clock::now());
            if (info.status != 200) { callback(error(401, "unauthenticated")); return; }
            callback(response(200, format_session_info_json(info))); return;
        } else if (session) {
            auto result = error(405, "method_not_allowed"); result->addHeader("Allow", "GET, POST, DELETE"); callback(result); return;
#ifdef SBK_EDGE_WEB_NETWORK
        } else if (path == capabilities_path || path == linux_ports_path || path == production_ports_path ||
                   path == production_uart_path) {
            const auto decision = sessions_.authorize(request->getCookie(cookie_name), Clock::now(), false);
            if (decision != ReadPermission::allowed) {
                callback(permission_error(decision, source));
                return;
            }
            if (request->method() != drogon::Get) {
                auto result = failure(405, "method_not_allowed"); result->addHeader("Allow", "GET"); callback(result); return;
            }
            if (!request->query().empty() || !request->body().empty()) { callback(failure(400, "bad_request")); return; }
            if (!reader_ || source != source_) { callback(failure(503, "source_unavailable")); return; }
#endif
        } else if (path == "/" && has_spa()) {
            callback(spa_response(request)); return;
        } else if (path == "/" || path == "/web.html") {
            if (request->method() != drogon::Get) { callback(error(405, "method_not_allowed")); return; }
            auto out = response(200, page_);
            out->setContentTypeCode(drogon::CT_TEXT_HTML);
            // The demo uses inline handlers/styles; never execute its remote CDN scripts.
            out->addHeader("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
            callback(out); return;
        } else {
            callback(error(405, "method_not_allowed")); return;
        }
        auto request_budget = 500ms;
        if (session) {
            // Login runs the full password KDF on the bounded worker.
            request_budget = login_request ? 3000ms : 2000ms;
        }
        const auto deadline = Clock::now() + request_budget;
        auto fallback = callback;
        if (!executor_.submit([this, request, callback = std::move(callback), deadline, session, failure, source]() mutable {
            try {
                if (closing_ || Clock::now() >= deadline) { callback(failure(504, "request_deadline")); return; }
                if (session && request->method() == drogon::Delete) {
#ifndef SBK_EDGE_HORUS_WEB
                    auto grant = backup_ ? sessions_.grant(request->getCookie(cookie_name), Clock::now(), false,
                        SessionAccess::config_backup) : SessionAuthority::Grant{};
#endif
                    sessions_.logout(request->getCookie(cookie_name));
#ifndef SBK_EDGE_HORUS_WEB
                    if (backup_) { backup_->revoke(std::move(grant)); }
#endif
                    auto out = response(200, "{\"authenticated\":false}");
                    drogon::Cookie cookie(cookie_name, ""); cookie.setPath("/"); cookie.setSecure(true); cookie.setHttpOnly(true);
                    cookie.setSameSite(drogon::Cookie::SameSite::kStrict); cookie.setMaxAge(0); out->addCookie(cookie); callback(out); return;
                }
                if (session) {
                    auto document = detail::parse_web_json(request->body());
                    if (!document.is_object() || document.size() != 2 || !document.at("username").is_string() || !document.at("password").is_string()) {
                        callback(error(400, "bad_request")); return;
                    }
                    auto password = document.at("password").get<std::string>();
                    auto login = sessions_.login(document.at("username").get<std::string>(), password, deadline);
                    OPENSSL_cleanse(password.data(), password.size());
                    if (login.status != 200) { callback(error(login.status, login.reason)); return; }
                    const auto info = sessions_.describe_session(login.token, Clock::now());
                    if (info.status != 200) { callback(error(500, "internal_error")); return; }
                    auto out = response(200, format_session_info_json(info));
                    drogon::Cookie cookie(cookie_name, login.token); cookie.setPath("/"); cookie.setSecure(true); cookie.setHttpOnly(true);
                    cookie.setSameSite(drogon::Cookie::SameSite::kStrict); out->addCookie(cookie); callback(out); return;
                }
#ifdef SBK_EDGE_WEB_NETWORK
                // Recheck expiry and permission at actual execution, after queueing.
                const auto decision = sessions_.authorize(request->getCookie(cookie_name), Clock::now());
                if (decision != ReadPermission::allowed) {
                    callback(permission_error(decision, source)); return;
                }
                auto value = reader_->read();
                callback(Clock::now() >= deadline ? failure(504, "request_deadline") : response(value.status, std::move(value.body)));
#endif
            } catch (const detail::WebJsonError&) { callback(failure(400, "bad_request")); }
              catch (const WebJson::exception&) { callback(failure(400, "bad_request")); }
              catch (...) { callback(failure(500, "internal_error")); }
        })) { fallback(failure(429, "rate_limited")); }
    }
private:
#ifdef SBK_EDGE_WEB_NETWORK
    void wan_request(const drogon::HttpRequestPtr& request, Callback callback, bool status_query) {
        const auto fail = [](int status, const char* reason) { return response(status, wan_error(status, reason).body); };
        const auto denied = [fail](ReadPermission permission) {
            if (permission == ReadPermission::forbidden) { return fail(403, "forbidden"); }
            if (permission == ReadPermission::rate_limited) { return fail(429, "rate_limited"); }
            return fail(401, "unauthenticated");
        };
        if (closing_ || !request->isOnSecureConnection()) { callback(fail(503, "shutting_down")); return; }
        const bool submit = request->method() == drogon::Post && !status_query;
        const auto access = submit || status_query ? SessionAccess::wan_write : SessionAccess::read;
        const auto now = Clock::now();
        const auto admission = sessions_.authorize(request->getCookie(cookie_name), now, false, access);
        if (admission != ReadPermission::allowed) { callback(denied(admission)); return; }
        if (request->method() != drogon::Get && !submit) {
            auto result = fail(405, "method_not_allowed");
            result->addHeader("Allow", status_query ? "GET" : "GET, POST");
            callback(result);
            return;
        }
        if (submit && request->getHeader("origin") != origin_) { callback(fail(403, "origin_forbidden")); return; }
        if (!request->query().empty() || (submit ? request->getHeader("content-type") != "application/json" ||
            request->body().empty() || request->body().size() > 2048 : !request->body().empty())) {
            callback(fail(400, "bad_request"));
            return;
        }
        if (!wan_) { callback(fail(503, "wan_unavailable")); return; }
        const auto deadline = now + 500ms;
        const auto fallback = callback;
        if (!executor_.submit([this, request, callback = std::move(callback), deadline, fail, denied, access, submit, status_query] {
            const auto now = Clock::now();
            if (closing_) { callback(fail(503, "shutting_down")); return; }
            if (now >= deadline) { callback(fail(504, "request_deadline")); return; }
            auto grant = sessions_.grant(request->getCookie(cookie_name), now, true, access);
            if (grant.permission != ReadPermission::allowed) { callback(denied(grant.permission)); return; }
            const auto limit = std::min(deadline, grant.expires);
            try {
                const auto id = status_query ? std::string_view(request->path()).substr(wan_operations.size()) :
                    std::string_view(request->getHeader("idempotency-key"));
                auto result = submit || status_query ? wan_->operation(std::move(grant.account), id,
                    request->getHeader("if-match"), request->body(), submit, limit) : wan_->read(limit);
                if (Clock::now() >= limit) { callback(fail(504, "request_deadline")); return; }
                auto out = response(result.status, std::move(result.body));
                if (!result.etag.empty()) { out->addHeader("ETag", std::move(result.etag)); }
                if (!result.location.empty()) { out->addHeader("Location", std::move(result.location)); }
                callback(out);
            } catch (...) { callback(fail(500, "internal_error")); }
        })) { fallback(fail(429, "rate_limited")); }
    }

#endif
#ifdef SBK_EDGE_ENABLE_MX05_WEB
    void alarm_request(const drogon::HttpRequestPtr& request, Callback callback, bool ack) {
        const auto fail = [](int status, const char* reason) {
            return response(status, capabilities_unavailable(reason).body);
        };
        const auto denied = [fail](ReadPermission permission) {
            if (permission == ReadPermission::forbidden) { return fail(403, "forbidden"); }
            if (permission == ReadPermission::rate_limited) { return fail(429, "rate_limited"); }
            return fail(401, "unauthenticated");
        };
        if (!alarms_) { callback(fail(404, "not_found")); return; }
        const auto began = Clock::now();
        const auto access = ack ? SessionAccess::alarm_ack : SessionAccess::alarm_read;
        const auto admission = sessions_.authorize(request->getCookie(cookie_name), began, false, access);
        if (admission != ReadPermission::allowed) { callback(denied(admission)); return; }
        if (request->method() != (ack ? drogon::Post : drogon::Get)) {
            auto out = fail(405, "method_not_allowed"); out->addHeader("Allow", ack ? "POST" : "GET"); callback(out); return;
        }
        if (ack && request->getHeader("origin") != origin_) { callback(fail(403, "origin_forbidden")); return; }
        if (!request->query().empty() || (ack ? request->getHeader("content-type") != "application/json" ||
            request->body().size() > 512 : !request->body().empty())) { callback(fail(400, "bad_request")); return; }
        const auto deadline = began + 500ms;
        auto fallback = callback;
        if (!executor_.submit([this, request, callback = std::move(callback), deadline, ack, access, fail, denied] {
            try {
                if (closing_) { callback(fail(503, "shutting_down")); return; }
                std::optional<ipc::manager_config::AlarmAckRequest> token;
                if (ack) { token = parse_alarm_ack(request->body()); }
                const auto now = Clock::now();
                if (now >= deadline) { callback(fail(504, "request_deadline")); return; }
                auto grant = sessions_.grant(request->getCookie(cookie_name), now, true, access);
                if (grant.permission != ReadPermission::allowed) { callback(denied(grant.permission)); return; }
                const auto limit = std::min(deadline, grant.expires);
                if (token) { token->account = std::move(grant.account); }
                auto result = token ? alarms_->acknowledge(std::move(*token), limit) : alarms_->read(grant.alarm_ack, limit);
                callback(Clock::now() >= limit ? fail(504, "request_deadline") : response(result.status, std::move(result.body)));
            } catch (const detail::WebJsonError&) { callback(fail(400, "bad_request")); }
              catch (const WebJson::exception&) { callback(fail(400, "bad_request")); }
              catch (...) { callback(fail(500, "internal_error")); }
        })) { fallback(fail(429, "rate_limited")); }
    }

#endif
#ifdef SBK_EDGE_WEB_NETWORK
    void network_request(const drogon::HttpRequestPtr& request, Callback callback, unsigned version) {
        const auto fail = [version](int status, const char* reason) {
            auto result = network_error(status, reason, version);
            return response(result.status, std::move(result.body));
        };
        if (closing_ || !request->isOnSecureConnection()) { callback(fail(503, "shutting_down")); return; }
        const auto admitted = sessions_.authorize(request->getCookie(cookie_name), Clock::now(), false);
        if (admitted != ReadPermission::allowed) {
            callback(admitted == ReadPermission::forbidden ? fail(403, "forbidden") : fail(401, "unauthenticated"));
            return;
        }
        if (request->method() != drogon::Get) {
            auto result = fail(405, "method_not_allowed");
            result->addHeader("Allow", "GET");
            callback(result);
            return;
        }
        if (!request->query().empty() || !request->body().empty()) { callback(fail(400, "bad_request")); return; }
        if (!network_ || !reader_) { callback(fail(503, "source_unavailable")); return; }
        const auto deadline = Clock::now() + 500ms;
        const auto fallback = callback;
        if (!executor_.submit([this, request, callback = std::move(callback), deadline, fail, version] {
            const auto now = Clock::now();
            if (closing_) { callback(fail(503, "shutting_down")); return; }
            if (now >= deadline) { callback(fail(504, "request_deadline")); return; }
            const auto grant = sessions_.grant(request->getCookie(cookie_name), now, true, SessionAccess::read);
            switch (grant.permission) {
                case ReadPermission::unauthenticated: callback(fail(401, "unauthenticated")); return;
                case ReadPermission::forbidden: callback(fail(403, "forbidden")); return;
                case ReadPermission::rate_limited: callback(fail(429, "rate_limited")); return;
                case ReadPermission::allowed: break;
            }
            const auto limit = std::min(deadline, grant.expires);
            try {
                auto result = network_->read(*reader_, limit, version);
                callback(Clock::now() >= limit ? fail(504, "request_deadline") : response(result.status, std::move(result.body)));
            } catch (...) {
                callback(fail(500, "internal_error"));
            }
        })) { fallback(fail(429, "rate_limited")); }
    }

    CapabilitiesSource source_{CapabilitiesSource::simulated};
    std::unique_ptr<HardwareCapabilities> reader_;
#endif
    SessionAuthority sessions_;
#ifdef SBK_EDGE_WEB_API_ROUTER
    static const char* method_name(drogon::HttpMethod method) noexcept {
        return method == drogon::Get ? "GET" : method == drogon::Post ? "POST" : method == drogon::Delete ? "DELETE" : "OTHER";
    }
    std::unique_ptr<WebStack> stack_;
#endif
    std::string origin_, page_;
#ifdef SBK_EDGE_ENABLE_MX05_WEB
    std::unique_ptr<Mx05Alarms> alarms_;
#endif
#ifndef SBK_EDGE_HORUS_WEB
    std::unique_ptr<ConfigBackupWeb> backup_;
#endif
#ifdef SBK_EDGE_WEB_NETWORK
    std::unique_ptr<NetworkView> network_;
    std::unique_ptr<WanView> wan_;
#endif
    detail::Executor executor_;
    std::atomic<bool> closing_{false};
#ifdef SBK_EDGE_OTA_UPLOAD
    std::shared_ptr<std::atomic_bool> upload_busy_ = std::make_shared<std::atomic_bool>(false);
#endif
};
}

int main(int argc, char** argv) {
    if (argc != 3 || std::string_view(argv[1]) != "--config") { return 2; }
    const char* stage = "config";
    try {
        platform::linux::ProcessSignalBridge signals;
        SecureInput config(argv[2], 16384);
        const auto settings = detail::parse_web_json(config.contents());
#ifdef SBK_EDGE_HORUS_WEB
        std::size_t config_fields = 9;
        const bool ota_mode = settings.contains("ota_upload");
#ifdef SBK_EDGE_HORUS_WAN_BENCH
        const bool wan_mode = settings.contains("runtime") && settings.contains("network_read") && settings.contains("wan_write");
        if (wan_mode) { config_fields += 3; }
#else
        constexpr bool wan_mode = false;
#endif
        if (!settings.contains("lan") || ota_mode == wan_mode) {
            throw std::runtime_error("web_config_invalid");
        }
#else
        std::size_t config_fields = settings.contains("lan") ? 11 : 10;
        if (settings.contains("network_read")) { ++config_fields; }
        if (settings.contains("wan_write")) { ++config_fields; }
        if (settings.contains("op03")) { ++config_fields; }
#ifdef SBK_EDGE_WEB_API_ROUTER
        for (const char* key : {"web_dist_dir", "ota_job_store_dir", "ota_slots", "commissioning_enabled", "commissioning_site_id"}) {
            if (settings.contains(key)) { ++config_fields; }
        }
#endif
#endif
#ifdef SBK_EDGE_ENABLE_MX05_WEB
        if (settings.contains("mx05")) { ++config_fields; }
#endif
#ifdef SBK_EDGE_OTA_UPLOAD
        std::optional<OtaEndpoint> ota_endpoint;
        if (settings.contains("ota_upload")) {
            ++config_fields;
            const auto& ota = settings.at("ota_upload");
            if (ota.size() != 2 || !ota.at("uid").is_number_unsigned() ||
                    ota.at("uid").get<std::uint64_t>() > std::numeric_limits<uid_t>::max()) {
                throw std::runtime_error("web_config_invalid");
            }
            ota_endpoint = OtaEndpoint{ota.at("socket").get<std::string>(), ota.at("uid").get<uid_t>()};
#ifdef SBK_EDGE_HORUS_WEB
            if (ota_endpoint->uid != 0 || ota_endpoint->socket != horus_ota_socket) {
                throw std::runtime_error("web_config_invalid");
            }
#else
            sockaddr_un address{};
            if (!update::ingress::socket_address(ota_endpoint->socket, address)) { throw std::runtime_error("web_config_invalid"); }
#endif
        }
#endif
        if (!settings.is_object() || settings.size() != config_fields || !settings.at("schema_version").is_number_unsigned() ||
            settings.at("schema_version").get<std::uint64_t>() != 1 || !settings.at("listen_port").is_number_unsigned()) {
            throw std::runtime_error("web_config_invalid");
        }
        const auto port = settings.at("listen_port").get<std::uint64_t>();
#ifdef SBK_EDGE_HORUS_WEB
        if (port != 443) { throw std::runtime_error("web_config_invalid"); }
#endif
        if (port == 0 || port > 65535 || !settings.at("session_ttl_seconds").is_number_unsigned() ||
            !settings.at("session_idle_seconds").is_number_unsigned()) { throw std::runtime_error("web_config_invalid"); }
        const auto ttl = settings.at("session_ttl_seconds").get<std::uint64_t>();
        const auto idle = settings.at("session_idle_seconds").get<std::uint64_t>();
        if (ttl < 2 || ttl > 900 || idle < 1 || idle > ttl) { throw std::runtime_error("web_config_invalid"); }
        const auto origin = settings.at("origin").get<std::string>();
        const auto listener = web_listener(settings, port, origin);
        if (!listener.interface.empty()) {
            stage = "lan_address";
            require_lan_address(listener);
        }
        stage = "tls_input";
        SecureInput certificate(settings.at("tls_cert_file").get<std::string>(), 65536, false);
        SecureInput key(settings.at("tls_key_file").get<std::string>(), 65536);
        SecureInput users(settings.at("auth_file").get<std::string>(), 16384);
#ifdef SBK_EDGE_HORUS_WEB
        SecureInput page("/usr/share/sbk-edge/horus-ota.html", 32768, false, 0, 0755);
#else
        SecureInput page(settings.at("web_file").get<std::string>(), 1024 * 1024, false);
#endif
        std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> check(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
        if (!check || SSL_CTX_use_certificate_chain_file(check.get(), certificate.descriptor_path().c_str()) != 1 ||
            SSL_CTX_use_PrivateKey_file(check.get(), key.descriptor_path().c_str(), SSL_FILETYPE_PEM) != 1 || SSL_CTX_check_private_key(check.get()) != 1) { throw std::runtime_error("web_tls_invalid"); }
        auto* cert = SSL_CTX_get0_certificate(check.get());
        if (!cert || X509_cmp_current_time(X509_get0_notBefore(cert)) >= 0 || X509_cmp_current_time(X509_get0_notAfter(cert)) <= 0) { throw std::runtime_error("web_tls_invalid"); }
        if (!listener.interface.empty() && X509_check_ip_asc(cert, listener.address.c_str(), 0) != 1) {
            throw std::runtime_error("web_tls_invalid");
        }
        Service service(users.contents(), std::chrono::seconds(ttl), std::chrono::seconds(idle), origin, page.contents());
#if defined(SBK_EDGE_WEB_API_ROUTER) && !defined(SBK_EDGE_HORUS_WEB)
        {
            WebStackConfig stack;
            const auto text = [&settings](const char* key) -> const std::string& {
                if (!settings.at(key).is_string()) { throw std::runtime_error("web_config_invalid"); }
                return settings.at(key).get_ref<const std::string&>();
            };
            if (settings.contains("web_dist_dir")) { stack.web_dist_dir = text("web_dist_dir"); }
            // ota_job_store_dir và ota_slots đi cùng nhau; thiếu một trong hai là cấu hình sai (fail-closed).
            if (settings.contains("ota_job_store_dir") != settings.contains("ota_slots")) { throw std::runtime_error("web_config_invalid"); }
            if (settings.contains("ota_job_store_dir")) {
                const auto& dir = text("ota_job_store_dir");
                const auto& slots = settings.at("ota_slots");
                if (dir.empty() || !slots.is_object() || slots.size() != 5) { throw std::runtime_error("web_config_invalid"); }
                const auto slot = [&slots](const char* key) -> std::string {
                    if (!slots.contains(key) || !slots.at(key).is_string()) { throw std::runtime_error("web_config_invalid"); }
                    return slots.at(key).get<std::string>();
                };
                stack.ota_state_dir = dir;
                stack.ota_initial_slots = update::OtaSlotState{slot("active_slot"), slot("inactive_slot"), slot("last_good_slot"),
                    slot("current_version"), slot("last_good_version")};
                // Chưa có Runtime maintenance peer trong Manager web: POST .../maintenance trả 503 cho tới khi được nối.
            }
            if (settings.contains("commissioning_site_id") && !settings.contains("commissioning_enabled")) {
                throw std::runtime_error("web_config_invalid");
            }
            if (settings.contains("commissioning_enabled")) {
                if (!settings.at("commissioning_enabled").is_boolean()) { throw std::runtime_error("web_config_invalid"); }
                stack.enable_commissioning = settings.at("commissioning_enabled").get<bool>();
                if (settings.contains("commissioning_site_id")) {
                    stack.site_id = text("commissioning_site_id");
                    if (stack.site_id.empty() || stack.site_id.size() > 64) { throw std::runtime_error("web_config_invalid"); }
                }
            }
            service.use_web_stack(std::move(stack));
        }
#endif
#ifdef SBK_EDGE_ENABLE_MX05_WEB
        stage = "authority_start";
        if (settings.contains("mx05")) { service.use_alarms(settings.at("mx05")); }
#endif
#ifdef SBK_EDGE_HORUS_WAN_BENCH
        if (wan_mode) {
            stage = "runtime_input";
            auto options = runtime_options(settings.at("runtime"));
            if (!options.require_linux_ports || options.resource_profile != ipc::ResourceProfile::low_memory_256_mib) {
                throw std::runtime_error("web_config_invalid");
            }
            service.use_runtime(std::move(options), settings);
        }
#elif !defined(SBK_EDGE_HORUS_WEB)
        stage = "runtime_input";
        auto options = runtime_options(settings.at("runtime"));
        if (settings.contains("op03")) {
            if (listener.interface.empty() || port != 443) { throw std::runtime_error("op03_requires_https_lan"); }
            service.use_backup(settings.at("op03"));
        }
        service.use_runtime(std::move(options), settings);
#endif
        auto& app = drogon::app();
        stage = "https_start";
        app.disableSession().disableSigtermHandling().enableGzip(false).setThreadNum(1).setLogLevel(trantor::Logger::kError)
            // Only the explicitly registered, preloaded Web page is public.
            .setFileTypes({}).setImplicitPageEnable(false)
            .setDefaultHandler([](const drogon::HttpRequestPtr&, Callback&& callback) { callback(error(404, "not_found")); })
            .setClientMaxBodySize(4096).setClientMaxMemoryBodySize(4096)
            .setMaxConnectionNum(32).setMaxConnectionNumPerIP(8).setIdleConnectionTimeout(5)
            // Drogon rejects when pending + incoming >= the configured value.
            .setPipeliningRequestsNumber(2).setKeepaliveRequestsNumber(32);
        if (!listener.interface.empty()) {
            app.setBeforeListenSockOptCallback([interface = listener.interface](int fd) {
                if (::setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, interface.c_str(),
                    static_cast<socklen_t>(interface.size() + 1)) != 0) {
                    // Drogon calls this on an I/O thread before listen(). Never open an unpinned socket.
                    std::fputs("manager_web_failed:lan_socket_binding\n", stderr);
                    std::_Exit(EXIT_FAILURE);
                }
            });
        }
        app.addListener(listener.address, static_cast<std::uint16_t>(port), true, certificate.descriptor_path(), key.descriptor_path(), false,
            {{"MinProtocol", "TLSv1.2"}});
#ifdef SBK_EDGE_HORUS_WEB
        if (ota_mode) {
            app.addListener(listener.address, 80);
            app.registerSyncAdvice([destination = origin + "/"](const drogon::HttpRequestPtr& request) -> drogon::HttpResponsePtr {
                if (request->isOnSecureConnection()) { return nullptr; }

                auto reply = drogon::HttpResponse::newHttpResponse();
                reply->setCloseConnection(true);
                reply->addHeader("Cache-Control", "no-store");
                if (request->method() != drogon::Get && request->method() != drogon::Head) {
                    reply->setStatusCode(drogon::k405MethodNotAllowed);
                    reply->addHeader("Allow", "GET, HEAD");
                    return reply;
                }

                const auto& length = request->getHeader("content-length");
                if ((!length.empty() && length != "0") || !request->getHeader("transfer-encoding").empty()) {
                    reply->setStatusCode(drogon::k400BadRequest);
                    return reply;
                }
                reply->setStatusCode(drogon::k302Found);
                reply->addHeader("Location", destination);
                return reply;
            });
        }
#endif
        const auto dispatch = [&service](const drogon::HttpRequestPtr& request, Callback&& callback) {
            service.handle(request, std::move(callback));
        };
        for (const auto* path : {
#ifndef SBK_EDGE_HORUS_WEB
                 capabilities_path.data(), linux_ports_path.data(), production_ports_path.data(),
                 production_uart_path.data(), network_path.data(), observed_network_path.data(), wan_path.data(),
#endif
#ifdef SBK_EDGE_ENABLE_MX05_WEB
                 alarms_path.data(), ack_path.data(),
#endif
                 "/api/v1/auth/session", "/", "/web.html"}) {
            app.registerHandler(path, dispatch);
        }
#ifndef SBK_EDGE_HORUS_WEB
        app.registerHandlerViaRegex("^/api/v2/network/wan/operations/[0-9a-f]{32}$", dispatch);
        if (auto* backup = service.backup()) {
            app.enableRequestStream().setClientMaxBodySize(manager::config_backup_max_bytes);
            app.registerSyncAdvice(config_backup_body_limit);
            const auto handle_backup = [backup](const drogon::HttpRequestPtr& request, Callback&& callback) {
                backup->request(request, std::move(callback));
            };
            app.registerHandler(std::string(backup_export_path), handle_backup);
            app.registerHandler(std::string(backup_restore_path), handle_backup);
            app.registerHandlerViaRegex("^/api/v1/config-backup/operations/[0-9a-f]{32}$", handle_backup);
            app.registerHandler(std::string(backup_preview_path), [backup](const drogon::HttpRequestPtr& request,
                drogon::RequestStreamPtr&& stream, Callback&& callback) {
                backup->preview(request, stream, std::move(callback));
            }, {drogon::Post});
        }
#elif defined(SBK_EDGE_HORUS_WAN_BENCH)
        if (wan_mode) {
            for (const auto* path : {linux_ports_path.data(), network_path.data(), observed_network_path.data(), wan_path.data()}) {
                app.registerHandler(path, dispatch);
            }
            app.registerHandlerViaRegex("^/api/v2/network/wan/operations/[0-9a-f]{32}$", dispatch);
        }
#endif
#ifdef SBK_EDGE_OTA_UPLOAD
        if (ota_endpoint) {
#ifdef SBK_EDGE_HORUS_WEB
            app.enableRequestStream().setClientMaxBodySize(ota_web_limit);
            app.registerHandler(std::string(ota_install_path),
                [&service, endpoint = *ota_endpoint](const drogon::HttpRequestPtr& request, Callback&& callback) {
                    service.ota_status(request, std::move(callback), endpoint);
                }, {drogon::Post});
#else
            app.enableRequestStream().setClientMaxBodySize(update::ingress::maximum_bytes);
#endif
            app.registerSyncAdvice(ota_body_limit);
            app.registerHandler(std::string(ota_upload_path),
                [&service, endpoint = *ota_endpoint](const drogon::HttpRequestPtr& request,
                    drogon::RequestStreamPtr&& stream, Callback&& callback) {
                    service.upload(request, stream, std::move(callback), endpoint);
                }, {drogon::Post});
            app.registerHandler(std::string(ota_status_path),
                [&service, endpoint = std::move(*ota_endpoint)](const drogon::HttpRequestPtr& request, Callback&& callback) {
                    service.ota_status(request, std::move(callback), endpoint);
                }, {drogon::Get});
        }
#endif
#if defined(SBK_EDGE_WEB_API_ROUTER) && !defined(SBK_EDGE_HORUS_WEB)
        {
            const auto api = [&service](const drogon::HttpRequestPtr& request, Callback&& callback) {
                service.api_request(request, std::move(callback));
            };
            for (const auto* path : {"/api/v1/auth/password", "/api/v1/auth/accounts", "/api/v1/auth/accounts/reset-password",
                     "/api/v1/auth/accounts/state", "/api/v1/tls/validate", "/api/v1/support/sessions",
                     "/api/v1/commissioning/status", "/api/v1/commissioning/bindings", "/api/v1/commissioning/report",
                     "/api/v1/ota/jobs", "/api/v1/telemetry/snapshot", "/api/v1/devices", "/api/v1/control/intents",
                     "/api/v1/history"}) {
                app.registerHandler(path, api);
            }
            app.registerHandlerViaRegex("^/api/v1/support/sessions/[A-Za-z0-9._-]{1,128}$", api);
            app.registerHandlerViaRegex("^/api/v1/control/intents/[A-Za-z0-9._-]{1,128}$", api);
            app.registerHandlerViaRegex("^/api/v1/ota/jobs/[A-Za-z0-9._-]{1,128}(/maintenance|/cancel)?$", api);
            if (service.has_spa()) {
                const auto spa = [&service](const drogon::HttpRequestPtr& request, Callback&& callback) {
                    callback(service.spa_response(request));
                };
                for (const auto* path : {"/login", "/status", "/ports", "/devices", "/control", "/history", "/reports",
                         "/network", "/alarms", "/settings", "/system", "/support", "/commissioning", "/ota"}) {
                    app.registerHandler(path, spa);
                }
                app.registerHandlerViaRegex("^/assets/[A-Za-z0-9._/-]+$", spa);
            }
        }
#endif
        app.registerBeginningAdvice([port] { std::cout << WebJson{{"event", "starting"}, {"port", port}}.dump() << std::endl; });
        std::jthread watcher([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (signals.received_signal() != 0) { service.stop(); app.quit(); return; }
                signals.wait_until(Clock::now() + 50ms);
            }
        });
        app.run();
        watcher.request_stop(); watcher.join(); service.stop();
        return 0;
    } catch (...) { std::cerr << "manager_web_failed:" << stage << '\n'; return 1; }
}
