#include <sbk_edge/manager/web/api_router.hpp>

#include <sbk_edge/commissioning/commissioning_engine.hpp>
#include <sbk_edge/manager/web/tls_credential_check.hpp>
#include <sbk_edge/update/job_service.hpp>

#include "strict_json.hpp"

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sbk::edge::manager::web {
namespace {

using Json = nlohmann::json;
using Clock = SessionAuthority::Clock;
namespace comm = sbk::edge::commissioning;
namespace upd = sbk::edge::update;

enum class Route {
    none,
    password,
    accounts,
    reset_password,
    account_state,
    tls_validate,
    support_sessions,
    support_session,
    commissioning_status,
    commissioning_bindings,
    commissioning_report,
    ota_jobs,
    ota_job,
    ota_maintenance,
    ota_cancel,
    telemetry_snapshot,
    devices,
    control_intents,
    control_intent,
    history
};

struct Match {
    Route route{Route::none};
    std::string id;
};

[[nodiscard]] bool valid_route_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 128 || id.find("..") != std::string_view::npos) { return false; }
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.';
    });
}

[[nodiscard]] Match match_path(std::string_view path) {
    if (const auto q = path.find('?'); q != std::string_view::npos) { path = path.substr(0, q); }
    static constexpr std::array<std::pair<std::string_view, Route>, 13> exact{{
        {"/api/v1/auth/password", Route::password},
        {"/api/v1/auth/accounts", Route::accounts},
        {"/api/v1/auth/accounts/reset-password", Route::reset_password},
        {"/api/v1/auth/accounts/state", Route::account_state},
        {"/api/v1/tls/validate", Route::tls_validate},
        {"/api/v1/support/sessions", Route::support_sessions},
        {"/api/v1/commissioning/status", Route::commissioning_status},
        {"/api/v1/commissioning/bindings", Route::commissioning_bindings},
        {"/api/v1/commissioning/report", Route::commissioning_report},
        {"/api/v1/telemetry/snapshot", Route::telemetry_snapshot},
        {"/api/v1/devices", Route::devices},
        {"/api/v1/control/intents", Route::control_intents},
        {"/api/v1/history", Route::history}}};
    for (const auto& [text, route] : exact) {
        if (path == text) { return {route, {}}; }
    }
    if (path == "/api/v1/ota/jobs") { return {Route::ota_jobs, {}}; }
    constexpr std::string_view intent_prefix = "/api/v1/control/intents/";
    if (path.starts_with(intent_prefix)) {
        const auto id = path.substr(intent_prefix.size());
        if (valid_route_id(id)) { return {Route::control_intent, std::string(id)}; }
        return {};
    }
    constexpr std::string_view support_prefix = "/api/v1/support/sessions/";
    if (path.starts_with(support_prefix)) {
        const auto id = path.substr(support_prefix.size());
        if (valid_route_id(id)) { return {Route::support_session, std::string(id)}; }
        return {};
    }
    constexpr std::string_view ota_prefix = "/api/v1/ota/jobs/";
    if (path.starts_with(ota_prefix)) {
        auto rest = path.substr(ota_prefix.size());
        Route route = Route::ota_job;
        for (const auto& [suffix, r] : {std::pair<std::string_view, Route>{"/maintenance", Route::ota_maintenance},
                 std::pair<std::string_view, Route>{"/cancel", Route::ota_cancel}}) {
            if (rest.size() > suffix.size() && rest.ends_with(suffix)) {
                rest = rest.substr(0, rest.size() - suffix.size());
                route = r;
                break;
            }
        }
        if (valid_route_id(rest)) { return {route, std::string(rest)}; }
    }
    return {};
}

[[nodiscard]] bool method_allowed(Route route, std::string_view method) noexcept {
    switch (route) {
        case Route::accounts:
        case Route::commissioning_status:
        case Route::commissioning_report:
        case Route::ota_job:
        case Route::telemetry_snapshot:
        case Route::devices:
        case Route::control_intent:
        case Route::history: return method == "GET";
        case Route::password:
        case Route::reset_password:
        case Route::account_state:
        case Route::tls_validate:
        case Route::commissioning_bindings:
        case Route::ota_maintenance:
        case Route::ota_cancel:
        case Route::control_intents: return method == "POST";
        case Route::support_sessions:
        case Route::ota_jobs: return method == "GET" || method == "POST";
        case Route::support_session: return method == "DELETE";
        case Route::none: return false;
    }
    return false;
}

std::string dump(const Json& json) { return json.dump(-1, ' ', false, Json::error_handler_t::replace); }

WebHttpResponse reply(int status, const Json& body) {
    WebHttpResponse out;
    out.status = status;
    out.body = dump(body);
    return out;
}
WebHttpResponse reply_raw(int status, std::string body) {
    WebHttpResponse out;
    out.status = status;
    out.body = std::move(body);
    return out;
}
WebHttpResponse fail(int status, std::string_view reason) { return reply(status, Json{{"error", std::string(reason)}}); }
WebHttpResponse fail_reason(int status, const char* reason) { return fail(status, reason != nullptr ? reason : "error"); }

// Chuỗi bí mật: xóa sạch bộ nhớ khi rời phạm vi.
struct Secret {
    std::string value;
    Secret() = default;
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;
    ~Secret() { OPENSSL_cleanse(value.data(), value.size()); }
};
// Chép giá trị ra Secret rồi xóa luôn bản gốc nằm trong JSON.
void take_secret(Json& doc, const char* key, Secret& out) {
    auto& text = doc.at(key).get_ref<std::string&>();
    out.value = text;
    OPENSSL_cleanse(text.data(), text.size());
}

// Object chặt: chỉ cho phép các khóa đã biết, thiếu khóa bắt buộc hoặc khóa lạ -> false.
[[nodiscard]] bool object_keys(const Json& doc, std::initializer_list<const char*> required,
                               std::initializer_list<const char*> optional = {}) {
    if (!doc.is_object()) { return false; }
    for (const char* key : required) {
        if (!doc.contains(key)) { return false; }
    }
    for (const auto& item : doc.items()) {
        const auto& name = item.key();
        const auto known = [&](const char* k) { return name == k; };
        if (std::none_of(required.begin(), required.end(), known) && std::none_of(optional.begin(), optional.end(), known)) {
            return false;
        }
    }
    return true;
}
[[nodiscard]] bool string_field(const Json& doc, const char* key) { return doc.contains(key) && doc.at(key).is_string(); }

[[nodiscard]] std::int64_t steady_ms(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
}

struct Auth {
    std::optional<WebHttpResponse> denied;
    SessionAuthority::Grant grant;
};

Auth authorize(SessionAuthority& sessions, const WebHttpRequest& request, SessionAccess access) {
    Auth out;
    out.grant = sessions.grant_in_zone(request.token, request.zone, request.now, true, access);
    switch (out.grant.permission) {
        case ReadPermission::allowed: break;
        case ReadPermission::unauthenticated: out.denied = fail(401, "unauthenticated"); break;
        case ReadPermission::forbidden: out.denied = fail(403, "forbidden"); break;
        case ReadPermission::rate_limited: out.denied = fail(429, "rate_limited"); break;
    }
    return out;
}

[[nodiscard]] std::optional<SessionAccess> scope_from_name(std::string_view name) noexcept {
    for (const auto access : {SessionAccess::read, SessionAccess::ota_upload, SessionAccess::alarm_read, SessionAccess::alarm_ack,
             SessionAccess::wan_write, SessionAccess::config_backup, SessionAccess::config_write,
             SessionAccess::control_write, SessionAccess::account_admin, SessionAccess::password_change}) {
        if (to_string(access) == name) { return access; }
    }
    return std::nullopt;
}

Json snapshot_json(const upd::OtaJobSnapshot& s) {
    return {{"stage", upd::to_string(s.stage)}, {"job_id", s.job_id}, {"source", upd::to_string(s.source)},
        {"release_id", s.release_id}, {"target_version", s.target_version}, {"artifact_sha256", s.artifact_sha256},
        {"artifact_bytes", s.artifact_bytes}, {"target_slot", s.target_slot}, {"active_slot", s.active_slot},
        {"last_good_slot", s.last_good_slot}, {"progress_percent", s.progress_percent},
        {"boot_attempts_used", s.boot_attempts_used}, {"max_boot_attempts", s.max_boot_attempts},
        {"error_code", s.error_code}, {"error_detail", s.error_detail}, {"revision", s.revision},
        {"stage_entered_at_ms", s.stage_entered_at_ms}};
}
WebHttpResponse job_reply(const upd::JobApiResponse& r) {
    return reply(r.status, Json{{"status", r.status}, {"accepted", r.accepted}, {"idempotent_replay", r.idempotent_replay},
        {"reason", r.reason}, {"stage", upd::to_string(r.snapshot.stage)}, {"job_id", r.snapshot.job_id},
        {"revision", r.snapshot.revision}});
}

// Body rỗng được coi là {} (các thao tác chỉ có tham số tùy chọn).
Json parse_optional_object(const std::string& body) {
    if (body.empty()) { return Json::object(); }
    return detail::parse_web_json(body);
}

}  // namespace

WebApiRouter::WebApiRouter(WebApiServices services) : services_(std::move(services)) {
    if (services_.sessions == nullptr) { throw std::invalid_argument("web_api_sessions_required"); }
}

bool WebApiRouter::handles_path(std::string_view path) const noexcept {
    try { return match_path(path).route != Route::none; } catch (...) { return false; }
}

namespace {
struct Ctx {
    SessionAuthority& sessions;
    comm::CommissioningEngine* commissioning;
    upd::OtaJobService* ota;
    const std::string& site_id;
    const WebApiServices& services;
    const WebHttpRequest& request;
};

WebHttpResponse handle_password(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::password_change);
    if (auth.denied) { return *auth.denied; }
    auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"current_password", "new_password"}) || !string_field(doc, "current_password") ||
        !string_field(doc, "new_password")) {
        return fail(400, "invalid_request");
    }
    Secret current, next;
    take_secret(doc, "current_password", current);
    take_secret(doc, "new_password", next);
    auto result = c.sessions.change_password(c.request.token, c.request.zone, current.value, next.value, c.request.now, c.request.deadline);
    if (result.status != 200) { return fail_reason(result.status, result.reason); }
    auto out = reply(200, Json{{"status", "ok"}});
    out.rotated_session_token = std::move(result.rotated_token);
    return out;
}

WebHttpResponse handle_accounts(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    return reply_raw(200, format_accounts_json(c.sessions.list_accounts(c.request.now), c.sessions.account_audit_log()));
}

WebHttpResponse handle_reset_password(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"username", "new_password"}) || !string_field(doc, "username") || !string_field(doc, "new_password")) {
        return fail(400, "invalid_request");
    }
    Secret next;
    take_secret(doc, "new_password", next);
    const auto result = c.sessions.admin_reset_password(c.request.token, c.request.zone, doc.at("username").get<std::string>(),
        next.value, c.request.now, c.request.deadline);
    if (result.status != 200) { return fail_reason(result.status, result.reason); }
    return reply(200, Json{{"status", "ok"}});
}

WebHttpResponse handle_account_state(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    const auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"username"}, {"disabled", "role"}) || !string_field(doc, "username") ||
        (!doc.contains("disabled") && !doc.contains("role")) ||
        (doc.contains("disabled") && !doc.at("disabled").is_boolean()) || (doc.contains("role") && !doc.at("role").is_string())) {
        return fail(400, "invalid_request");
    }
    const auto user = doc.at("username").get<std::string>();
    if (doc.contains("disabled")) {
        const auto r = c.sessions.admin_set_account_disabled(c.request.token, c.request.zone, user, doc.at("disabled").get<bool>(), c.request.now);
        if (r.status != 200) { return fail_reason(r.status, r.reason); }
    }
    if (doc.contains("role")) {
        const auto r = c.sessions.admin_set_account_role(c.request.token, c.request.zone, user, doc.at("role").get<std::string>(), c.request.now);
        if (r.status != 200) { return fail_reason(r.status, r.reason); }
    }
    return reply(200, Json{{"status", "ok"}});
}

WebHttpResponse handle_tls_validate(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"cert_pem", "key_pem"}) || !string_field(doc, "cert_pem") || !string_field(doc, "key_pem")) {
        return fail(400, "invalid_request");
    }
    Secret key;
    take_secret(doc, "key_pem", key);
    const auto report = validate_tls_keypair_pem(doc.at("cert_pem").get_ref<const std::string&>(), key.value, c.request.now_utc);
    return reply(report.valid ? 200 : 400, Json{{"valid", report.valid}, {"reason", report.reason}, {"subject", report.subject},
        {"sha256_fingerprint_hex", report.sha256_fingerprint_hex}, {"not_before_epoch", report.not_before_epoch},
        {"not_after_epoch", report.not_after_epoch}, {"key_bits", report.key_bits}});
}

WebHttpResponse handle_support_list(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    return reply_raw(200, format_support_sessions_json(c.sessions.list_support_sessions(c.request.now), c.sessions.support_audit_log(), c.request.now));
}

WebHttpResponse handle_support_create(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    const auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"support_actor", "ticket_id", "scopes"}, {"ttl_seconds"}) || !string_field(doc, "support_actor") ||
        !string_field(doc, "ticket_id") || !doc.at("scopes").is_array() || doc.at("scopes").size() > 16) {
        return fail(400, "invalid_request");
    }
    SupportSessionRequest req;
    req.support_actor = doc.at("support_actor").get<std::string>();
    req.ticket_id = doc.at("ticket_id").get<std::string>();
    for (const auto& item : doc.at("scopes")) {
        const auto scope = item.is_string() ? scope_from_name(item.get_ref<const std::string&>()) : std::nullopt;
        if (!scope) { return fail(400, "invalid_scope"); }
        req.scopes.push_back(*scope);
    }
    if (doc.contains("ttl_seconds")) {
        const auto& ttl = doc.at("ttl_seconds");
        if (!ttl.is_number_integer() || ttl.get<std::int64_t>() < 1 || ttl.get<std::int64_t>() > 86400) { return fail(400, "invalid_ttl"); }
        req.requested_ttl = std::chrono::seconds(ttl.get<std::int64_t>());
    }
    auto result = c.sessions.create_support_session(c.request.token, c.request.zone, req, c.request.now);
    if (result.status != 201 && result.status != 200) { return fail_reason(result.status, result.reason); }
    const auto ttl = std::chrono::duration_cast<std::chrono::seconds>(result.expires_at - c.request.now).count();
    auto out = reply(201, Json{{"session_id", result.session_id}, {"token", result.token}, {"ttl_seconds", ttl}});
    OPENSSL_cleanse(result.token.data(), result.token.size());
    return out;
}

WebHttpResponse handle_support_delete(Ctx& c, const std::string& id) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::account_admin);
    if (auth.denied) { return *auth.denied; }
    if (id == "all") {
        return reply(200, Json{{"revoked", c.sessions.revoke_all_support_sessions(c.request.token, c.request.zone, c.request.now)}});
    }
    if (!c.sessions.revoke_support_session(c.request.token, c.request.zone, id, c.request.now)) { return fail(404, "not_found"); }
    return reply(200, Json{{"revoked", 1}});
}

WebHttpResponse handle_comm_status(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.commissioning == nullptr) { return fail(503, "service_unavailable"); }
    const auto s = c.commissioning->status();
    Json devices = Json::array();
    for (const auto& d : s.devices) {
        devices.push_back({{"device_id", d.device_id}, {"preflight_passed", d.preflight_passed},
            {"preflight_rtt_ms", d.preflight_rtt_ms}, {"preflight_reason", d.preflight_reason}});
    }
    return reply(200, Json{{"hardware_profile_hash", s.hardware_profile_hash}, {"binding_digest", s.binding_digest},
        {"inventory_gate", comm::gate_status_name(s.inventory)}, {"preflight_gate", comm::gate_status_name(s.preflight)},
        {"shadow_gate", comm::gate_status_name(s.shadow)}, {"invalidation_reason", s.invalidation_reason},
        {"consecutive_good_cycles", s.consecutive_good_cycles}, {"required_good_cycles", s.required_good_cycles},
        {"control_enable_eligible", s.control_enable_eligible}, {"binding_count", s.devices.size()}, {"devices", devices}});
}

[[nodiscard]] std::optional<comm::DeviceRole> role_from_name(std::string_view name) noexcept {
    for (const auto role : {comm::DeviceRole::pcc_meter, comm::DeviceRole::pv_inverter, comm::DeviceRole::bess_pcs, comm::DeviceRole::weather_sensor}) {
        if (name == comm::device_role_name(role)) { return role; }
    }
    return std::nullopt;
}
[[nodiscard]] bool uint_in(const Json& v, std::uint64_t max, std::uint64_t& out) {
    if (!v.is_number_integer() || v.is_number_float()) { return false; }
    const auto n = v.get<std::int64_t>();
    if (n < 0 || static_cast<std::uint64_t>(n) > max) { return false; }
    out = static_cast<std::uint64_t>(n);
    return true;
}

std::optional<comm::DeviceBinding> parse_binding(const Json& b) {
    if (!object_keys(b, {"device_id", "role", "profile_id", "profile_version", "transport", "unit_id", "rated_kw"},
            {"bus_id", "host", "port"})) { return std::nullopt; }
    for (const char* key : {"device_id", "role", "profile_id", "profile_version", "transport"}) {
        if (!string_field(b, key)) { return std::nullopt; }
    }
    for (const char* key : {"bus_id", "host"}) {
        if (b.contains(key) && !b.at(key).is_string()) { return std::nullopt; }
    }
    comm::DeviceBinding out;
    out.device_id = b.at("device_id").get<std::string>();
    const auto role = role_from_name(b.at("role").get_ref<const std::string&>());
    if (!role) { return std::nullopt; }
    out.role = *role;
    out.profile_id = b.at("profile_id").get<std::string>();
    out.profile_version = b.at("profile_version").get<std::string>();
    const auto& transport = b.at("transport").get_ref<const std::string&>();
    if (transport == "rs485") { out.transport = comm::EndpointTransport::rs485; }
    else if (transport == "modbus_tcp") { out.transport = comm::EndpointTransport::modbus_tcp; }
    else { return std::nullopt; }
    if (b.contains("bus_id")) { out.bus_id = b.at("bus_id").get<std::string>(); }
    if (b.contains("host")) { out.host = b.at("host").get<std::string>(); }
    std::uint64_t n = 0;
    if (b.contains("port")) {
        if (!uint_in(b.at("port"), 65535, n)) { return std::nullopt; }
        out.port = static_cast<std::uint16_t>(n);
    }
    if (!uint_in(b.at("unit_id"), 255, n)) { return std::nullopt; }
    out.unit_id = static_cast<std::uint16_t>(n);
    if (!b.at("rated_kw").is_number()) { return std::nullopt; }
    out.rated_kw = b.at("rated_kw").get<double>();
    if (!std::isfinite(out.rated_kw)) { return std::nullopt; }
    return out;
}

WebHttpResponse handle_comm_bindings(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::config_write);
    if (auth.denied) { return *auth.denied; }
    if (c.commissioning == nullptr) { return fail(503, "service_unavailable"); }
    const auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"hardware_profile_hash", "bindings"}) || !string_field(doc, "hardware_profile_hash") ||
        !doc.at("bindings").is_array() || doc.at("bindings").size() > 256) {
        return fail(400, "invalid_request");
    }
    std::vector<comm::DeviceBinding> bindings;
    for (const auto& item : doc.at("bindings")) {
        auto parsed = parse_binding(item);
        if (!parsed) { return fail(400, "invalid_binding"); }
        bindings.push_back(std::move(*parsed));
    }
    const auto result = c.commissioning->set_bindings(doc.at("hardware_profile_hash").get<std::string>(), std::move(bindings),
        static_cast<std::uint64_t>(std::max<std::int64_t>(0, steady_ms(c.request.now))));
    if (!result.ok) {
        using E = comm::BindingError;
        const bool conflict = result.error == E::duplicate_device_id || result.error == E::duplicate_endpoint ||
            result.error == E::max_devices_exceeded || result.error == E::max_devices_per_bus_exceeded;
        return reply(conflict ? 409 : 400, Json{{"error", "binding_rejected"}, {"reason", comm::binding_error_name(result.error)}, {"detail", result.detail}});
    }
    return reply(200, Json{{"status", "ok"}, {"binding_digest", result.binding_digest}, {"digest_changed", result.digest_changed},
        {"binding_count", doc.at("bindings").size()}});
}

std::string utc_iso(std::chrono::system_clock::time_point t, bool compact) {
    const std::time_t tt = std::chrono::system_clock::to_time_t(t);
    std::tm tm{};
    gmtime_r(&tt, &tm);
    std::array<char, 32> text{};
    const char* format = compact ? "%Y%m%dT%H%M%SZ" : "%Y-%m-%dT%H:%M:%SZ";
    const auto n = std::strftime(text.data(), text.size(), format, &tm);
    return std::string(text.data(), n);
}

WebHttpResponse handle_comm_report(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.commissioning == nullptr) { return fail(503, "service_unavailable"); }
    if (!c.commissioning->control_enable_eligible()) { return fail(409, "report_not_ready"); }
    auto report = c.commissioning->export_report_json(c.site_id, "rpt-" + utc_iso(c.request.now_utc, true), utc_iso(c.request.now_utc, false));
    if (!report) { return fail(500, "report_failed"); }
    return reply_raw(200, std::move(*report));
}

WebHttpResponse handle_ota_list(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.ota == nullptr) { return fail(503, "service_unavailable"); }
    return reply_raw(200, c.ota->format_status_json());
}

WebHttpResponse handle_ota_get(Ctx& c, const std::string& id) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.ota == nullptr) { return fail(503, "service_unavailable"); }
    const auto r = c.ota->get_job(id);
    if (r.status != 200) { return fail(r.status == 404 ? 404 : r.status, r.status == 404 ? "not_found" : r.reason); }
    return reply(200, snapshot_json(r.snapshot));
}

WebHttpResponse handle_ota_submit(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::ota_upload);
    if (auth.denied) { return *auth.denied; }
    if (c.ota == nullptr) { return fail(503, "service_unavailable"); }
    const auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"job_id", "idempotency_key", "release_id", "target_version", "artifact_sha256", "artifact_bytes"},
            {"max_boot_attempts"})) { return fail(400, "invalid_request"); }
    for (const char* key : {"job_id", "idempotency_key", "release_id", "target_version", "artifact_sha256"}) {
        if (!string_field(doc, key)) { return fail(400, "invalid_request"); }
    }
    upd::OtaJobOffer offer;
    offer.job_id = doc.at("job_id").get<std::string>();
    offer.idempotency_key = doc.at("idempotency_key").get<std::string>();
    offer.source = upd::JobSource::web;  // nguồn do router quyết định, không tin client
    offer.release_id = doc.at("release_id").get<std::string>();
    offer.target_version = doc.at("target_version").get<std::string>();
    offer.artifact_sha256 = doc.at("artifact_sha256").get<std::string>();
    std::uint64_t n = 0;
    if (!uint_in(doc.at("artifact_bytes"), std::numeric_limits<std::int64_t>::max(), n)) { return fail(400, "invalid_request"); }
    offer.artifact_bytes = n;
    if (doc.contains("max_boot_attempts")) {
        if (!uint_in(doc.at("max_boot_attempts"), 1000, n)) { return fail(400, "invalid_request"); }
        offer.max_boot_attempts = static_cast<std::uint32_t>(n);
    }
    return job_reply(c.ota->submit_job(offer, steady_ms(c.request.now)));
}

WebHttpResponse handle_ota_maintenance(Ctx& c, const std::string& id) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::ota_upload);
    if (auth.denied) { return *auth.denied; }
    if (c.ota == nullptr) { return fail(503, "service_unavailable"); }
    const auto doc = parse_optional_object(c.request.body);
    if (!object_keys(doc, {}, {"timeout_ms"})) { return fail(400, "invalid_request"); }
    std::uint64_t timeout = 60000;
    if (doc.contains("timeout_ms") && (!uint_in(doc.at("timeout_ms"), 3600000, timeout) || timeout < 1000)) { return fail(400, "invalid_request"); }
    const auto now = steady_ms(c.request.now);
    return job_reply(c.ota->trigger_maintenance(id, now + static_cast<std::int64_t>(timeout), now));
}

WebHttpResponse handle_ota_cancel(Ctx& c, const std::string& id) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::ota_upload);
    if (auth.denied) { return *auth.denied; }
    if (c.ota == nullptr) { return fail(503, "service_unavailable"); }
    const auto doc = parse_optional_object(c.request.body);
    if (!object_keys(doc, {}, {"reason"}) || (doc.contains("reason") && !doc.at("reason").is_string())) { return fail(400, "invalid_request"); }
    std::string reason = doc.contains("reason") ? doc.at("reason").get<std::string>() : "web_cancel";
    if (reason.empty() || reason.size() > 128) { return fail(400, "invalid_request"); }
    return job_reply(c.ota->cancel_job(id, reason, steady_ms(c.request.now)));
}

// ---- Chặng 4B: 5 endpoint vận hành ----
const char* quality_name(DataQuality q) noexcept {
    switch (q) {
        case DataQuality::good: return "GOOD";
        case DataQuality::stale: return "STALE";
        case DataQuality::bad: return "BAD";
        case DataQuality::unavailable: return "UNAVAILABLE";
    }
    return "UNAVAILABLE";
}
const char* group_name(TelemetryGroup g) noexcept {
    switch (g) {
        case TelemetryGroup::pv: return "pv";
        case TelemetryGroup::pcc: return "pcc";
        case TelemetryGroup::load: return "load";
        case TelemetryGroup::bess: return "bess";
    }
    return "pv";
}
const char* poll_name(PollState s) noexcept {
    switch (s) {
        case PollState::polling: return "polling";
        case PollState::idle: return "idle";
        case PollState::error: return "error";
    }
    return "error";
}
const char* stage_name(StageState s) noexcept {
    switch (s) {
        case StageState::pending: return "pending";
        case StageState::done: return "done";
        case StageState::failed: return "failed";
        case StageState::unknown: return "unknown";
    }
    return "unknown";
}
// Số hữu hạn hoặc null: không bao giờ biến giá trị thiếu/NaN thành 0.
Json number_or_null(const std::optional<double>& v) { return v && std::isfinite(*v) ? Json(*v) : Json(nullptr); }
Json age_or_null(const std::optional<std::int64_t>& v) { return v && *v >= 0 ? Json(*v) : Json(nullptr); }

Json intent_json(const ControlIntentView& v) {
    return {{"id", v.id}, {"stages", {{"accepted", stage_name(v.accepted)}, {"dispatched", stage_name(v.dispatched)},
        {"readback_verified", stage_name(v.readback_verified)}, {"effect_observed", stage_name(v.effect_observed)}}}};
}

WebHttpResponse handle_telemetry(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.services.telemetry == nullptr) { return fail(503, "service_unavailable"); }
    const auto snap = c.services.telemetry->snapshot();
    if (!snap) { return fail(503, "service_unavailable"); }
    Json points = Json::array();
    for (const auto& p : snap->points) {
        points.push_back({{"id", p.id}, {"group", group_name(p.group)}, {"unit", p.unit}, {"value", number_or_null(p.value)},
            {"quality", quality_name(p.quality)}, {"age_ms", age_or_null(p.age_ms)}});
    }
    return reply(200, Json{{"sampled_utc_ms", snap->sampled_utc_ms}, {"points", points}});
}

WebHttpResponse handle_devices(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.services.devices == nullptr) { return fail(503, "service_unavailable"); }
    const auto list = c.services.devices->devices();
    if (!list) { return fail(503, "service_unavailable"); }
    Json devices = Json::array();
    for (const auto& d : *list) {
        devices.push_back({{"id", d.id}, {"bus_id", d.bus_id}, {"profile", d.profile}, {"poll_state", poll_name(d.poll_state)},
            {"quality", quality_name(d.quality)}, {"age_ms", age_or_null(d.age_ms)}});
    }
    return reply(200, Json{{"devices", devices}});
}

[[nodiscard]] bool valid_target(std::string_view target) noexcept {
    if (target.empty() || target.size() > 64 || target.find("..") != std::string_view::npos) { return false; }
    return std::all_of(target.begin(), target.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.';
    });
}
// Lý do do provider cấp được lọc về tập ký tự an toàn trước khi ra HTTP.
[[nodiscard]] std::string safe_reason(const std::string& reason) {
    if (reason.empty() || reason.size() > 64) { return "rejected"; }
    const bool ok = std::all_of(reason.begin(), reason.end(), [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; });
    return ok ? reason : "rejected";
}

WebHttpResponse handle_intent_submit(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::control_write);
    if (auth.denied) { return *auth.denied; }
    if (c.services.control_intents == nullptr) { return fail(503, "service_unavailable"); }
    const auto doc = detail::parse_web_json(c.request.body);
    if (!object_keys(doc, {"target", "setpoint_kw"}) || !string_field(doc, "target") || !doc.at("setpoint_kw").is_number()) {
        return fail(400, "invalid_request");
    }
    const auto target = doc.at("target").get<std::string>();
    const auto setpoint = doc.at("setpoint_kw").get<double>();
    if (!valid_target(target) || !std::isfinite(setpoint)) { return fail(400, "invalid_request"); }
    const auto result = c.services.control_intents->submit(target, setpoint);
    if (result.status == 200) { return reply(200, intent_json(result.intent)); }
    if (result.status == 400 || result.status == 409 || result.status == 503) { return fail(result.status, safe_reason(result.reason)); }
    return fail(500, "internal_error");
}

WebHttpResponse handle_intent_get(Ctx& c, const std::string& id) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.services.control_intents == nullptr) { return fail(503, "service_unavailable"); }
    const auto intent = c.services.control_intents->get(id);
    if (!intent) { return fail(404, "not_found"); }
    return reply(200, intent_json(*intent));
}

inline constexpr std::size_t history_max_limit = 100;

[[nodiscard]] bool query_chars_ok(std::string_view v, bool allow_colon) noexcept {
    return std::all_of(v.begin(), v.end(), [&](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '-' || ch == '_' || ch == '.' ||
            (allow_colon && ch == ':');
    });
}
[[nodiscard]] bool parse_query_int(std::string_view v, std::int64_t& out) noexcept {
    if (v.empty() || v.size() > 18) { return false; }
    std::int64_t n = 0;
    for (const char ch : v) {
        if (ch < '0' || ch > '9') { return false; }
        n = n * 10 + (ch - '0');
    }
    out = n;
    return true;
}

// Phân tích chặt query string: khóa bắt buộc đủ, không lặp, không lạ, không percent-encoding.
[[nodiscard]] std::optional<HistoryQueryRequest> parse_history_query(std::string_view path) {
    const auto q = path.find('?');
    if (q == std::string_view::npos) { return std::nullopt; }
    auto rest = path.substr(q + 1);
    if (rest.empty() || rest.size() > 512) { return std::nullopt; }
    HistoryQueryRequest out;
    bool has_series = false, has_from = false, has_to = false, has_limit = false, has_cursor = false;
    std::int64_t limit = 0;
    while (true) {
        const auto amp = rest.find('&');
        const auto part = rest.substr(0, amp);
        const auto eq = part.find('=');
        if (eq == std::string_view::npos) { return std::nullopt; }
        const auto key = part.substr(0, eq);
        const auto value = part.substr(eq + 1);
        if (key == "series") {
            if (has_series || value.empty() || value.size() > 128 || value.find("..") != std::string_view::npos || !query_chars_ok(value, false)) { return std::nullopt; }
            has_series = true;
            out.series = std::string(value);
        } else if (key == "from_utc_ms") {
            if (has_from || !parse_query_int(value, out.from_utc_ms)) { return std::nullopt; }
            has_from = true;
        } else if (key == "to_utc_ms") {
            if (has_to || !parse_query_int(value, out.to_utc_ms)) { return std::nullopt; }
            has_to = true;
        } else if (key == "limit") {
            if (has_limit || !parse_query_int(value, limit)) { return std::nullopt; }
            has_limit = true;
        } else if (key == "cursor") {
            if (has_cursor || value.empty() || value.size() > 64 || !query_chars_ok(value, true)) { return std::nullopt; }
            has_cursor = true;
            out.cursor = std::string(value);
        } else {
            return std::nullopt;
        }
        if (amp == std::string_view::npos) { break; }
        rest = rest.substr(amp + 1);
    }
    if (!has_series || !has_from || !has_to || !has_limit) { return std::nullopt; }
    if (out.from_utc_ms < 1 || out.from_utc_ms > out.to_utc_ms || limit < 1 || limit > static_cast<std::int64_t>(history_max_limit)) {
        return std::nullopt;
    }
    out.limit = static_cast<std::size_t>(limit);
    return out;
}

WebHttpResponse handle_history(Ctx& c) {
    auto auth = authorize(c.sessions, c.request, SessionAccess::read);
    if (auth.denied) { return *auth.denied; }
    if (c.services.history == nullptr) { return fail(503, "service_unavailable"); }
    const auto query = parse_history_query(c.request.path);
    if (!query) { return fail(400, "bad_request"); }
    const auto result = c.services.history->query(*query);
    switch (result.status) {
        case HistoryQueryStatus::ok: break;
        case HistoryQueryStatus::unknown_series: return fail(404, "series_not_found");
        case HistoryQueryStatus::invalid_cursor: return fail(400, "invalid_cursor");
        case HistoryQueryStatus::invalid_request: return fail(400, "bad_request");
        case HistoryQueryStatus::unavailable: return fail(503, "service_unavailable");
    }
    Json rows = Json::array();
    for (const auto& r : result.rows) {
        rows.push_back({{"utc_ms", r.utc_ms}, {"value", number_or_null(r.value)}, {"quality", quality_name(r.quality)}});
    }
    return reply(200, Json{{"rows", rows}, {"next_cursor", result.next_cursor ? Json(*result.next_cursor) : Json(nullptr)}});
}
}  // namespace

WebHttpResponse WebApiRouter::dispatch(const WebHttpRequest& input) {
    if (input.body.size() > max_api_body_bytes) { return fail(413, "payload_too_large"); }
    WebHttpRequest request = input;
    if (request.now == Clock::time_point{}) { request.now = Clock::now(); }
    if (request.deadline == Clock::time_point{}) { request.deadline = request.now + std::chrono::seconds(3); }
    if (request.now_utc == std::chrono::system_clock::time_point{}) { request.now_utc = std::chrono::system_clock::now(); }

    const auto match = match_path(request.path);
    if (match.route == Route::none) { return fail(404, "not_found"); }
    if (!method_allowed(match.route, request.method)) { return fail(405, "method_not_allowed"); }

    Ctx ctx{*services_.sessions, services_.commissioning, services_.ota_jobs, services_.site_id, services_, request};
    const bool post = request.method == "POST";
    try {
        switch (match.route) {
            case Route::password: return handle_password(ctx);
            case Route::accounts: return handle_accounts(ctx);
            case Route::reset_password: return handle_reset_password(ctx);
            case Route::account_state: return handle_account_state(ctx);
            case Route::tls_validate: return handle_tls_validate(ctx);
            case Route::support_sessions: return post ? handle_support_create(ctx) : handle_support_list(ctx);
            case Route::support_session: return handle_support_delete(ctx, match.id);
            case Route::commissioning_status: return handle_comm_status(ctx);
            case Route::commissioning_bindings: return handle_comm_bindings(ctx);
            case Route::commissioning_report: return handle_comm_report(ctx);
            case Route::ota_jobs: return post ? handle_ota_submit(ctx) : handle_ota_list(ctx);
            case Route::ota_job: return handle_ota_get(ctx, match.id);
            case Route::ota_maintenance: return handle_ota_maintenance(ctx, match.id);
            case Route::ota_cancel: return handle_ota_cancel(ctx, match.id);
            case Route::telemetry_snapshot: return handle_telemetry(ctx);
            case Route::devices: return handle_devices(ctx);
            case Route::control_intents: return handle_intent_submit(ctx);
            case Route::control_intent: return handle_intent_get(ctx, match.id);
            case Route::history: return handle_history(ctx);
            case Route::none: break;
        }
    } catch (const detail::WebJsonError&) {
        return fail(400, "invalid_json");
    } catch (const Json::exception&) {
        return fail(400, "invalid_request");
    } catch (...) {
        return fail(500, "internal_error");
    }
    return fail(404, "not_found");
}

}  // namespace sbk::edge::manager::web
