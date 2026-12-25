#include <sbk_edge/manager/web/session_authority.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace sbk::edge::manager::web {
namespace {

using namespace std::chrono_literals;
using Json = nlohmann::json;

std::string hex_of(const unsigned char* data, std::size_t len) {
    constexpr char chars[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(chars[data[i] >> 4]);
        out.push_back(chars[data[i] & 0x0fU]);
    }
    return out;
}

std::string make_auth_json() {
    const auto make_user = [](const char* id, const char* role, unsigned char salt_seed, const char* pw) {
        std::array<unsigned char, 16> salt{};
        salt.fill(salt_seed);
        std::array<unsigned char, 32> hash{};
        const int rc = PKCS5_PBKDF2_HMAC(
            pw, static_cast<int>(std::string_view(pw).size()),
            salt.data(), static_cast<int>(salt.size()),
            600000, EVP_sha256(), static_cast<int>(hash.size()), hash.data());
        EXPECT_EQ(rc, 1);
        return Json{
            {"id", id},
            {"role", role},
            {"salt_hex", hex_of(salt.data(), salt.size())},
            {"password_hash_hex", hex_of(hash.data(), hash.size())},
            {"disabled", false},
        };
    };
    const Json doc{
        {"schema_version", 1},
        {"users", Json::array({
            make_user("admin", "admin", 0x11, "AdminPass!2026"),
            make_user("viewer", "viewer", 0x22, "ViewerPass!2026"),
        })},
    };
    return doc.dump();
}

TEST(Mx10SupportSessionTest, EnforcesRoleScopeVpnZoneAndBlocksWrites) {
    SessionAuthority auth(make_auth_json(), 600s, 300s);
    const auto admin_login = auth.login("admin", "AdminPass!2026", SessionAuthority::Clock::now() + 10s);
    ASSERT_EQ(admin_login.status, 200);
    const auto viewer_login = auth.login("viewer", "ViewerPass!2026", SessionAuthority::Clock::now() + 10s);
    ASSERT_EQ(viewer_login.status, 200);

    const auto t0 = SessionAuthority::Clock::now();

    // Non-admin or non-local_lan cannot issue a support session.
    SupportSessionRequest req{"sup_eng", "inc-2026-01", {SessionAccess::read}, 300s};
    EXPECT_EQ(auth.create_support_session(viewer_login.token, AccessZone::local_lan, req, t0).status, 403);
    EXPECT_EQ(auth.create_support_session(admin_login.token, AccessZone::vpn, req, t0).status, 403);
    EXPECT_EQ(auth.create_support_session(admin_login.token, AccessZone::wan_public, req, t0).status, 403);

    // Any write scope requested is rejected up front.
    for (const auto write_scope : {SessionAccess::ota_upload, SessionAccess::alarm_ack,
                                   SessionAccess::wan_write, SessionAccess::config_backup}) {
        SupportSessionRequest bad = req;
        bad.scopes = {SessionAccess::read, write_scope};
        EXPECT_EQ(auth.create_support_session(admin_login.token, AccessZone::local_lan, bad, t0).status, 403);
    }

    // Valid creation from local_lan admin succeeds.
    const auto created = auth.create_support_session(admin_login.token, AccessZone::local_lan, req, t0);
    ASSERT_EQ(created.status, 201);
    ASSERT_FALSE(created.token.empty());
    ASSERT_FALSE(created.session_id.empty());

    // VPN zone with allowed read scope succeeds; out-of-scope alarm_read and write accesses fail.
    const auto ok = auth.grant_in_zone(created.token, AccessZone::vpn, t0 + 5s, false, SessionAccess::read);
    EXPECT_EQ(ok.permission, ReadPermission::allowed);
    EXPECT_TRUE(ok.support_session);
    EXPECT_EQ(ok.account, "sup_eng");
    EXPECT_FALSE(ok.alarm_ack);
    EXPECT_TRUE(ok.backup_session.empty());

    EXPECT_EQ(auth.grant_in_zone(created.token, AccessZone::vpn, t0 + 6s, false, SessionAccess::alarm_read).permission,
              ReadPermission::forbidden);
    EXPECT_EQ(auth.grant_in_zone(created.token, AccessZone::vpn, t0 + 7s, false, SessionAccess::alarm_ack).permission,
              ReadPermission::forbidden);
    EXPECT_EQ(auth.grant_in_zone(created.token, AccessZone::vpn, t0 + 8s, false, SessionAccess::wan_write).permission,
              ReadPermission::forbidden);

    // Non-VPN zones (WAN public or local LAN) are forbidden for support tokens.
    EXPECT_EQ(auth.grant_in_zone(created.token, AccessZone::wan_public, t0 + 9s, false, SessionAccess::read).permission,
              ReadPermission::forbidden);
    EXPECT_EQ(auth.grant_in_zone(created.token, AccessZone::local_lan, t0 + 10s, false, SessionAccess::read).permission,
              ReadPermission::forbidden);
}

TEST(Mx10SupportSessionTest, HardTtlTerminatesActiveSessionAndPreservesLocalAccess) {
    SessionAuthority auth(make_auth_json(), 600s, 300s);
    auth.configure_support_policy({60s, 3600s, 4, 64});
    const auto admin_login = auth.login("admin", "AdminPass!2026", SessionAuthority::Clock::now() + 10s);
    ASSERT_EQ(admin_login.status, 200);
    const auto t0 = SessionAuthority::Clock::now();

    // TTL outside [min_ttl, max_ttl] is rejected.
    EXPECT_EQ(auth.create_support_session(admin_login.token, AccessZone::local_lan,
        {"sup_eng", "inc-2", {SessionAccess::read}, 30s}, t0).status, 400);
    EXPECT_EQ(auth.create_support_session(admin_login.token, AccessZone::local_lan,
        {"sup_eng", "inc-2", {SessionAccess::read}, 7200s}, t0).status, 400);

    // Create 120s support session and actively use it up to t0 + 119s.
    const auto sup = auth.create_support_session(admin_login.token, AccessZone::local_lan,
        {"sup_eng", "inc-2", {SessionAccess::read, SessionAccess::alarm_read}, 120s}, t0);
    ASSERT_EQ(sup.status, 201);

    EXPECT_EQ(auth.grant_in_zone(sup.token, AccessZone::vpn, t0 + 60s, true, SessionAccess::read).permission,
              ReadPermission::allowed);
    EXPECT_EQ(auth.grant_in_zone(sup.token, AccessZone::vpn, t0 + 119s, true, SessionAccess::alarm_read).permission,
              ReadPermission::allowed);

    // At exactly t0 + 120s, absolute TTL expires immediately despite recent activity (no idle extension).
    EXPECT_EQ(auth.grant_in_zone(sup.token, AccessZone::vpn, t0 + 120s, false, SessionAccess::read).permission,
              ReadPermission::unauthenticated);
    EXPECT_TRUE(auth.list_support_sessions(t0 + 120s).empty());

    // Local admin access remains completely functional on local_lan.
    const auto local_ok = auth.grant_in_zone(admin_login.token, AccessZone::local_lan, t0 + 125s, false, SessionAccess::wan_write);
    EXPECT_EQ(local_ok.permission, ReadPermission::allowed);
    EXPECT_FALSE(local_ok.support_session);
}

TEST(Mx10SupportSessionTest, ImmediateRevokeBoundedAuditAndZeroTokenLeakage) {
    SessionAuthority auth(make_auth_json(), 600s, 300s);
    auth.configure_support_policy({60s, 3600s, 4, 8});
    const auto admin_login = auth.login("admin", "AdminPass!2026", SessionAuthority::Clock::now() + 10s);
    ASSERT_EQ(admin_login.status, 200);
    const auto t0 = SessionAuthority::Clock::now();

    const auto s1 = auth.create_support_session(admin_login.token, AccessZone::local_lan,
        {"sup_one", "inc-10", {SessionAccess::read}, 600s}, t0);
    const auto s2 = auth.create_support_session(admin_login.token, AccessZone::local_lan,
        {"sup_two", "inc-11", {SessionAccess::read}, 600s}, t0);
    ASSERT_EQ(s1.status, 201);
    ASSERT_EQ(s2.status, 201);

    // Revoke s1 immediately; s2 stays active until revoke_all.
    EXPECT_TRUE(auth.revoke_support_session(admin_login.token, AccessZone::local_lan, s1.session_id, t0 + 5s));
    EXPECT_EQ(auth.grant_in_zone(s1.token, AccessZone::vpn, t0 + 6s, false, SessionAccess::read).permission,
              ReadPermission::unauthenticated);
    EXPECT_EQ(auth.grant_in_zone(s2.token, AccessZone::vpn, t0 + 6s, false, SessionAccess::read).permission,
              ReadPermission::allowed);

    // Generate extra events to verify bounded audit ring buffer (max 8) and zero secret leakage in JSON.
    for (int i = 0; i < 10; ++i) {
        (void)auth.grant_in_zone(s2.token, AccessZone::vpn, t0 + std::chrono::seconds(10 + i), false, SessionAccess::read);
    }
    const auto audit = auth.support_audit_log();
    EXPECT_EQ(audit.size(), 8U);
    const auto json_str = format_support_sessions_json(auth.list_support_sessions(t0 + 25s), audit, t0 + 25s);
    EXPECT_EQ(json_str.find(s1.token), std::string::npos);
    EXPECT_EQ(json_str.find(s2.token), std::string::npos);
    EXPECT_EQ(json_str.find(admin_login.token), std::string::npos);
    const auto parsed = Json::parse(json_str);
    EXPECT_EQ(parsed.at("active_support_sessions").size(), 1U);
    EXPECT_EQ(parsed.at("audit").size(), 8U);

    // Emergency kill-switch revokes remaining sessions while local admin still works.
    EXPECT_EQ(auth.revoke_all_support_sessions(admin_login.token, AccessZone::local_lan, t0 + 30s), 1U);
    EXPECT_EQ(auth.grant_in_zone(s2.token, AccessZone::vpn, t0 + 31s, false, SessionAccess::read).permission,
              ReadPermission::unauthenticated);
    EXPECT_EQ(auth.grant_in_zone(admin_login.token, AccessZone::local_lan, t0 + 31s, false, SessionAccess::read).permission,
              ReadPermission::allowed);
}

TEST(Mx10SupportSessionTest, ConcurrentVpnReadsAuditAndRevokeAreRaceFree) {
    SessionAuthority auth(make_auth_json(), 600s, 300s);
    const auto admin_login = auth.login("admin", "AdminPass!2026", SessionAuthority::Clock::now() + 10s);
    ASSERT_EQ(admin_login.status, 200);
    const auto t0 = SessionAuthority::Clock::now();

    const auto sup = auth.create_support_session(admin_login.token, AccessZone::local_lan,
        {"sup_tsan", "inc-tsan", {SessionAccess::read}, 600s}, t0);
    ASSERT_EQ(sup.status, 201);

    std::atomic<bool> done{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; ++i) {
        threads.emplace_back([&, i] {
            for (int iter = 0; iter < 25; ++iter) {
                const auto at = t0 + std::chrono::seconds(iter + 1);
                if (i == 0) {
                    (void)auth.grant_in_zone(sup.token, AccessZone::vpn, at, false, SessionAccess::read);
                } else if (i == 1) {
                    (void)auth.grant_in_zone(admin_login.token, AccessZone::local_lan, at, false, SessionAccess::read);
                } else {
                    const auto list = auth.list_support_sessions(at);
                    const auto log = auth.support_audit_log();
                    (void)format_support_sessions_json(list, log, at);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    done.store(true);
    EXPECT_TRUE(auth.revoke_support_session(admin_login.token, AccessZone::local_lan, sup.session_id, t0 + 40s));
    EXPECT_TRUE(done.load());
}

}  // namespace
}  // namespace sbk::edge::manager::web
