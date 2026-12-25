// OP04 back-end: ma trận quyền ghi, session expiry, đổi credential, vòng đời tài khoản,
// redaction/audit và xác minh cặp TLS. PBKDF2 600.000 vòng nên băm fixture được làm một lần.
#include <sbk_edge/manager/web/session_authority.hpp>
#include <sbk_edge/manager/web/tls_credential_check.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>
#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include <fstream>
#include <future>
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

constexpr std::array<SessionAccess, 10> kAllAccess = {
    SessionAccess::read,          SessionAccess::ota_upload,   SessionAccess::alarm_read,
    SessionAccess::alarm_ack,     SessionAccess::wan_write,    SessionAccess::config_backup,
    SessionAccess::config_write,  SessionAccess::control_write, SessionAccess::account_admin,
    SessionAccess::password_change};

std::string hex(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (std::size_t i = 0; i < size; ++i) { text.push_back(digits[data[i] >> 4U]); text.push_back(digits[data[i] & 15U]); }
    return text;
}

std::string random_secret() {
    std::array<unsigned char, 18> random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) { throw std::runtime_error("fixture_random"); }
    return "Pw-" + hex(random.data(), random.size());  // 39 ký tự, hợp lệ cho 12..128
}

// Một bộ tài khoản dùng chung cho cả file (băm PBKDF2 một lần).
struct Fixture {
    std::map<std::string, std::string> password;  // user -> mật khẩu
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

std::unique_ptr<SessionAuthority> make_authority(std::chrono::seconds ttl = 900s, std::chrono::seconds idle = 600s) {
    return std::make_unique<SessionAuthority>(fixture().json, ttl, idle);
}

std::string login_ok(SessionAuthority& authority, const std::string& user, const std::string& password) {
    const auto result = authority.login(user, password, Clock::now() + 60s);
    EXPECT_EQ(result.status, 200) << user;
    return result.token;
}
std::string login_ok(SessionAuthority& authority, const std::string& user) {
    return login_ok(authority, user, fixture().password.at(user));
}

// ----------------------------------------------------------------------------- 1. ma trận quyền

bool expected_allowed(const std::string& role, SessionAccess access) {
    static const std::map<std::string, std::set<SessionAccess>> table = {
        {"restricted", {}},
        {"viewer", {SessionAccess::read, SessionAccess::alarm_read, SessionAccess::password_change}},
        {"operator", {SessionAccess::read, SessionAccess::alarm_read, SessionAccess::password_change,
                      SessionAccess::alarm_ack, SessionAccess::control_write}},
        {"admin", {SessionAccess::read, SessionAccess::ota_upload, SessionAccess::alarm_read, SessionAccess::alarm_ack,
                   SessionAccess::wan_write, SessionAccess::config_backup, SessionAccess::config_write,
                   SessionAccess::control_write, SessionAccess::account_admin, SessionAccess::password_change}}};
    return table.at(role).contains(access);
}

TEST(Op04Matrix, WritePermissionMatrixAllRoles) {
    // Bảng hằng và helper.
    std::set<std::string_view> names;
    for (const auto access : kAllAccess) {
        EXPECT_NE(to_string(access), "unknown");
        names.insert(to_string(access));
        EXPECT_EQ(is_readonly_support_access(access), access == SessionAccess::read || access == SessionAccess::alarm_read);
        EXPECT_EQ(is_write_access(access), !(access == SessionAccess::read || access == SessionAccess::alarm_read));
    }
    EXPECT_EQ(names.size(), 10U);
    for (const char* role : {"restricted", "viewer", "operator", "admin"}) {
        for (const auto access : kAllAccess) {
            EXPECT_EQ(role_allows_access(role, access), expected_allowed(role, access)) << role << "/" << to_string(access);
        }
    }
    for (const char* role : {"", "root", "ADMIN", "Admin ", "superuser"}) {  // role lạ: fail-closed
        for (const auto access : kAllAccess) { EXPECT_FALSE(role_allows_access(role, access)) << role; }
    }

    // Qua phiên thật: 4 role x 10 quyền.
    auto authority = make_authority();
    const std::map<std::string, std::string> users = {{"restricted", "restricted"}, {"viewer", "viewer"},
                                                      {"operator", "operator"}, {"admin", "admin"}};
    std::string admin_token;
    for (const auto& [user, role] : users) {
        const auto token = login_ok(*authority, user);
        if (role == "admin") { admin_token = token; }
        for (const auto access : kAllAccess) {
            const auto grant = authority->grant_in_zone(token, AccessZone::local_lan, Clock::now(), false, access);
            const bool allowed = expected_allowed(role, access);
            EXPECT_EQ(grant.permission, allowed ? ReadPermission::allowed : ReadPermission::forbidden)
                << role << "/" << to_string(access);
            if (allowed && is_write_access(access)) {
                EXPECT_EQ(grant.account, user) << "quyền ghi phải trả tên user để audit";
            }
            if (allowed && !is_write_access(access)) { EXPECT_TRUE(grant.account.empty()); }
            EXPECT_EQ(authority->authorize(token, Clock::now(), false, access), grant.permission);
            // Quyền của phiên cục bộ không dùng được từ VPN/WAN.
            EXPECT_EQ(authority->grant_in_zone(token, AccessZone::vpn, Clock::now(), false, access).permission,
                      ReadPermission::forbidden);
            EXPECT_EQ(authority->grant_in_zone(token, AccessZone::wan_public, Clock::now(), false, access).permission,
                      ReadPermission::forbidden);
        }
    }

    // Phiên support MX10 trên VPN: chỉ read/alarm_read, mọi 8 quyền ghi bị chặn.
    SupportSessionRequest request;
    request.support_actor = "vendor-support";
    request.ticket_id = "TCK-1";
    request.scopes = {SessionAccess::read, SessionAccess::alarm_read};
    const auto support = authority->create_support_session(admin_token, AccessZone::local_lan, request, Clock::now());
    ASSERT_EQ(support.status, 201);
    for (const auto access : kAllAccess) {
        const auto grant = authority->grant_in_zone(support.token, AccessZone::vpn, Clock::now(), false, access);
        EXPECT_EQ(grant.permission, is_readonly_support_access(access) ? ReadPermission::allowed : ReadPermission::forbidden)
            << to_string(access);
    }
    std::size_t blocked = 0;
    for (const auto access : kAllAccess) {
        if (!is_write_access(access)) { continue; }
        // Không thể cấp phiên support có quyền ghi.
        SupportSessionRequest bad = request;
        bad.scopes = {access};
        const auto created = authority->create_support_session(admin_token, AccessZone::local_lan, bad, Clock::now());
        EXPECT_EQ(created.status, 403) << to_string(access);
        EXPECT_STREQ(created.reason, "write_scope_forbidden");
        ++blocked;
    }
    EXPECT_EQ(blocked, 8U);
}

// ----------------------------------------------------------------------------- 2. expiry

TEST(Op04Session, SessionExpiryIdleAbsoluteAndMonotonic) {
    auto authority = make_authority(10s, 3s);
    const auto token = login_ok(*authority, "viewer");
    const auto t0 = Clock::now();
    EXPECT_EQ(authority->authorize(token, t0 + 1s, true, SessionAccess::read), ReadPermission::allowed);
    // Hoạt động làm mới idle: còn sống ở 3,5 s dù đã > 3 s kể từ lúc login.
    EXPECT_EQ(authority->authorize(token, t0 + 3500ms, true, SessionAccess::read), ReadPermission::allowed);
    // Không hoạt động quá idle 3 s: hết hạn.
    EXPECT_EQ(authority->authorize(token, t0 + 6600ms, true, SessionAccess::read), ReadPermission::unauthenticated);
    EXPECT_EQ(authority->authorize(token, t0 + 6700ms, true, SessionAccess::read), ReadPermission::unauthenticated);

    // Hết hạn tuyệt đối: dù luôn hoạt động.
    const auto absolute = login_ok(*authority, "viewer");
    const auto a0 = Clock::now();
    for (int s = 1; s <= 9; s += 2) {
        EXPECT_EQ(authority->authorize(absolute, a0 + std::chrono::seconds(s), true, SessionAccess::read), ReadPermission::allowed) << s;
    }
    EXPECT_EQ(authority->authorize(absolute, a0 + 10500ms, true, SessionAccess::read), ReadPermission::unauthenticated);

    // Đồng hồ chạy lùi (now < issued) không bao giờ coi là hợp lệ.
    const auto monotonic = login_ok(*authority, "viewer");
    EXPECT_EQ(authority->authorize(monotonic, Clock::now() - 5s, false, SessionAccess::read), ReadPermission::unauthenticated);

    // Rate limit theo phiên: burst 2 credit, lần thứ ba bị chặn, hồi sau 1 s.
    const auto limited = login_ok(*authority, "operator");
    const auto r0 = Clock::now();
    EXPECT_EQ(authority->authorize(limited, r0, true, SessionAccess::read), ReadPermission::allowed);
    EXPECT_EQ(authority->authorize(limited, r0, true, SessionAccess::read), ReadPermission::allowed);
    EXPECT_EQ(authority->authorize(limited, r0, true, SessionAccess::read), ReadPermission::rate_limited);
    EXPECT_EQ(authority->authorize(limited, r0 + 1s, true, SessionAccess::read), ReadPermission::allowed);

    // Logout thu hồi ngay; đăng nhập lại cùng user xoay phiên, token cũ chết.
    authority->logout(limited);
    EXPECT_EQ(authority->authorize(limited, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    const auto first = login_ok(*authority, "operator");
    const auto second = login_ok(*authority, "operator");
    EXPECT_NE(first, second);
    EXPECT_EQ(authority->authorize(first, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    EXPECT_EQ(authority->authorize(second, Clock::now(), false, SessionAccess::read), ReadPermission::allowed);
    EXPECT_EQ(authority->authorize("not-a-token", Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
}

// ----------------------------------------------------------------------------- 3. tự đổi mật khẩu

void expect_schema_valid(const std::string& exported) {
    std::ifstream schema(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/web-users-v1.schema.json");
    ASSERT_TRUE(schema.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(schema));
    EXPECT_NO_THROW((void)validator.validate(Json::parse(exported)));
}

TEST(Op04Password, SelfPasswordChangeRotationAndPersistence) {
    auto authority = make_authority();
    const std::string old_pw = fixture().password.at("viewer");
    const std::string new_pw = random_secret();
    const auto token = login_ok(*authority, "viewer");
    const auto now = Clock::now();

    // Các lần từ chối không đổi gì và không thu hồi phiên.
    EXPECT_EQ(authority->change_password(token, AccessZone::local_lan, random_secret(), new_pw, now, now + 60s).status, 401);
    EXPECT_EQ(authority->change_password(token, AccessZone::local_lan, old_pw, "short", now, now + 60s).status, 400);
    EXPECT_EQ(authority->change_password(token, AccessZone::local_lan, old_pw, std::string(129, 'x'), now, now + 60s).status, 400);
    EXPECT_EQ(authority->change_password(token, AccessZone::local_lan, old_pw, std::string("abcdefghijk\n") + "xyz", now, now + 60s).status, 400);
    EXPECT_EQ(authority->change_password(token, AccessZone::local_lan, old_pw, old_pw, now, now + 60s).status, 400);
    EXPECT_EQ(authority->change_password(token, AccessZone::local_lan, old_pw, new_pw, now, now - 1s).status, 504);
    EXPECT_EQ(authority->change_password(token, AccessZone::vpn, old_pw, new_pw, now, now + 60s).status, 403);
    EXPECT_EQ(authority->change_password(token, AccessZone::wan_public, old_pw, new_pw, now, now + 60s).status, 403);
    EXPECT_EQ(authority->change_password("zzz", AccessZone::local_lan, old_pw, new_pw, now, now + 60s).status, 401);
    EXPECT_EQ(authority->change_password(std::string(64, 'a'), AccessZone::local_lan, old_pw, new_pw, now, now + 60s).status, 401);
    EXPECT_EQ(authority->authorize(token, Clock::now(), false, SessionAccess::read), ReadPermission::allowed);
    EXPECT_EQ(authority->login("viewer", old_pw, Clock::now() + 60s).status, 200);  // mật khẩu cũ vẫn dùng được
    const auto token2 = login_ok(*authority, "viewer");  // login trên xoay phiên: token cũ chết

    // Phiên support và role restricted không được đổi mật khẩu.
    const auto admin_token = login_ok(*authority, "admin");
    SupportSessionRequest request{"vendor-support", "TCK-2", {SessionAccess::read}, 600s};
    const auto support = authority->create_support_session(admin_token, AccessZone::local_lan, request, Clock::now());
    ASSERT_EQ(support.status, 201);
    EXPECT_EQ(authority->change_password(support.token, AccessZone::vpn, old_pw, new_pw, now, now + 60s).status, 403);
    EXPECT_EQ(authority->change_password(support.token, AccessZone::local_lan, old_pw, new_pw, now, now + 60s).status, 403);
    const auto restricted = login_ok(*authority, "restricted");
    const auto restricted_result = authority->change_password(restricted, AccessZone::local_lan,
        fixture().password.at("restricted"), new_pw, Clock::now(), Clock::now() + 60s);
    EXPECT_EQ(restricted_result.status, 403);

    // Phiên hết hạn -> 401.
    EXPECT_EQ(authority->change_password(token2, AccessZone::local_lan, old_pw, new_pw, Clock::now() + 2000s, Clock::now() + 3000s).status, 401);
    const auto token3 = login_ok(*authority, "viewer");

    // Thành công.
    const auto start = Clock::now();
    const auto changed = authority->change_password(token3, AccessZone::local_lan, old_pw, new_pw, start, start + 120s);
    ASSERT_EQ(changed.status, 200);
    ASSERT_FALSE(changed.rotated_token.empty());
    EXPECT_NE(changed.rotated_token, token3);
    EXPECT_EQ(authority->authorize(token3, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    EXPECT_EQ(authority->authorize(changed.rotated_token, Clock::now(), false, SessionAccess::read), ReadPermission::allowed);
    EXPECT_EQ(authority->login("viewer", old_pw, Clock::now() + 60s).status, 401);
    const auto relogin = authority->login("viewer", new_pw, Clock::now() + 60s);
    EXPECT_EQ(relogin.status, 200);

    // Lưu bền: JSON xuất ra đúng schema, nạp lại vào authority mới dùng mật khẩu mới.
    const auto exported = authority->export_accounts_v1_json();
    expect_schema_valid(exported);
    EXPECT_EQ(exported.find(new_pw), std::string::npos);
    EXPECT_EQ(exported.find(old_pw), std::string::npos);
    SessionAuthority reloaded(exported, 900s, 600s);
    EXPECT_EQ(reloaded.login("viewer", new_pw, Clock::now() + 60s).status, 200);
    EXPECT_EQ(reloaded.login("viewer", old_pw, Clock::now() + 60s).status, 401);
    EXPECT_EQ(reloaded.login("admin", fixture().password.at("admin"), Clock::now() + 60s).status, 200);
}

TEST(Op04Password, AdminRotationKeepsBackupSessionAndRoles) {
    auto authority = make_authority();
    const auto token = login_ok(*authority, "admin2");
    const auto new_pw = random_secret();
    const auto changed = authority->change_password(token, AccessZone::local_lan, fixture().password.at("admin2"), new_pw,
        Clock::now(), Clock::now() + 60s);
    ASSERT_EQ(changed.status, 200);
    // Phiên xoay vẫn là admin đầy đủ (kể cả config_backup cần backup_session mới).
    const auto grant = authority->grant(changed.rotated_token, Clock::now(), false, SessionAccess::config_backup);
    EXPECT_EQ(grant.permission, ReadPermission::allowed);
    EXPECT_FALSE(grant.backup_session.empty());
    EXPECT_EQ(authority->grant(changed.rotated_token, Clock::now(), false, SessionAccess::account_admin).permission,
              ReadPermission::allowed);
}

// ----------------------------------------------------------------------------- 4. quản trị tài khoản

TEST(Op04Admin, AdminResetDisableRoleAndLastAdminGuard) {
    auto authority = make_authority();
    const auto admin = login_ok(*authority, "admin");
    const auto admin2 = login_ok(*authority, "admin2");
    const auto op_token = login_ok(*authority, "operator");
    const auto viewer_token = login_ok(*authority, "viewer");
    const auto now = Clock::now();

    // Operator/viewer/support/token sai/zone sai gọi API admin -> 403 và không đổi gì.
    EXPECT_EQ(authority->admin_reset_password(op_token, AccessZone::local_lan, "viewer", random_secret(), now, now + 60s).status, 403);
    EXPECT_EQ(authority->admin_set_account_disabled(viewer_token, AccessZone::local_lan, "operator", true, now).status, 403);
    EXPECT_EQ(authority->admin_set_account_role(op_token, AccessZone::local_lan, "viewer", "admin", now).status, 403);
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::vpn, "operator", true, now).status, 403);
    EXPECT_EQ(authority->admin_set_account_disabled("nope", AccessZone::local_lan, "operator", true, now).status, 403);
    SupportSessionRequest request{"vendor-support", "TCK-3", {SessionAccess::read}, 600s};
    const auto support = authority->create_support_session(admin, AccessZone::local_lan, request, Clock::now());
    ASSERT_EQ(support.status, 201);
    EXPECT_EQ(authority->admin_set_account_disabled(support.token, AccessZone::local_lan, "operator", true, now).status, 403);
    EXPECT_EQ(authority->authorize(op_token, Clock::now(), false, SessionAccess::read), ReadPermission::allowed);

    // Reset mật khẩu: 404/400/504 và thành công thu hồi phiên target.
    EXPECT_EQ(authority->admin_reset_password(admin, AccessZone::local_lan, "ghost", random_secret(), now, now + 60s).status, 404);
    EXPECT_EQ(authority->admin_reset_password(admin, AccessZone::local_lan, "operator", "weak", now, now + 60s).status, 400);
    EXPECT_EQ(authority->admin_reset_password(admin, AccessZone::local_lan, "operator", random_secret(), now, now - 1s).status, 504);
    const auto reset_pw = random_secret();
    const auto reset = authority->admin_reset_password(admin, AccessZone::local_lan, "operator", reset_pw, Clock::now(), Clock::now() + 120s);
    EXPECT_EQ(reset.status, 200);
    EXPECT_EQ(authority->authorize(op_token, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    EXPECT_EQ(authority->login("operator", fixture().password.at("operator"), Clock::now() + 60s).status, 401);
    const auto op_new = authority->login("operator", reset_pw, Clock::now() + 60s);
    ASSERT_EQ(op_new.status, 200);
    EXPECT_EQ(authority->authorize(admin, Clock::now(), false, SessionAccess::read), ReadPermission::allowed);  // admin không bị ảnh hưởng

    // Khóa tài khoản: thu hồi phiên và chặn đăng nhập; mở khóa dùng lại được.
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "ghost", true, Clock::now()).status, 404);
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "viewer", true, Clock::now()).status, 200);
    EXPECT_EQ(authority->authorize(viewer_token, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    EXPECT_EQ(authority->login("viewer", fixture().password.at("viewer"), Clock::now() + 60s).status, 401);
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "viewer", true, Clock::now()).status, 200);  // idempotent
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "viewer", false, Clock::now()).status, 200);
    EXPECT_EQ(authority->login("viewer", fixture().password.at("viewer"), Clock::now() + 60s).status, 200);

    // Đổi role: thu hồi phiên, đăng nhập lại nhận quyền mới.
    const auto role_token = op_new.token;
    EXPECT_EQ(authority->admin_set_account_role(admin, AccessZone::local_lan, "operator", "superuser", Clock::now()).status, 400);
    EXPECT_EQ(authority->admin_set_account_role(admin, AccessZone::local_lan, "ghost", "viewer", Clock::now()).status, 404);
    EXPECT_EQ(authority->admin_set_account_role(admin, AccessZone::local_lan, "operator", "viewer", Clock::now()).status, 200);
    EXPECT_EQ(authority->authorize(role_token, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    const auto demoted = authority->login("operator", reset_pw, Clock::now() + 60s);
    ASSERT_EQ(demoted.status, 200);
    EXPECT_EQ(authority->authorize(demoted.token, Clock::now(), false, SessionAccess::alarm_ack), ReadPermission::forbidden);
    EXPECT_EQ(authority->authorize(demoted.token, Clock::now(), false, SessionAccess::read), ReadPermission::allowed);

    // Không được mất admin active cuối cùng.
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "admin2", true, Clock::now()).status, 200);
    EXPECT_EQ(authority->authorize(admin2, Clock::now(), false, SessionAccess::read), ReadPermission::unauthenticated);
    for (const auto& [target, role] : std::vector<std::pair<std::string, std::string>>{{"admin", ""}, {"admin", "viewer"}, {"admin", "restricted"}}) {
        const auto result = role.empty() ? authority->admin_set_account_disabled(admin, AccessZone::local_lan, target, true, Clock::now())
                                         : authority->admin_set_account_role(admin, AccessZone::local_lan, target, role, Clock::now());
        EXPECT_EQ(result.status, 409);
        EXPECT_STREQ(result.reason, "last_active_admin_protected");
    }
    EXPECT_EQ(authority->authorize(admin, Clock::now(), false, SessionAccess::account_admin), ReadPermission::allowed);
    // Có admin thứ hai active thì được hạ/khóa admin kia.
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "admin2", false, Clock::now()).status, 200);
    EXPECT_EQ(authority->admin_set_account_role(admin, AccessZone::local_lan, "admin2", "operator", Clock::now()).status, 200);
    EXPECT_EQ(authority->admin_set_account_role(admin, AccessZone::local_lan, "admin2", "admin", Clock::now()).status, 200);
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "admin2", true, Clock::now()).status, 200);
    EXPECT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "admin", true, Clock::now()).status, 409);

    // Tóm tắt tài khoản phản ánh đúng trạng thái.
    const auto accounts = authority->list_accounts(Clock::now());
    ASSERT_EQ(accounts.size(), 5U);
    for (const auto& a : accounts) {
        if (a.id == "admin") { EXPECT_TRUE(a.has_active_session); EXPECT_FALSE(a.disabled); }
        if (a.id == "admin2") { EXPECT_TRUE(a.disabled); EXPECT_FALSE(a.has_active_session); }
        if (a.id == "operator") { EXPECT_EQ(a.role, "viewer"); }
    }
}

// ----------------------------------------------------------------------------- 5. redaction + audit

TEST(Op04Audit, SecretRedactionAndBoundedAudit) {
    auto authority = make_authority();
    const auto admin = login_ok(*authority, "admin");
    const auto op_token = login_ok(*authority, "operator");
    const auto secret_new = random_secret();
    const auto wrong = random_secret();
    const auto now = Clock::now();

    ASSERT_EQ(authority->change_password(op_token, AccessZone::local_lan, wrong, secret_new, now, now + 60s).status, 401);
    ASSERT_EQ(authority->admin_reset_password(admin, AccessZone::local_lan, "viewer", secret_new, Clock::now(), Clock::now() + 120s).status, 200);
    ASSERT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "restricted", true, Clock::now()).status, 200);
    ASSERT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "restricted", false, Clock::now()).status, 200);
    ASSERT_EQ(authority->admin_set_account_role(admin, AccessZone::local_lan, "viewer", "operator", Clock::now()).status, 200);
    ASSERT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "admin2", true, Clock::now()).status, 200);
    ASSERT_EQ(authority->admin_set_account_disabled(admin, AccessZone::local_lan, "admin", true, Clock::now()).status, 409);

    const auto accounts = authority->list_accounts(Clock::now());
    const auto audit = authority->account_audit_log();
    std::set<AccountAuditKind> kinds;
    for (const auto& e : audit) { kinds.insert(e.kind); }
    for (const auto kind : {AccountAuditKind::credential_rejected, AccountAuditKind::password_reset, AccountAuditKind::account_disabled,
                            AccountAuditKind::account_enabled, AccountAuditKind::role_changed, AccountAuditKind::operation_denied}) {
        EXPECT_TRUE(kinds.contains(kind)) << to_string(kind);
    }

    std::vector<std::string> secrets = {secret_new, wrong, admin, op_token};
    for (const auto& [user, pw] : fixture().password) { secrets.push_back(pw); }
    for (const auto& s : fixture().salt_hex) { secrets.push_back(s); }
    for (const auto& h : fixture().hash_hex) { secrets.push_back(h); }
    const auto text = format_accounts_json(accounts, audit);
    for (const auto& secret : secrets) { EXPECT_EQ(text.find(secret), std::string::npos) << "rò secret trong JSON công khai"; }
    for (const char* key : {"salt", "hash", "password", "token", "credential_version"}) {
        EXPECT_EQ(Json::parse(text).dump().find(std::string("\"") + key + "\""), std::string::npos) << key;
    }
    const auto doc = Json::parse(text);
    for (const auto& a : doc.at("accounts")) {
        EXPECT_EQ(a.size(), 4U);  // id, role, disabled, has_active_session
    }
    for (const auto& e : audit) {
        for (const auto& secret : secrets) {
            EXPECT_EQ(e.detail.find(secret), std::string::npos);
            EXPECT_EQ(e.actor.find(secret), std::string::npos);
            EXPECT_EQ(e.target_user.find(secret), std::string::npos);
        }
    }

    // Ring buffer: trần tùy chỉnh và mặc định 128; sequence tăng đơn điệu.
    authority->configure_account_policy(AccountPolicy{4});
    EXPECT_LE(authority->account_audit_log().size(), 4U);
    for (int i = 0; i < 12; ++i) {
        (void)authority->admin_set_account_disabled(op_token, AccessZone::local_lan, "viewer", true, Clock::now());  // 403 -> operation_denied
    }
    const auto bounded = authority->account_audit_log();
    ASSERT_EQ(bounded.size(), 4U);
    for (std::size_t i = 1; i < bounded.size(); ++i) { EXPECT_EQ(bounded[i].sequence, bounded[i - 1].sequence + 1); }

    auto fresh = make_authority();
    const auto fresh_op = login_ok(*fresh, "operator");
    for (int i = 0; i < 200; ++i) {
        (void)fresh->admin_set_account_disabled(fresh_op, AccessZone::local_lan, "viewer", true, Clock::now());
    }
    EXPECT_EQ(fresh->account_audit_log().size(), 128U);
    fresh->configure_account_policy(AccountPolicy{0});
    EXPECT_TRUE(fresh->account_audit_log().empty());
    EXPECT_THROW(fresh->configure_account_policy(AccountPolicy{5000}), std::runtime_error);

    // Export bền thì có salt/hash nhưng không có mật khẩu và không có token.
    const auto exported = authority->export_accounts_v1_json();
    expect_schema_valid(exported);
    for (const auto& secret : {secret_new, wrong, admin, op_token}) { EXPECT_EQ(exported.find(secret), std::string::npos); }
}

// ----------------------------------------------------------------------------- 6. TLS

struct KeyFree { void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); } };
struct CertFree { void operator()(X509* p) const noexcept { X509_free(p); } };
using KeyPtr = std::unique_ptr<EVP_PKEY, KeyFree>;
using CertPtr = std::unique_ptr<X509, CertFree>;

KeyPtr make_ec_key() { return KeyPtr(EVP_EC_gen("P-256")); }
KeyPtr make_rsa_key(unsigned bits) { return KeyPtr(EVP_RSA_gen(bits)); }

CertPtr make_cert(EVP_PKEY* key, std::time_t not_before, std::time_t not_after, const char* cn = "op04-test") {
    CertPtr cert(X509_new());
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 4242);
    ASN1_TIME* nb = ASN1_TIME_set(nullptr, not_before);
    ASN1_TIME* na = ASN1_TIME_set(nullptr, not_after);
    X509_set1_notBefore(cert.get(), nb);
    X509_set1_notAfter(cert.get(), na);
    ASN1_TIME_free(nb);
    ASN1_TIME_free(na);
    X509_NAME* name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(cn), -1, -1, 0);
    X509_set_issuer_name(cert.get(), name);
    X509_set_pubkey(cert.get(), key);
    EXPECT_GT(X509_sign(cert.get(), key, EVP_sha256()), 0);
    return cert;
}

std::string cert_pem(X509* cert) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), BIO_free_all);
    PEM_write_bio_X509(bio.get(), cert);
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio.get(), &data);
    return std::string(data, static_cast<std::size_t>(size));
}
std::string key_pem(EVP_PKEY* key, const char* passphrase = nullptr) {
    std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), BIO_free_all);
    if (passphrase == nullptr) {
        PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr);
    } else {
        PEM_write_bio_PrivateKey(bio.get(), key, EVP_aes_256_cbc(), reinterpret_cast<const unsigned char*>(passphrase),
            static_cast<int>(std::char_traits<char>::length(passphrase)), nullptr, nullptr);
    }
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio.get(), &data);
    return std::string(data, static_cast<std::size_t>(size));
}

TEST(Op04Tls, TlsKeypairValidation) {
    const auto now = std::chrono::system_clock::now();
    const auto t = std::chrono::system_clock::to_time_t(now);
    constexpr std::time_t day = 86400;

    const auto ec = make_ec_key();
    ASSERT_TRUE(ec);
    const auto good = make_cert(ec.get(), t - day, t + 30 * day);
    const auto good_pem = cert_pem(good.get());
    const auto good_key = key_pem(ec.get());

    const auto ok = validate_tls_keypair_pem(good_pem, good_key, now);
    EXPECT_TRUE(ok.valid);
    EXPECT_EQ(ok.reason, "ok");
    EXPECT_EQ(ok.key_bits, 256U);
    EXPECT_EQ(ok.not_before_epoch, static_cast<std::int64_t>(t - day));
    EXPECT_EQ(ok.not_after_epoch, static_cast<std::int64_t>(t + 30 * day));
    EXPECT_NE(ok.subject.find("CN=op04-test"), std::string::npos);
    // Fingerprint độc lập từ DER.
    unsigned char* der = nullptr;
    const int der_len = i2d_X509(good.get(), &der);
    ASSERT_GT(der_len, 0);
    std::array<unsigned char, 32> digest{};
    unsigned int digest_len = 0;
    ASSERT_EQ(EVP_Digest(der, static_cast<std::size_t>(der_len), digest.data(), &digest_len, EVP_sha256(), nullptr), 1);
    OPENSSL_free(der);
    EXPECT_EQ(ok.sha256_fingerprint_hex, hex(digest.data(), digest.size()));
    EXPECT_EQ(ok.sha256_fingerprint_hex.size(), 64U);

    // Kết quả không bao giờ chứa private key.
    const auto leaks = [&](const TlsCredentialReport& r) {
        return r.reason.find("PRIVATE KEY") != std::string::npos || r.subject.find("PRIVATE KEY") != std::string::npos;
    };
    EXPECT_FALSE(leaks(ok));

    // Cặp lệch.
    const auto other = make_ec_key();
    const auto mismatch = validate_tls_keypair_pem(good_pem, key_pem(other.get()), now);
    EXPECT_FALSE(mismatch.valid);
    EXPECT_EQ(mismatch.reason, "keypair_mismatch");
    EXPECT_FALSE(leaks(mismatch));

    // Hết hạn / chưa có hiệu lực.
    const auto expired = make_cert(ec.get(), t - 10 * day, t - day);
    EXPECT_EQ(validate_tls_keypair_pem(cert_pem(expired.get()), good_key, now).reason, "cert_expired");
    const auto future = make_cert(ec.get(), t + day, t + 10 * day);
    EXPECT_EQ(validate_tls_keypair_pem(cert_pem(future.get()), good_key, now).reason, "cert_not_yet_valid");
    // Cùng cert hợp lệ nếu đối chiếu đúng thời điểm UTC của nó.
    EXPECT_TRUE(validate_tls_keypair_pem(cert_pem(future.get()), good_key, now + 5 * 24h).valid);

    // Khóa yếu và khóa RSA đủ mạnh.
    const auto weak = make_rsa_key(1024);
    ASSERT_TRUE(weak);
    const auto weak_cert = make_cert(weak.get(), t - day, t + 30 * day);
    const auto weak_report = validate_tls_keypair_pem(cert_pem(weak_cert.get()), key_pem(weak.get()), now);
    EXPECT_FALSE(weak_report.valid);
    EXPECT_EQ(weak_report.reason, "weak_key");
    EXPECT_EQ(weak_report.key_bits, 1024U);
    const auto rsa = make_rsa_key(2048);
    ASSERT_TRUE(rsa);
    const auto rsa_cert = make_cert(rsa.get(), t - day, t + 30 * day);
    const auto rsa_report = validate_tls_keypair_pem(cert_pem(rsa_cert.get()), key_pem(rsa.get()), now);
    EXPECT_TRUE(rsa_report.valid);
    EXPECT_EQ(rsa_report.key_bits, 2048U);

    // PEM rác, thiếu, quá lớn, khóa mã hóa (không được hỏi passphrase).
    EXPECT_EQ(validate_tls_keypair_pem("not a pem", good_key, now).reason, "cert_parse_failed");
    EXPECT_EQ(validate_tls_keypair_pem(good_pem, "not a pem", now).reason, "key_parse_failed");
    EXPECT_EQ(validate_tls_keypair_pem(good_pem, key_pem(ec.get(), "passphrase-for-test"), now).reason, "key_parse_failed");
    EXPECT_EQ(validate_tls_keypair_pem("", good_key, now).reason, "pem_too_large");
    EXPECT_EQ(validate_tls_keypair_pem(good_pem, "", now).reason, "pem_too_large");
    EXPECT_EQ(validate_tls_keypair_pem(std::string(65537, 'A'), good_key, now).reason, "pem_too_large");
    EXPECT_EQ(validate_tls_keypair_pem(good_pem, std::string(65537, 'A'), now).reason, "pem_too_large");
    // Chứng chỉ truyền vào ô khóa (và ngược lại) không được chấp nhận.
    EXPECT_FALSE(validate_tls_keypair_pem(good_key, good_pem, now).valid);
}

// ----------------------------------------------------------------------------- 7. đồng thời

TEST(Op04Concurrency, ConcurrentLoginAuthorizePasswordChangeTSan) {
    auto authority = make_authority();
    const auto admin = login_ok(*authority, "admin");
    const auto viewer_token = login_ok(*authority, "viewer");

    std::atomic<bool> stop{false};
    std::atomic<int> unexpected{0};
    std::string viewer_pw = fixture().password.at("viewer");  // chỉ luồng đổi mật khẩu ghi biến này
    std::string operator_pw = fixture().password.at("operator");
    std::mutex pw_mutex;

    std::vector<std::future<void>> workers;
    workers.push_back(std::async(std::launch::async, [&] {  // login operator song song với reset
        while (!stop.load()) {
            std::string pw;
            { std::lock_guard lock(pw_mutex); pw = operator_pw; }
            const auto result = authority->login("operator", pw, Clock::now() + 60s);
            if (result.status != 200 && result.status != 401) { ++unexpected; }
        }
    }));
    workers.push_back(std::async(std::launch::async, [&] {  // authorize/grant liên tục bằng phiên admin
        while (!stop.load()) {
            const auto now = Clock::now();
            const auto p = authority->authorize(admin, now, true, SessionAccess::account_admin);
            if (p != ReadPermission::allowed && p != ReadPermission::rate_limited) { ++unexpected; }
            (void)authority->grant_in_zone(admin, AccessZone::vpn, now, false, SessionAccess::read);
            (void)authority->authorize(viewer_token, now, false, SessionAccess::read);
        }
    }));
    workers.push_back(std::async(std::launch::async, [&] {  // đọc danh sách/audit/export
        while (!stop.load()) {
            (void)authority->list_accounts(Clock::now());
            (void)authority->account_audit_log();
            const auto text = authority->export_accounts_v1_json();
            if (Json::parse(text, nullptr, false).is_discarded()) { ++unexpected; }
        }
    }));
    workers.push_back(std::async(std::launch::async, [&] {  // admin reset mật khẩu operator
        for (int i = 0; i < 3 && !stop.load(); ++i) {
            const auto fresh = random_secret();
            const auto result = authority->admin_reset_password(admin, AccessZone::local_lan, "operator", fresh, Clock::now(), Clock::now() + 120s);
            if (result.status == 200) {
                std::lock_guard lock(pw_mutex);
                operator_pw = fresh;
            } else if (result.status != 409) {
                ++unexpected;
            }
        }
    }));
    workers.push_back(std::async(std::launch::async, [&] {  // viewer tự đổi mật khẩu liên tiếp bằng token xoay
        std::string token = viewer_token;
        for (int i = 0; i < 3 && !stop.load(); ++i) {
            const auto fresh = random_secret();
            const auto result = authority->change_password(token, AccessZone::local_lan, viewer_pw, fresh, Clock::now(), Clock::now() + 120s);
            if (result.status == 200) {
                viewer_pw = fresh;
                token = result.rotated_token;
            } else {
                ++unexpected;
                break;
            }
        }
    }));
    for (std::size_t i = 4; i < workers.size(); ++i) {  // chờ hai luồng ghi xong (có thời hạn chống deadlock)
        ASSERT_EQ(workers[i].wait_for(120s), std::future_status::ready) << "deadlock?";
    }
    ASSERT_EQ(workers[3].wait_for(120s), std::future_status::ready) << "deadlock?";
    stop.store(true);
    for (auto& worker : workers) { ASSERT_EQ(worker.wait_for(120s), std::future_status::ready) << "deadlock?"; worker.get(); }
    EXPECT_EQ(unexpected.load(), 0);

    // Trạng thái cuối nhất quán: mật khẩu cuối của từng user dùng được, nạp lại từ export vẫn đúng.
    const auto exported = authority->export_accounts_v1_json();
    SessionAuthority reloaded(exported, 900s, 600s);
    EXPECT_EQ(reloaded.login("viewer", viewer_pw, Clock::now() + 60s).status, 200);
    EXPECT_EQ(reloaded.login("operator", operator_pw, Clock::now() + 60s).status, 200);
    EXPECT_EQ(authority->login("viewer", viewer_pw, Clock::now() + 60s).status, 200);
}

}  // namespace
}  // namespace sbk::edge::manager::web::test
