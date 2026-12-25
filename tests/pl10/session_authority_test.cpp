#include <sbk_edge/manager/web/session_authority.hpp>
#include "bounded_executor.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <fstream>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <array>
#include <future>
#include <stdexcept>

namespace sbk::edge::manager::web::test {
namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto byte : bytes) { text.push_back(digits[byte >> 4]); text.push_back(digits[byte & 15U]); }
    return text;
}
struct Accounts {
    std::string password;
    Json data{{"schema_version", 1}, {"users", Json::array()}};
    Accounts() {
        std::array<unsigned char, 24> random{};
        if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) { throw std::runtime_error("fixture_random"); }
        password = hex(random);
        for (const auto* role : {"viewer", "restricted", "admin"}) {
            std::array<unsigned char, 16> salt{};
            std::array<unsigned char, 32> hash{};
            if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1 ||
                PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(), static_cast<int>(salt.size()),
                    600000, EVP_sha256(), static_cast<int>(hash.size()), hash.data()) != 1) { throw std::runtime_error("fixture_hash"); }
            data["users"].push_back({{"id", role}, {"role", role}, {"disabled", std::string_view(role) == "admin"},
                {"salt_hex", hex(salt)}, {"password_hash_hex", hex(hash)}});
        }
    }
};
}
TEST(WebSession, InvalidAccountsFailClosed) {
    EXPECT_THROW(SessionAuthority("{}", 5s, 1s), std::exception);
    Accounts fixture;
    std::ifstream schema(std::string(SBK_EDGE_SOURCE_ROOT) + "/schemas/web-users-v1.schema.json");
    ASSERT_TRUE(schema.good());
    nlohmann::json_schema::json_validator validator;
    validator.set_root_schema(Json::parse(schema));
    EXPECT_NO_THROW((void)validator.validate(fixture.data));
    auto invalid = fixture.data;
    invalid["schema_version"] = 1.0;
    EXPECT_THROW(SessionAuthority(invalid.dump(), 5s, 1s), std::exception);
    const auto encoded = fixture.data.dump();
    const auto duplicate = std::string("{\"schema_version\":1,") + encoded.substr(1);
    EXPECT_THROW(SessionAuthority(duplicate, 5s, 1s), std::exception);
    invalid = fixture.data;
    invalid["users"][0]["salt_hex"] = "not_hex";
    EXPECT_THROW(SessionAuthority(invalid.dump(), 5s, 1s), std::exception);
    fixture.data["users"][1]["id"] = "viewer";
    EXPECT_THROW(SessionAuthority(fixture.data.dump(), 5s, 1s), std::exception);
    EXPECT_THROW(SessionAuthority(fixture.data.dump(), 5s, 6s), std::exception);
}
TEST(WebSession, AuthenticationRolesLogoutAndRotation) {
    Accounts fixture;
    SessionAuthority authority(fixture.data.dump(), 5s, 2s);
    const auto login = authority.login("viewer", fixture.password, SessionAuthority::Clock::now() + 3s);
    ASSERT_EQ(login.status, 200);
    EXPECT_EQ(login.token.size(), 64);
    EXPECT_EQ(authority.authorize(login.token, SessionAuthority::Clock::now()), ReadPermission::allowed);
    const auto replacement = authority.login("viewer", fixture.password, SessionAuthority::Clock::now() + 3s);
    ASSERT_EQ(replacement.status, 200);
    EXPECT_NE(replacement.token, login.token);
    EXPECT_EQ(authority.authorize(login.token, SessionAuthority::Clock::now()), ReadPermission::unauthenticated);
    const auto denied = authority.login("restricted", fixture.password, SessionAuthority::Clock::now() + 3s);
    ASSERT_EQ(denied.status, 200);
    EXPECT_EQ(authority.authorize(denied.token, SessionAuthority::Clock::now()), ReadPermission::forbidden);
    EXPECT_EQ(authority.login("admin", fixture.password, SessionAuthority::Clock::now() + 3s).status, 401);
    EXPECT_EQ(authority.login("unknown", fixture.password, SessionAuthority::Clock::now() + 3s).status, 401);
    EXPECT_EQ(authority.login("viewer", fixture.password, SessionAuthority::Clock::now()).status, 504);
    authority.logout(replacement.token);
    EXPECT_EQ(authority.authorize(replacement.token, SessionAuthority::Clock::now()), ReadPermission::unauthenticated);
}
TEST(WebSession, RateAndExpiryUseMonotonicTime) {
    Accounts fixture;
    SessionAuthority authority(fixture.data.dump(), 5s, 2s);
    const auto login = authority.login("viewer", fixture.password, SessionAuthority::Clock::now() + 3s);
    ASSERT_EQ(login.status, 200);
    const auto now = SessionAuthority::Clock::now();
    EXPECT_EQ(authority.authorize(login.token, now, false), ReadPermission::allowed);
    EXPECT_EQ(authority.authorize(login.token, now), ReadPermission::allowed);
    EXPECT_EQ(authority.authorize(login.token, now), ReadPermission::allowed);
    EXPECT_EQ(authority.authorize(login.token, now), ReadPermission::rate_limited);
    EXPECT_EQ(authority.authorize(login.token, now + 2s), ReadPermission::unauthenticated);
    const auto new_login = authority.login("viewer", fixture.password, SessionAuthority::Clock::now() + 3s);
    ASSERT_EQ(new_login.status, 200);
    EXPECT_EQ(authority.authorize(new_login.token, SessionAuthority::Clock::now() + 6s), ReadPermission::unauthenticated);
    for (unsigned i = 0; i < 4; ++i) { EXPECT_TRUE(authority.admit_login(now)); }
    EXPECT_FALSE(authority.admit_login(now));
}
TEST(WebSession, AlarmGrantFollowsSessionRotationAndLogout) {
    Accounts fixture;
    fixture.data["users"][2]["role"] = "operator";
    fixture.data["users"][2]["disabled"] = false;
    const auto time = SessionAuthority::Clock::now;
    SessionAuthority authority(fixture.data.dump(), 30s, 10s);
    const auto viewer = authority.login("viewer", fixture.password, time() + 3s);
    const auto operator_session = authority.login("admin", fixture.password, time() + 3s);
    ASSERT_EQ(viewer.status, 200);
    ASSERT_EQ(operator_session.status, 200);
    EXPECT_EQ(authority.grant(viewer.token, time(), false, SessionAccess::alarm_ack).permission, ReadPermission::forbidden);
    EXPECT_FALSE(authority.grant(viewer.token, time(), false, SessionAccess::alarm_read).alarm_ack);
    const auto grant = authority.grant(operator_session.token, time(), true, SessionAccess::alarm_ack);
    EXPECT_EQ(grant.permission, ReadPermission::allowed);
    EXPECT_EQ(grant.account, "admin");
    EXPECT_GT(grant.expires, time());
    EXPECT_EQ(authority.authorize(operator_session.token, time(), false, SessionAccess::ota_upload), ReadPermission::forbidden);
    const auto replacement = authority.login("admin", fixture.password, time() + 3s);
    ASSERT_EQ(replacement.status, 200);
    EXPECT_EQ(authority.grant(operator_session.token, time(), false, SessionAccess::alarm_ack).permission, ReadPermission::unauthenticated);
    const auto before_logout = authority.grant(replacement.token, time(), false, SessionAccess::alarm_ack);
    authority.logout(replacement.token);
    EXPECT_EQ(before_logout.permission, ReadPermission::allowed);
    EXPECT_EQ(authority.grant(replacement.token, time(), false, SessionAccess::alarm_ack).permission, ReadPermission::unauthenticated);
}
TEST(WebSession, QueuedAlarmAckRechecksSessionBeforeHandoff) {
    Accounts fixture;
    fixture.data["users"][2]["role"] = "operator";
    fixture.data["users"][2]["disabled"] = false;
    using Clock = SessionAuthority::Clock;
    SessionAuthority authority(fixture.data.dump(), 30s, 10s);
    auto login = [&] { return authority.login("admin", fixture.password, Clock::now() + 3s); };
    auto session = login();
    ASSERT_EQ(session.status, 200);
    for (const bool rotate : {false, true}) {
        ASSERT_EQ(authority.authorize(session.token, Clock::now(), false, SessionAccess::alarm_ack), ReadPermission::allowed);
        std::promise<void> held_a, held_b, allow_workers;
        auto first = held_a.get_future();
        auto second = held_b.get_future();
        auto gate = allow_workers.get_future().share();
        std::promise<SessionAuthority::Grant> result;
        auto permission = result.get_future();
        detail::Executor executor;
        ASSERT_TRUE(executor.submit([&] { held_a.set_value(); (void)gate.wait_for(5s); }));
        ASSERT_TRUE(executor.submit([&] { held_b.set_value(); (void)gate.wait_for(5s); }));
        ASSERT_EQ(first.wait_for(1s), std::future_status::ready);
        ASSERT_EQ(second.wait_for(1s), std::future_status::ready);
        ASSERT_TRUE(executor.submit([&, token = session.token] {
            result.set_value(authority.grant(token, Clock::now(), true, SessionAccess::alarm_ack));
        }));
        EXPECT_EQ(permission.wait_for(0ms), std::future_status::timeout);
        if (rotate) { session = login(); }
        else { authority.logout(session.token); }
        allow_workers.set_value();
        ASSERT_EQ(permission.wait_for(1s), std::future_status::ready);
        const auto rejected = permission.get();
        EXPECT_EQ(rejected.permission, ReadPermission::unauthenticated);
        EXPECT_TRUE(rejected.account.empty());
        if (!rotate) { session = login(); }
        ASSERT_EQ(session.status, 200);
        EXPECT_EQ(authority.grant(session.token, Clock::now(), false, SessionAccess::alarm_ack).permission, ReadPermission::allowed);
    }
}
}  // namespace sbk::edge::manager::web::test
