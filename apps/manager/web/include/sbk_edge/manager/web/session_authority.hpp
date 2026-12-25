#pragma once
#include <chrono>
#include <memory>
#include <string>

namespace sbk::edge::manager::web {
enum class ReadPermission { allowed, unauthenticated, forbidden, rate_limited };
enum class SessionAccess { read, ota_upload, alarm_read, alarm_ack, wan_write, config_backup };
struct LoginResult { int status{401}; std::string token; const char* reason{"invalid_credentials"}; };
class SessionAuthority final {
public:
    using Clock = std::chrono::steady_clock;
    struct Grant {
        ReadPermission permission{ReadPermission::unauthenticated};
        std::string account{};
        Clock::time_point expires{};
        bool alarm_ack{};
        std::string backup_session{};
    };
    // Auth JSON is a trusted bounded startup input, containing salted hashes.
    SessionAuthority(std::string_view auth_json, std::chrono::seconds ttl, std::chrono::seconds idle);
    ~SessionAuthority();
    SessionAuthority(const SessionAuthority&) = delete;
    SessionAuthority& operator=(const SessionAuthority&) = delete;
    [[nodiscard]] bool admit_login(Clock::time_point now);
    [[nodiscard]] LoginResult login(std::string_view user, std::string_view password, Clock::time_point deadline);
    [[nodiscard]] ReadPermission authorize(std::string_view token, Clock::time_point now, bool consume_rate = true,
        SessionAccess access = SessionAccess::read);
    [[nodiscard]] Grant grant(std::string_view token, Clock::time_point now, bool consume_rate, SessionAccess access);
    void logout(std::string_view token);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::manager::web
