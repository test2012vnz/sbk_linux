// Chặng 3B: nghiệm thu WebApiRouter (OP04, MX10, OP06/MX01, RL07) độc lập Drogon.
// PBKDF2 600.000 vòng nên fixture tài khoản được băm một lần cho cả file; đồng hồ ảo tăng 1 giây mỗi lần gọi để
// không đụng bộ giới hạn tốc độ theo phiên (2 token/giây) ngoài các ca cố ý đồng thời.
#include <sbk_edge/commissioning/commissioning_engine.hpp>
#include <sbk_edge/manager/web/api_router.hpp>
#include <sbk_edge/update/job_service.hpp>

#include "support/durable_test_support.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include <deque>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace sbk::edge::manager::web::test {
namespace {

using Json = nlohmann::json;
using Clock = SessionAuthority::Clock;
using namespace std::chrono_literals;
namespace comm = sbk::edge::commissioning;
namespace upd = sbk::edge::update;

std::string hex(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (std::size_t i = 0; i < size; ++i) { text.push_back(digits[data[i] >> 4U]); text.push_back(digits[data[i] & 15U]); }
    return text;
}
std::string random_secret() {
    std::array<unsigned char, 18> random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) { throw std::runtime_error("fixture_random"); }
    return "Pw-" + hex(random.data(), random.size());
}

struct Fixture {
    std::map<std::string, std::string> password;
    std::string json;
    std::vector<std::string> salt_hex, hash_hex;
    Fixture() {
        Json doc{{"schema_version", 1}, {"users", Json::array()}};
        for (const auto& [user, role] : std::vector<std::pair<std::string, std::string>>{
                 {"admin", "admin"}, {"admin2", "admin"}, {"operator", "operator"},
                 {"viewer", "viewer"}, {"restricted", "restricted"}}) {
            password[user] = random_secret();
            std::array<unsigned char, 16> salt{};
            std::array<unsigned char, 32> hash{};
            if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1 ||
                PKCS5_PBKDF2_HMAC(password[user].data(), static_cast<int>(password[user].size()), salt.data(),
                    static_cast<int>(salt.size()), 600000, EVP_sha256(), static_cast<int>(hash.size()), hash.data()) != 1) {
                throw std::runtime_error("fixture_hash");
            }
            salt_hex.push_back(hex(salt.data(), salt.size()));
            hash_hex.push_back(hex(hash.data(), hash.size()));
            doc["users"].push_back({{"id", user}, {"role", role}, {"disabled", false},
                {"salt_hex", salt_hex.back()}, {"password_hash_hex", hash_hex.back()}});
        }
        json = doc.dump();
    }
};
const Fixture& fixture() {
    static const Fixture value;
    return value;
}

class MockMaintenance final : public upd::MaintenanceHandshakeClient {
public:
    upd::MaintenanceHandshakeOutcome request_hold(const upd::MaintenanceHoldRequest&) override {
        std::scoped_lock lock(m);
        if (!script.empty()) { auto out = script.front(); script.pop_front(); return out; }
        return {upd::MaintenanceDecision::granted, true, "granted"};
    }
    void release_hold(std::string_view, std::string_view, std::string_view) noexcept override {}
    std::mutex m;
    std::deque<upd::MaintenanceHandshakeOutcome> script;
};

upd::OtaSlotState slots() { return {"slot_a", "slot_b", "slot_a", "1.0.0", "1.0.0"}; }

comm::CommissioningLimits engine_limits() {
    comm::CommissioningLimits limits;
    limits.max_devices = 4;
    limits.max_devices_per_rs485_bus = 2;
    limits.allowed_bus_ids = {"rs485_1", "rs485_2"};
    limits.max_rtt_ms = 500;
    limits.min_consecutive_good_cycles = 3;
    limits.power_tolerance_ratio = 0.1;
    return limits;
}
const std::string kHardwareHash(64, 'a');

Json binding(const std::string& id, const std::string& role, unsigned unit, const std::string& bus = "rs485_1") {
    return {{"device_id", id}, {"role", role}, {"profile_id", "mikro.dpm380"}, {"profile_version", "1"},
        {"transport", "rs485"}, {"bus_id", bus}, {"unit_id", unit}, {"rated_kw", 100.0}};
}
std::string bindings_body(const std::vector<Json>& items, const std::string& hash = kHardwareHash) {
    Json arr = Json::array();
    for (const auto& i : items) { arr.push_back(i); }
    return Json{{"hardware_profile_hash", hash}, {"bindings", arr}}.dump();
}
Json offer_body(const std::string& id, const std::string& release = "") {
    return {{"job_id", id}, {"idempotency_key", "key-" + id}, {"release_id", release.empty() ? "rel-" + id : release},
        {"target_version", "1.1.0"}, {"artifact_sha256", std::string(64, 'a')}, {"artifact_bytes", 1000}};
}

// Mọi dịch vụ + router; đồng hồ ảo tăng 1 giây mỗi lần gọi.
struct Env {
    explicit Env(bool with_engine = true, bool with_ota = true) {
        sessions = std::make_unique<SessionAuthority>(fixture().json, 900s, 600s);
        if (with_engine) { engine = std::make_unique<comm::CommissioningEngine>(engine_limits()); }
        if (with_ota) { open_ota(); }
        rebuild_router();
    }
    void open_ota() {
        auto r = upd::OtaJobService::open(file_test::files(root.path), slots(), &maint);
        if (!r.ok()) { throw std::runtime_error("ota_open:" + r.detail); }
        ota = std::move(r.service);
    }
    void rebuild_router() { router = std::make_unique<WebApiRouter>(WebApiServices{sessions.get(), engine.get(), ota.get(), "site-test"}); }
    std::string token(const std::string& user) {
        if (const auto it = tokens.find(user); it != tokens.end()) { return it->second; }
        const auto r = sessions->login(user, fixture().password.at(user), Clock::now() + 60s);
        EXPECT_EQ(r.status, 200) << user;
        return tokens[user] = r.token;
    }
    WebHttpResponse call(const std::string& method, const std::string& path, const std::string& tok = {},
                         const std::string& body = {}, AccessZone zone = AccessZone::local_lan) {
        WebHttpRequest req;
        req.method = method; req.path = path; req.token = tok; req.zone = zone; req.body = body;
        clock = std::max(clock + 1s, Clock::now());  // phiên đăng nhập bằng đồng hồ thật nên không để giờ ảo đi lùi
        req.now = clock; req.deadline = clock + 5s;
        req.now_utc = std::chrono::system_clock::now();
        return router->dispatch(req);
    }
    file_test::TempRoot root;
    MockMaintenance maint;
    std::unique_ptr<SessionAuthority> sessions;
    std::unique_ptr<comm::CommissioningEngine> engine;
    std::unique_ptr<upd::OtaJobService> ota;
    std::unique_ptr<WebApiRouter> router;
    std::map<std::string, std::string> tokens;
    Clock::time_point clock{Clock::now()};
};

Json body_of(const WebHttpResponse& r) {
    auto j = Json::parse(r.body, nullptr, false);
    EXPECT_FALSE(j.is_discarded()) << r.body;
    return j;
}
std::string error_of(const WebHttpResponse& r) {
    const auto j = Json::parse(r.body, nullptr, false);
    return j.is_object() && j.contains("error") && j["error"].is_string() ? j["error"].get<std::string>() : std::string();
}
bool denied(const WebHttpResponse& r) { return r.status == 403 || (r.status == 401 && error_of(r) == "unauthenticated"); }

// ----------------------------------------------------------------------------- TLS helpers

struct KeyFree { void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); } };
struct CertFree { void operator()(X509* p) const noexcept { X509_free(p); } };
using KeyPtr = std::unique_ptr<EVP_PKEY, KeyFree>;
using CertPtr = std::unique_ptr<X509, CertFree>;
KeyPtr make_ec_key() { return KeyPtr(EVP_EC_gen("P-256")); }
CertPtr make_cert(EVP_PKEY* key, std::time_t nb, std::time_t na) {
    CertPtr cert(X509_new());
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 4343);
    ASN1_TIME* a = ASN1_TIME_set(nullptr, nb);
    ASN1_TIME* b = ASN1_TIME_set(nullptr, na);
    X509_set1_notBefore(cert.get(), a);
    X509_set1_notAfter(cert.get(), b);
    ASN1_TIME_free(a);
    ASN1_TIME_free(b);
    X509_NAME* name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("web-api-test"), -1, -1, 0);
    X509_set_issuer_name(cert.get(), name);
    X509_set_pubkey(cert.get(), key);
    EXPECT_GT(X509_sign(cert.get(), key, EVP_sha256()), 0);
    return cert;
}
std::string slurp(BIO* bio) {
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio, &data);
    return std::string(data, static_cast<std::size_t>(size));
}
std::string cert_pem(X509* cert) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), BIO_free_all);
    PEM_write_bio_X509(bio.get(), cert);
    return slurp(bio.get());
}
std::string key_pem(EVP_PKEY* key) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), BIO_free_all);
    PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr);
    return slurp(bio.get());
}

// ----------------------------------------------------------------------------- 1. OP04

TEST(WebApiRouter, Op04PasswordAccountsAndTlsRoutes) {
    Env env;
    const auto& fx = fixture();

    // Tự đổi mật khẩu: 200, token mới chỉ nằm ở rotated_session_token, token cũ bị thu hồi.
    const auto viewer = env.token("viewer");
    const auto fresh = random_secret();
    const auto changed = env.call("POST", "/api/v1/auth/password", viewer,
        Json{{"current_password", fx.password.at("viewer")}, {"new_password", fresh}}.dump());
    ASSERT_EQ(changed.status, 200) << changed.body;
    EXPECT_EQ(body_of(changed), (Json{{"status", "ok"}}));
    EXPECT_FALSE(changed.rotated_session_token.empty());
    EXPECT_EQ(changed.body.find(changed.rotated_session_token), std::string::npos);
    EXPECT_EQ(changed.body.find("rotated"), std::string::npos);
    EXPECT_EQ(changed.body.find(fresh), std::string::npos);
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", viewer).status, 401);
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", changed.rotated_session_token).status, 200);
    // Sai mật khẩu hiện tại / thiếu trường / khóa lạ / mật khẩu mới yếu.
    const auto op = env.token("operator");
    EXPECT_EQ(env.call("POST", "/api/v1/auth/password", op, Json{{"current_password", random_secret()}, {"new_password", random_secret()}}.dump()).status, 401);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/password", op, Json{{"current_password", "x"}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/password", op, Json{{"current_password", "x"}, {"new_password", "y"}, {"extra", 1}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/password", op, Json{{"current_password", fx.password.at("operator")}, {"new_password", "short"}}.dump()).status, 400);

    // Danh sách tài khoản: không rò salt/hash/mật khẩu.
    const auto admin = env.token("admin");
    const auto accounts = env.call("GET", "/api/v1/auth/accounts", admin);
    ASSERT_EQ(accounts.status, 200);
    EXPECT_TRUE(body_of(accounts).is_object());
    EXPECT_NE(accounts.body.find("operator"), std::string::npos);
    for (const auto& s : fx.salt_hex) { EXPECT_EQ(accounts.body.find(s), std::string::npos); }
    for (const auto& h : fx.hash_hex) { EXPECT_EQ(accounts.body.find(h), std::string::npos); }
    for (const auto& [user, pw] : fx.password) { EXPECT_EQ(accounts.body.find(pw), std::string::npos) << user; }
    EXPECT_EQ(accounts.body.find("salt_hex"), std::string::npos);
    EXPECT_EQ(accounts.body.find("password_hash"), std::string::npos);

    // Admin đặt lại mật khẩu.
    const auto reset_pw = random_secret();
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/reset-password", admin, Json{{"username", "restricted"}, {"new_password", reset_pw}}.dump()).status, 200);
    EXPECT_EQ(env.sessions->login("restricted", reset_pw, Clock::now() + 60s).status, 200);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/reset-password", admin, Json{{"username", "ghost"}, {"new_password", random_secret()}}.dump()).status, 404);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/reset-password", admin, Json{{"username", "restricted"}, {"new_password", "weak"}}.dump()).status, 400);

    // Khóa/mở và đổi role; admin cuối cùng được bảo vệ.
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "operator"}, {"role", "viewer"}}.dump()).status, 200);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "operator"}, {"role", "root"}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "operator"}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "admin2"}, {"disabled", true}}.dump()).status, 200);
    const auto last = env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "admin"}, {"disabled", true}}.dump());
    EXPECT_EQ(last.status, 409);
    EXPECT_EQ(error_of(last), "last_active_admin_protected");
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "admin2"}, {"disabled", false}}.dump()).status, 200);

    // TLS: cặp đúng 200, cặp lệch 400, không bao giờ trả private key.
    const auto now = std::chrono::system_clock::now();
    const auto t = std::chrono::system_clock::to_time_t(now);
    const auto ec = make_ec_key();
    const auto other = make_ec_key();
    ASSERT_TRUE(ec && other);
    const auto cert = make_cert(ec.get(), t - 86400, t + 30 * 86400);
    const auto good_key = key_pem(ec.get());
    const auto ok = env.call("POST", "/api/v1/tls/validate", admin, Json{{"cert_pem", cert_pem(cert.get())}, {"key_pem", good_key}}.dump());
    ASSERT_EQ(ok.status, 200) << ok.body;
    const auto ok_json = body_of(ok);
    EXPECT_TRUE(ok_json.at("valid").get<bool>());
    EXPECT_EQ(ok_json.at("reason"), "ok");
    EXPECT_EQ(ok_json.at("key_bits"), 256);
    EXPECT_EQ(ok_json.at("sha256_fingerprint_hex").get<std::string>().size(), 64U);
    EXPECT_EQ(ok.body.find("PRIVATE KEY"), std::string::npos);
    const auto bad_key = key_pem(other.get());
    const auto bad = env.call("POST", "/api/v1/tls/validate", admin, Json{{"cert_pem", cert_pem(cert.get())}, {"key_pem", bad_key}}.dump());
    EXPECT_EQ(bad.status, 400);
    EXPECT_FALSE(body_of(bad).at("valid").get<bool>());
    EXPECT_EQ(bad.body.find("PRIVATE KEY"), std::string::npos);
    EXPECT_EQ(env.call("POST", "/api/v1/tls/validate", admin, Json{{"cert_pem", "x"}}.dump()).status, 400);
}

// ----------------------------------------------------------------------------- 2. MX10

TEST(WebApiRouter, Mx10SupportSessionRoutesAndVpnReadOnly) {
    Env env;
    const auto admin = env.token("admin");
    const auto create = env.call("POST", "/api/v1/support/sessions", admin,
        Json{{"support_actor", "vendor-1"}, {"ticket_id", "TCK-1"}, {"scopes", Json::array({"read", "alarm_read"})}, {"ttl_seconds", 1800}}.dump());
    ASSERT_EQ(create.status, 201) << create.body;
    const auto created = body_of(create);
    const auto support = created.at("token").get<std::string>();
    const auto session_id = created.at("session_id").get<std::string>();
    EXPECT_FALSE(support.empty());
    EXPECT_EQ(created.at("ttl_seconds"), 1800);

    // Liệt kê: token không bao giờ xuất hiện lại.
    const auto list = env.call("GET", "/api/v1/support/sessions", admin);
    ASSERT_EQ(list.status, 200);
    EXPECT_NE(list.body.find(session_id), std::string::npos);
    EXPECT_EQ(list.body.find(support), std::string::npos);

    // Phiên support trên VPN: đọc được, mọi route ghi/quản trị bị 403.
    const auto vpn = AccessZone::vpn;
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", support, {}, vpn).status, 200);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs", support, {}, vpn).status, 200);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/password", support, Json{{"current_password", "x"}, {"new_password", "y"}}.dump(), vpn).status, 403);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", support, bindings_body({binding("m1", "pcc_meter", 1)}), vpn).status, 403);
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", support, offer_body("job-1").dump(), vpn).status, 403);
    EXPECT_EQ(env.call("GET", "/api/v1/auth/accounts", support, {}, vpn).status, 403);
    EXPECT_EQ(env.call("GET", "/api/v1/support/sessions", support, {}, vpn).status, 403);
    EXPECT_EQ(env.call("POST", "/api/v1/support/sessions", support, "{}", vpn).status, 403);
    EXPECT_EQ(env.call("DELETE", "/api/v1/support/sessions/all", support, {}, vpn).status, 403);
    // Ngoài VPN: fail-closed (local_lan, wan_public).
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", support, {}, AccessZone::wan_public).status, 403);
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", support, {}, AccessZone::local_lan).status, 403);
    // Phiên admin thường không dùng được từ wan_public / vpn.
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", admin, {}, AccessZone::wan_public).status, 403);
    EXPECT_EQ(env.call("GET", "/api/v1/auth/accounts", admin, {}, AccessZone::wan_public).status, 403);
    EXPECT_EQ(env.call("GET", "/api/v1/auth/accounts", admin, {}, AccessZone::vpn).status, 403);

    // Scope ghi/khác bị từ chối; scope lạ 400; thiếu trường 400.
    EXPECT_EQ(env.call("POST", "/api/v1/support/sessions", admin,
        Json{{"support_actor", "v"}, {"ticket_id", "T-2"}, {"scopes", Json::array({"config_write"})}}.dump()).status, 403);
    EXPECT_EQ(env.call("POST", "/api/v1/support/sessions", admin,
        Json{{"support_actor", "v"}, {"ticket_id", "T-2"}, {"scopes", Json::array({"nonsense"})}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/support/sessions", admin, Json{{"support_actor", "v"}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/support/sessions", admin,
        Json{{"support_actor", "v"}, {"ticket_id", "T-2"}, {"scopes", Json::array({"read"})}, {"ttl_seconds", 1}}.dump()).status, 400);

    // Thu hồi: theo id, id lạ, tất cả.
    EXPECT_EQ(env.call("DELETE", "/api/v1/support/sessions/nope", admin).status, 404);
    const auto revoked = env.call("DELETE", "/api/v1/support/sessions/" + session_id, admin);
    ASSERT_EQ(revoked.status, 200);
    EXPECT_EQ(body_of(revoked).at("revoked"), 1);
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/status", support, {}, vpn).status, 401);
    for (int i = 0; i < 2; ++i) {
        ASSERT_EQ(env.call("POST", "/api/v1/support/sessions", admin,
            Json{{"support_actor", "v"}, {"ticket_id", "T-" + std::to_string(i + 10)}, {"scopes", Json::array({"read"})}}.dump()).status, 201);
    }
    const auto all = env.call("DELETE", "/api/v1/support/sessions/all", admin);
    ASSERT_EQ(all.status, 200);
    EXPECT_EQ(body_of(all).at("revoked"), 2);
}

// ----------------------------------------------------------------------------- 3. OP06/MX01

TEST(WebApiRouter, Op06Mx01CommissioningRoutes) {
    Env env;
    const auto admin = env.token("admin");
    const std::vector<Json> two = {binding("meter-1", "pcc_meter", 1), binding("pv-1", "pv_inverter", 2)};
    const auto bound = env.call("POST", "/api/v1/commissioning/bindings", admin, bindings_body(two));
    ASSERT_EQ(bound.status, 200) << bound.body;
    const auto digest = body_of(bound).at("binding_digest").get<std::string>();
    EXPECT_EQ(digest.size(), 64U);
    EXPECT_EQ(body_of(bound).at("binding_count"), 2);

    const auto status = env.call("GET", "/api/v1/commissioning/status", admin);
    ASSERT_EQ(status.status, 200);
    const auto st = body_of(status);
    EXPECT_EQ(st.at("binding_digest"), digest);
    EXPECT_EQ(st.at("preflight_gate"), "pending");
    EXPECT_EQ(st.at("shadow_gate"), "pending");
    EXPECT_FALSE(st.at("control_enable_eligible").get<bool>());
    EXPECT_EQ(st.at("binding_count"), 2);
    EXPECT_EQ(env.call("GET", "/api/v1/commissioning/report", admin).status, 409);

    // Từ chối: trùng device_id / endpoint -> 409; bus lạ, role lạ, khóa lạ, hash sai -> 400. Trạng thái giữ nguyên.
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin,
        bindings_body({binding("dup", "pcc_meter", 1), binding("dup", "pv_inverter", 2)})).status, 409);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin,
        bindings_body({binding("a", "pcc_meter", 1), binding("b", "pv_inverter", 1)})).status, 409);
    const auto bus = env.call("POST", "/api/v1/commissioning/bindings", admin, bindings_body({binding("a", "pcc_meter", 1, "rs485_9")}));
    EXPECT_EQ(bus.status, 400);
    EXPECT_EQ(body_of(bus).at("reason"), "unknown_bus_id");
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin, bindings_body({binding("a", "toaster", 1)})).status, 400);
    auto extra = binding("a", "pcc_meter", 1);
    extra["surprise"] = 1;
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin, bindings_body({extra})).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin, bindings_body(two, "")).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin, bindings_body({})).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin, "{\"bindings\":[]}").status, 400);
    EXPECT_EQ(body_of(env.call("GET", "/api/v1/commissioning/status", admin)).at("binding_digest"), digest);

    // Đủ gate -> báo cáo 200 có hash hợp lệ; viewer đọc được nhưng không ghi được.
    comm::PreflightSample good{.quality = domain::PointQuality::good, .stale = false, .unit_and_sign_verified = true, .read_rtt_ms = 40};
    ASSERT_EQ(env.engine->record_preflight_sample("meter-1", good, 20), comm::PreflightOutcome::passed);
    ASSERT_EQ(env.engine->record_preflight_sample("pv-1", good, 21), comm::PreflightOutcome::passed);
    comm::ShadowObservation obs;
    obs.devices.push_back({"meter-1", domain::PointQuality::good, false, false, -20.0});
    obs.devices.push_back({"pv-1", domain::PointQuality::good, false, false, 20.0});
    for (std::uint64_t i = 0; i < 3; ++i) { ASSERT_EQ(env.engine->record_shadow_cycle(obs, 30 + i), comm::ShadowOutcome::good_cycle); }
    const auto report = env.call("GET", "/api/v1/commissioning/report", env.token("viewer"));
    ASSERT_EQ(report.status, 200) << report.body;
    EXPECT_TRUE(comm::verify_commissioning_report_hash(report.body));
    EXPECT_NE(report.body.find("site-test"), std::string::npos);
    EXPECT_NE(report.body.find("report_sha256"), std::string::npos);
    EXPECT_TRUE(body_of(env.call("GET", "/api/v1/commissioning/status", env.token("viewer"))).at("control_enable_eligible").get<bool>());
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", env.token("operator"), bindings_body(two)).status, 403);
}

// ----------------------------------------------------------------------------- 4. RL07

TEST(WebApiRouter, Rl07OtaJobRoutesAndRebootPersistence) {
    Env env;
    const auto admin = env.token("admin");
    const auto created = env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-1").dump());
    ASSERT_EQ(created.status, 201) << created.body;
    const auto c = body_of(created);
    EXPECT_TRUE(c.at("accepted").get<bool>());
    EXPECT_FALSE(c.at("idempotent_replay").get<bool>());
    EXPECT_EQ(c.at("stage"), "offered");
    EXPECT_EQ(c.at("job_id"), "job-1");
    EXPECT_TRUE(c.contains("revision") && c.contains("reason") && c.contains("status"));

    const auto replay = env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-1").dump());
    EXPECT_EQ(replay.status, 200);
    EXPECT_TRUE(body_of(replay).at("idempotent_replay").get<bool>());
    // Đầu vào thù địch /dev/..., job thứ hai khi đang bận, nguồn do client cố ép bị coi là khóa lạ.
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-h", "/dev/mmcblk0").dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-2").dump()).status, 409);
    auto sourced = offer_body("job-3");
    sourced["source"] = "cloud";
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, sourced.dump()).status, 400);

    const auto list = env.call("GET", "/api/v1/ota/jobs", env.token("viewer"));
    ASSERT_EQ(list.status, 200);
    EXPECT_NE(list.body.find("job-1"), std::string::npos);
    const auto one = env.call("GET", "/api/v1/ota/jobs/job-1", env.token("viewer"));
    ASSERT_EQ(one.status, 200);
    EXPECT_EQ(body_of(one).at("job_id"), "job-1");
    EXPECT_EQ(body_of(one).at("stage"), "offered");
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/missing", admin).status, 404);

    // Đưa job tới preflight_passed bằng service, rồi bảo trì: deferred -> 409, sau đó job khác granted -> installing.
    const auto drive = [&](const std::string& id) {
        ASSERT_EQ(env.ota->begin_download(id, 100).status, 200);
        ASSERT_EQ(env.ota->complete_download_and_verify(id, std::string(64, 'a'), 1000, true, 101).status, 200);
        ASSERT_EQ(env.ota->record_preflight(id, upd::PreflightVerdict{true, true, true, true, true, true, "ok"}, 102).status, 200);
    };
    drive("job-1");
    {
        std::scoped_lock lock(env.maint.m);
        env.maint.script.push_back({upd::MaintenanceDecision::deferred_unsafe_state, true, "unsafe"});
    }
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs/job-1/maintenance", admin).status, 409);
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs/job-1/maintenance", admin, "{\"timeout_ms\":5}").status, 400);
    EXPECT_EQ(body_of(env.call("GET", "/api/v1/ota/jobs/job-1", admin)).at("stage"), "deferred");
    // Hủy ở trạng thái deferred (chưa bắt đầu cài): 200. Hủy job không tồn tại: không 200.
    const auto cancelled = env.call("POST", "/api/v1/ota/jobs/job-1/cancel", admin, "{\"reason\":\"operator_request\"}");
    ASSERT_EQ(cancelled.status, 200) << cancelled.body;
    EXPECT_EQ(body_of(cancelled).at("stage"), "cancelled");
    EXPECT_NE(env.call("POST", "/api/v1/ota/jobs/ghost/cancel", admin).status, 200);

    // Job mới: sau khi cài xong thì hủy bị 409 (cancel_forbidden).
    ASSERT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, offer_body("job-4").dump()).status, 201);
    drive("job-4");
    const auto granted = env.call("POST", "/api/v1/ota/jobs/job-4/maintenance", admin, "{\"timeout_ms\":5000}");
    ASSERT_EQ(granted.status, 200) << granted.body;
    EXPECT_EQ(body_of(granted).at("stage"), "installing");
    const auto late = env.call("POST", "/api/v1/ota/jobs/job-4/cancel", admin);
    EXPECT_EQ(late.status, 409) << late.body;

    // Bền qua "reboot": mở lại service trên cùng thư mục thật, dữ liệu job còn nguyên.
    env.router.reset();
    env.ota.reset();
    env.open_ota();
    env.rebuild_router();
    const auto persisted = env.call("GET", "/api/v1/ota/jobs/job-1", admin);
    ASSERT_EQ(persisted.status, 200);
    EXPECT_EQ(body_of(persisted).at("stage"), "cancelled");
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/job-4", admin).status, 200);
}

// ----------------------------------------------------------------------------- 5. role/zone matrix

struct RouteCase {
    const char* method;
    std::string path;
    std::string body;
    std::set<std::string> allowed;
    std::set<int> success;  // mã hợp lệ khi được phép (không phải từ chối quyền)
};

TEST(WebApiRouter, RoleMatrixAndZoneEnforcementAcrossAllRoutes) {
    Env env;
    const std::set<std::string> readers = {"admin", "operator", "viewer"};
    const std::set<std::string> admin_only = {"admin"};
    const std::vector<RouteCase> routes = {
        {"POST", "/api/v1/auth/password", Json{{"current_password", "x"}, {"new_password", "y"}}.dump(), readers, {400, 401}},
        {"GET", "/api/v1/auth/accounts", {}, admin_only, {200}},
        {"POST", "/api/v1/auth/accounts/reset-password", Json{{"username", "ghost"}, {"new_password", "x"}}.dump(), admin_only, {400, 404}},
        {"POST", "/api/v1/auth/accounts/state", Json{{"username", "ghost"}, {"disabled", false}}.dump(), admin_only, {404}},
        {"POST", "/api/v1/tls/validate", Json{{"cert_pem", "x"}, {"key_pem", "y"}}.dump(), admin_only, {400}},
        {"GET", "/api/v1/support/sessions", {}, admin_only, {200}},
        {"POST", "/api/v1/support/sessions", Json{{"support_actor", "v"}, {"ticket_id", "T-1"}, {"scopes", Json::array({"read"})}}.dump(), admin_only, {201}},
        {"DELETE", "/api/v1/support/sessions/none", {}, admin_only, {404}},
        {"GET", "/api/v1/commissioning/status", {}, readers, {200}},
        {"POST", "/api/v1/commissioning/bindings", "{}", admin_only, {400}},
        {"GET", "/api/v1/commissioning/report", {}, readers, {409}},
        {"GET", "/api/v1/ota/jobs", {}, readers, {200}},
        {"GET", "/api/v1/ota/jobs/none", {}, readers, {404}},
        {"POST", "/api/v1/ota/jobs", "{}", admin_only, {400}},
        {"POST", "/api/v1/ota/jobs/none/maintenance", {}, admin_only, {404, 409}},
        {"POST", "/api/v1/ota/jobs/none/cancel", {}, admin_only, {404, 409}},
    };
    ASSERT_GE(routes.size(), 14U);
    for (const auto& r : routes) {
        // Chưa đăng nhập: 401 trên mọi route; token rác cũng vậy.
        for (const std::string& tok : {std::string(), std::string("not-a-token"), std::string(64, 'z')}) {
            const auto un = env.call(r.method, r.path, tok, r.body);
            EXPECT_EQ(un.status, 401) << r.method << ' ' << r.path;
            EXPECT_EQ(error_of(un), "unauthenticated");
        }
        // Method sai trên path đã biết -> 405 (kể cả khi đã đăng nhập).
        EXPECT_EQ(env.call("PUT", r.path, env.token("admin"), r.body).status, 405) << r.path;
        for (const char* role : {"admin", "operator", "viewer", "restricted"}) {
            const auto resp = env.call(r.method, r.path, env.token(role), r.body);
            if (r.allowed.contains(role)) {
                EXPECT_FALSE(denied(resp)) << role << ' ' << r.method << ' ' << r.path << " -> " << resp.status << ' ' << resp.body;
                EXPECT_TRUE(r.success.contains(resp.status)) << role << ' ' << r.method << ' ' << r.path << " -> " << resp.status << ' ' << resp.body;
            } else {
                EXPECT_EQ(resp.status, 403) << role << ' ' << r.method << ' ' << r.path;
                EXPECT_EQ(error_of(resp), "forbidden");
            }
        }
    }
    EXPECT_EQ(env.call("GET", "/api/v1/nothing", env.token("admin")).status, 404);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/bad%id", env.token("admin")).status, 404);
    EXPECT_EQ(env.call("GET", "/api/v1/ota/jobs/a/b", env.token("admin")).status, 404);
    EXPECT_TRUE(env.router->handles_path("/api/v1/ota/jobs/job-1/cancel"));
    EXPECT_TRUE(env.router->handles_path("/api/v1/support/sessions/all"));
    EXPECT_FALSE(env.router->handles_path("/api/v1/auth/session"));
    EXPECT_FALSE(env.router->handles_path("/api/v1/ota/upload"));
}

// ----------------------------------------------------------------------------- 6. input hardening

TEST(WebApiRouter, InputHardeningPayloadLimitAndMalformedJson) {
    Env env;
    const auto admin = env.token("admin");
    // Quá 64 KiB: 413 ngay cả khi chưa đăng nhập, và đúng ngưỡng thì không bị 413.
    const std::string huge(max_api_body_bytes + 1, 'a');
    for (const char* path : {"/api/v1/auth/password", "/api/v1/tls/validate", "/api/v1/ota/jobs", "/api/v1/commissioning/bindings"}) {
        const auto r = env.call("POST", path, {}, huge);
        EXPECT_EQ(r.status, 413) << path;
        EXPECT_EQ(error_of(r), "payload_too_large");
        EXPECT_EQ(env.call("POST", path, admin, huge).status, 413);
    }
    EXPECT_NE(env.call("POST", "/api/v1/ota/jobs", admin, std::string(max_api_body_bytes, ' ')).status, 413);
    // JSON hỏng, khóa trùng, lồng quá sâu, kiểu sai.
    EXPECT_EQ(error_of(env.call("POST", "/api/v1/ota/jobs", admin, "{not json")), "invalid_json");
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, "{\"job_id\":\"a\",\"job_id\":\"b\"}").status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/password", admin, "{\"current_password\":\"a\",\"current_password\":\"b\",\"new_password\":\"c\"}").status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/commissioning/bindings", admin, std::string(40, '[') + std::string(40, ']')).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, "[]").status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/tls/validate", admin, Json{{"cert_pem", 1}, {"key_pem", 2}}.dump()).status, 400);
    EXPECT_EQ(env.call("POST", "/api/v1/auth/accounts/state", admin, Json{{"username", "viewer"}, {"disabled", "yes"}}.dump()).status, 400);
    auto big = offer_body("job-x");
    big["artifact_bytes"] = -5;
    EXPECT_EQ(env.call("POST", "/api/v1/ota/jobs", admin, big.dump()).status, 400);
    // Lỗi không rò secret.
    const auto secret = random_secret();
    const auto err = env.call("POST", "/api/v1/auth/password", admin, Json{{"current_password", secret}, {"new_password", secret}}.dump());
    EXPECT_EQ(err.body.find(secret), std::string::npos);

    // Dịch vụ tùy chọn vắng mặt -> 503 (sau xác thực); sessions == nullptr -> ném.
    Env bare(false, false);
    const auto a = bare.token("admin");
    EXPECT_EQ(bare.call("GET", "/api/v1/commissioning/status", a).status, 503);
    EXPECT_EQ(bare.call("GET", "/api/v1/commissioning/report", a).status, 503);
    EXPECT_EQ(bare.call("POST", "/api/v1/commissioning/bindings", a, bindings_body({binding("m", "pcc_meter", 1)})).status, 503);
    EXPECT_EQ(bare.call("GET", "/api/v1/ota/jobs", a).status, 503);
    EXPECT_EQ(bare.call("GET", "/api/v1/ota/jobs/x", a).status, 503);
    EXPECT_EQ(bare.call("POST", "/api/v1/ota/jobs", a, offer_body("j").dump()).status, 503);
    EXPECT_EQ(bare.call("POST", "/api/v1/ota/jobs/j/maintenance", a).status, 503);
    EXPECT_EQ(bare.call("POST", "/api/v1/ota/jobs/j/cancel", a).status, 503);
    EXPECT_EQ(bare.call("GET", "/api/v1/commissioning/status").status, 401);
    EXPECT_THROW(WebApiRouter(WebApiServices{}), std::invalid_argument);

    // Thời gian mặc định (không gán now/deadline/now_utc) vẫn hoạt động.
    WebHttpRequest req;
    req.method = "GET"; req.path = "/api/v1/ota/jobs"; req.token = a;
    EXPECT_EQ(bare.router->dispatch(req).status, 503);
}

// ----------------------------------------------------------------------------- 7. concurrency

TEST(WebApiRouter, ConcurrencyRouterDispatchTSan) {
    Env env;
    constexpr int kThreads = 4;
    constexpr int kIterations = 25;
    std::vector<std::string> admins;
    for (const char* user : {"admin", "admin2"}) {  // đăng nhập lại cùng user sẽ thu hồi phiên cũ, nên 2 token cho 4 luồng
        const auto r = env.sessions->login(user, fixture().password.at(user), Clock::now() + 60s);
        ASSERT_EQ(r.status, 200);
        admins.push_back(r.token);
    }
    admins.push_back(admins[0]);
    admins.push_back(admins[1]);
    {
        WebHttpRequest req;  // giờ thật (mặc định): phiên vừa đăng nhập bằng đồng hồ thật
        req.method = "POST"; req.path = "/api/v1/commissioning/bindings"; req.token = admins[0];
        req.body = bindings_body({binding("m1", "pcc_meter", 1)});
        ASSERT_EQ(env.router->dispatch(req).status, 200);
    }
    std::atomic<int> bad{0};
    std::atomic<int> ok{0};
    const auto fine = [&](const WebHttpResponse& r, std::initializer_list<int> allowed) {
        if (r.status == 429) { return; }  // giới hạn tốc độ theo phiên là hành vi hợp lệ
        if (std::find(allowed.begin(), allowed.end(), r.status) == allowed.end()) { ++bad; } else { ++ok; }
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            const auto& tok = admins[static_cast<std::size_t>(t)];
            const auto call = [&](const char* method, const std::string& path, const std::string& body) {
                WebHttpRequest req;
                req.method = method; req.path = path; req.token = tok; req.body = body;
                return env.router->dispatch(req);
            };
            for (int i = 0; i < kIterations; ++i) {
                fine(call("GET", "/api/v1/commissioning/status", {}), {200});
                fine(call("GET", "/api/v1/ota/jobs", {}), {200});
                fine(call("GET", "/api/v1/auth/accounts", {}), {200});
                fine(call("POST", "/api/v1/ota/jobs", offer_body("job-t" + std::to_string(t) + "-" + std::to_string(i)).dump()), {201, 409});
                fine(call("POST", "/api/v1/commissioning/bindings", bindings_body({binding("m1", "pcc_meter", 1)})), {200});
                std::this_thread::sleep_for(20ms);
            }
        });
    }
    for (auto& th : threads) { th.join(); }
    EXPECT_EQ(bad.load(), 0);
    EXPECT_GT(ok.load(), 0);
}

// B3: `/api/v1/auth/session` phải trả đủ username + role cho Vue; tra cứu phiên không lộ token.
TEST(WebApiRouter, SessionInfoReturnsUsernameAndRoleAndRejectsInvalidTokens) {
    Env env(false, false);
    const auto& fx = fixture();
    for (const std::string user : {"admin", "operator", "viewer"}) {
        const auto login = env.sessions->login(user, fx.password.at(user), Clock::now() + 60s);
        ASSERT_EQ(login.status, 200) << user;
        const auto info = env.sessions->describe_session(login.token, Clock::now());
        ASSERT_EQ(info.status, 200) << user;
        EXPECT_EQ(info.username, user);
        EXPECT_EQ(info.role, user);
        const auto body = Json::parse(format_session_info_json(info));
        EXPECT_EQ(body, (Json{{"authenticated", true}, {"username", user}, {"role", user}}));
        EXPECT_EQ(format_session_info_json(info).find(login.token), std::string::npos);
        // Tra cứu lặp lại không tiêu rate credit: 20 lần liên tiếp vẫn 200.
        for (int i = 0; i < 20; ++i) { EXPECT_EQ(env.sessions->describe_session(login.token, Clock::now()).status, 200); }
        env.sessions->logout(login.token);
        const auto gone = env.sessions->describe_session(login.token, Clock::now());
        EXPECT_EQ(gone.status, 401);
        EXPECT_TRUE(gone.username.empty());
        EXPECT_TRUE(gone.role.empty());
    }
    // Rỗng, sai dạng, đúng dạng nhưng chưa từng cấp.
    EXPECT_EQ(env.sessions->describe_session("", Clock::now()).status, 401);
    EXPECT_EQ(env.sessions->describe_session("not-a-token", Clock::now()).status, 401);
    EXPECT_EQ(env.sessions->describe_session(std::string(64, 'a'), Clock::now()).status, 401);
    // Hết hạn theo TTL (900 s) => 401.
    const auto login = env.sessions->login("admin", fx.password.at("admin"), Clock::now() + 60s);
    ASSERT_EQ(login.status, 200);
    EXPECT_EQ(env.sessions->describe_session(login.token, Clock::now() + 901s).status, 401);
}

}  // namespace
}  // namespace sbk::edge::manager::web::test
