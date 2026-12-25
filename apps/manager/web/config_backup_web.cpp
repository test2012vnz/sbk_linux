#include "config_backup_web.hpp"

#include "strict_json.hpp"

#include <algorithm>
#include <charconv>

namespace sbk::edge::manager::web {
namespace {
using namespace backup_ipc;
using namespace std::chrono_literals;
using Json = nlohmann::json;
constexpr auto ordinary_limit = 4096U;
constexpr const char* cookie = "__Host-sbk_session";

drogon::HttpResponsePtr response(int status, std::string body) {
    auto output = drogon::HttpResponse::newHttpResponse();
    output->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
    output->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    output->setBody(std::move(body));
    output->addHeader("Cache-Control", "no-store");
    output->addHeader("X-Content-Type-Options", "nosniff");
    output->addHeader("Content-Security-Policy", "default-src 'none'; frame-ancestors 'none'");
    if (status == 429) { output->addHeader("Retry-After", "1"); }
    return output;
}

drogon::HttpResponsePtr failure(int status, std::string_view message) {
    return response(status, Json{{"status", message}}.dump());
}

drogon::HttpResponsePtr denied(ReadPermission permission) {
    if (permission == ReadPermission::forbidden) { return failure(403, "forbidden"); }
    if (permission == ReadPermission::rate_limited) { return failure(429, "rate_limited"); }
    return failure(401, "unauthenticated");
}

std::optional<std::size_t> body_length(const drogon::HttpRequestPtr& request) {
    if (!request->getHeader("content-encoding").empty() || !request->getHeader("transfer-encoding").empty()) { return {}; }
    const auto& field = request->getHeader("content-length");
    if (field.empty()) { return 0; }
    std::size_t length{};
    const auto end = field.data() + field.size();
    const auto parsed = std::from_chars(field.data(), end, length);
    if (parsed.ec != std::errc{} || parsed.ptr != end) { return {}; }
    return length;
}

bool id_shape(std::string_view id) {
    return id.size() == 32 && std::ranges::all_of(id, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

struct Upload {
    Upload(std::atomic_bool& busy, std::size_t length, Clock::time_point end) : busy(busy), length(length), end(end) {}
    ~Upload() { busy.store(false); }
    std::atomic_bool& busy;
    const std::size_t length;
    const Clock::time_point end;
    std::string data;
    bool size_error{};
    bool receiving{true}; // Accessed only on the connection's loop.
};
}  // namespace

ConfigBackupWeb::ConfigBackupWeb(Endpoint endpoint, SessionAuthority& sessions, detail::Executor& executor, std::string origin)
    : endpoint_(std::move(endpoint)), sessions_(sessions), executor_(executor), origin_(std::move(origin)) {
    if (!valid_endpoint(endpoint_)) { throw std::invalid_argument("op03_endpoint"); }
}

drogon::HttpResponsePtr config_backup_body_limit(const drogon::HttpRequestPtr& request) {
    const auto length = body_length(request);
    if (!length) { return failure(400, "invalid_body_encoding"); }
    const auto cap = request->path() == backup_preview_path && request->method() == drogon::Post
        ? config_backup_max_bytes : ordinary_limit;
    return *length > cap ? failure(413, "size_limit") : nullptr;
}

void ConfigBackupWeb::request(const drogon::HttpRequestPtr& request, Callback callback) {
    const auto path = std::string_view(request->path());
    const auto restore = path == backup_restore_path;
    if (!request->isOnSecureConnection()) { callback(failure(403, "https_required")); return; }
    if (request->method() != (restore ? drogon::Post : drogon::Get)) { callback(failure(405, "method_not_allowed")); return; }
    const auto& origin = request->getHeader("origin");
    if ((restore || !origin.empty()) && origin != origin_) { callback(failure(403, "origin_forbidden")); return; }
    const auto token = request->getCookie(cookie);
    const auto permission = sessions_.authorize(token, Clock::now(), false, SessionAccess::config_backup);
    if (permission != ReadPermission::allowed) { callback(denied(permission)); return; }
    if (!request->query().empty() || (restore ? request->getHeader("content-type") != "application/json" ||
        request->body().size() > 128 : !request->body().empty())) { callback(failure(400, "invalid")); return; }
    std::string id;
    const auto action = restore ? Action::restore : path == backup_export_path ? Action::export_backup : Action::status;
    try {
        if (restore) {
            const auto body = detail::parse_web_json(request->body());
            if (!body.is_object() || body.size() != 1) { callback(failure(400, "invalid")); return; }
            id = body.at("preview_id").get<std::string>();
        } else if (action == Action::status) { id = path.substr(backup_operations_path.size()); }
        if (action != Action::export_backup && !id_shape(id)) { callback(failure(400, "invalid")); return; }
    } catch (const std::exception&) { callback(failure(400, "invalid")); return; }
    dispatch(token, action, std::move(id), {}, std::move(callback), Clock::now() + 3s);
}

void ConfigBackupWeb::preview(const drogon::HttpRequestPtr& request, const drogon::RequestStreamPtr& stream, Callback callback) {
    const auto reject = [&](int status, std::string_view reason) {
        if (stream) { stream->setStreamReader(drogon::RequestStreamReader::newNullReader()); }
        callback(failure(status, reason));
    };
    if (!request->isOnSecureConnection() || request->getHeader("origin") != origin_) { reject(403, "origin_forbidden"); return; }
    const auto token = request->getCookie(cookie);
    const auto permission = sessions_.authorize(token, Clock::now(), false, SessionAccess::config_backup);
    if (permission != ReadPermission::allowed) {
        if (stream) { stream->setStreamReader(drogon::RequestStreamReader::newNullReader()); }
        callback(denied(permission)); return;
    }
    const auto length = body_length(request);
    if (!stream || !length || *length == 0 || !request->query().empty() || request->getHeader("content-type") != "application/json") {
        reject(400, "invalid"); return;
    }
    if (*length > config_backup_max_bytes) { reject(413, "size_limit"); return; }
    if (busy_.exchange(true)) { reject(429, "busy"); return; }
    std::shared_ptr<Upload> upload;
    try {
        upload = std::make_shared<Upload>(busy_, *length, Clock::now() + 10s);
        upload->data.reserve(*length);
        const auto connection = request->getConnectionPtr();
        if (const auto socket = connection.lock()) {
            socket->getLoop()->runAfter(10.0, [weak = std::weak_ptr(upload), connection] {
                const auto active = weak.lock();
                if (active && active->receiving) {
                    if (const auto peer = connection.lock()) { peer->forceClose(); }
                }
            });
        }
        stream->setStreamReader(drogon::RequestStreamReader::newReader(
            [upload](const char* data, std::size_t bytes) {
                if (bytes > upload->length - upload->data.size()) { upload->size_error = true; }
                if (!upload->size_error && Clock::now() < upload->end) { upload->data.append(data, bytes); }
            }, [this, token, upload, callback](std::exception_ptr error) {
                upload->receiving = false;
                if (upload->size_error) { callback(failure(413, "size_limit")); return; }
                if (Clock::now() >= upload->end) { callback(failure(504, "request_deadline")); return; }
                if (error || upload->data.size() != upload->length) { callback(failure(400, "incomplete")); return; }
                dispatch(token, Action::preview, {}, std::shared_ptr<std::string>(upload, &upload->data), callback, Clock::now() + 3s);
            }));
    } catch (const std::exception&) {
        if (!upload) { busy_.store(false); }
        reject(503, "unavailable");
    }
}

void ConfigBackupWeb::dispatch(std::string token, Action action, std::string id, std::shared_ptr<std::string> body,
    Callback callback, Clock::time_point deadline) {
    const auto fallback = callback;
    if (!executor_.submit([this, token = std::move(token), action, id = std::move(id), body = std::move(body),
        callback = std::move(callback), deadline]() mutable {
        try {
            const auto now = Clock::now();
            if (now >= deadline) { callback(failure(504, "request_deadline")); return; }
            auto grant = sessions_.grant(token, now, true, SessionAccess::config_backup);
            if (grant.permission != ReadPermission::allowed) { callback(denied(grant.permission)); return; }
            auto reply = call(endpoint_, {action, std::move(grant.backup_session), std::move(grant.account), grant.expires,
                std::move(id), body ? std::move(*body) : std::string{}}, std::min(deadline, grant.expires));
            if (!reply) { callback(failure(503, "unavailable")); return; }
            if (sessions_.authorize(token, Clock::now(), false, SessionAccess::config_backup) != ReadPermission::allowed) {
                callback(failure(401, "unauthenticated")); return;
            }
            auto out = response(reply->status, std::move(reply->body));
            if (action == Action::export_backup && reply->status == 200) {
                out->addHeader("Content-Disposition", "attachment; filename=horus-config-backup.json");
            }
            callback(out);
        } catch (const std::exception&) { callback(failure(503, "unavailable")); }
    })) { fallback(failure(429, "busy")); }
}

void ConfigBackupWeb::revoke(SessionAuthority::Grant grant) noexcept {
    if (grant.permission != ReadPermission::allowed) { return; }
    try {
        (void)call(endpoint_, {Action::revoke, std::move(grant.backup_session), std::move(grant.account), grant.expires, {}, {}},
            std::min(grant.expires, Clock::now() + 150ms));
    } catch (const std::exception&) { /* HTTP session is already revoked. */ }
}

}  // namespace sbk::edge::manager::web
