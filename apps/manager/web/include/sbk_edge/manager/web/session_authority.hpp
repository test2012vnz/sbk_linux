#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::manager::web {

enum class ReadPermission { allowed, unauthenticated, forbidden, rate_limited };
enum class SessionAccess { read, ota_upload, alarm_read, alarm_ack, wan_write, config_backup };
enum class AccessZone { local_lan, vpn, wan_public };

[[nodiscard]] constexpr std::string_view to_string(AccessZone zone) noexcept {
    switch (zone) {
        case AccessZone::local_lan: return "local_lan";
        case AccessZone::vpn: return "vpn";
        case AccessZone::wan_public: return "wan_public";
    }
    return "unknown";
}

[[nodiscard]] constexpr std::string_view to_string(SessionAccess access) noexcept {
    switch (access) {
        case SessionAccess::read: return "read";
        case SessionAccess::ota_upload: return "ota_upload";
        case SessionAccess::alarm_read: return "alarm_read";
        case SessionAccess::alarm_ack: return "alarm_ack";
        case SessionAccess::wan_write: return "wan_write";
        case SessionAccess::config_backup: return "config_backup";
    }
    return "unknown";
}

[[nodiscard]] constexpr bool is_readonly_support_access(SessionAccess access) noexcept {
    return access == SessionAccess::read || access == SessionAccess::alarm_read;
}

enum class SupportAuditEventKind { created, access_granted, access_denied, expired, revoked };

[[nodiscard]] constexpr std::string_view to_string(SupportAuditEventKind kind) noexcept {
    switch (kind) {
        case SupportAuditEventKind::created: return "created";
        case SupportAuditEventKind::access_granted: return "access_granted";
        case SupportAuditEventKind::access_denied: return "access_denied";
        case SupportAuditEventKind::expired: return "expired";
        case SupportAuditEventKind::revoked: return "revoked";
    }
    return "unknown";
}

struct SupportSessionPolicy {
    std::chrono::seconds min_ttl{60};
    std::chrono::seconds max_ttl{14400};
    std::size_t max_active_sessions{4};
    std::size_t max_audit_entries{128};
};

struct SupportSessionRequest {
    std::string support_actor;
    std::string ticket_id;
    std::vector<SessionAccess> scopes;
    std::chrono::seconds requested_ttl{1800};
};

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
        bool support_session{};
    };
    struct SupportSessionCreateResult {
        int status{403};
        std::string session_id{};
        std::string token{};
        Clock::time_point expires_at{};
        const char* reason{"forbidden"};
    };
    struct SupportSessionInfo {
        std::string session_id;
        std::string issued_by;
        std::string support_actor;
        std::string ticket_id;
        std::vector<SessionAccess> scopes;
        Clock::time_point issued_at{};
        Clock::time_point expires_at{};
        std::uint64_t request_count{};
    };
    struct SupportAuditEntry {
        std::uint64_t sequence{};
        SupportAuditEventKind kind{SupportAuditEventKind::created};
        std::string session_id;
        std::string actor;
        std::string ticket_id;
        AccessZone zone{AccessZone::local_lan};
        SessionAccess access{SessionAccess::read};
        Clock::time_point at{};
        std::string detail;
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

    // --- MX10: Read-only TTL support sessions over VPN (GAP09) ---
    void configure_support_policy(SupportSessionPolicy policy);
    [[nodiscard]] SupportSessionCreateResult create_support_session(
        std::string_view admin_token,
        AccessZone caller_zone,
        const SupportSessionRequest& request,
        Clock::time_point now);
    [[nodiscard]] Grant grant_in_zone(
        std::string_view token,
        AccessZone zone,
        Clock::time_point now,
        bool consume_rate,
        SessionAccess access);
    [[nodiscard]] bool revoke_support_session(
        std::string_view admin_token,
        AccessZone caller_zone,
        std::string_view session_id,
        Clock::time_point now);
    [[nodiscard]] std::size_t revoke_all_support_sessions(
        std::string_view admin_token,
        AccessZone caller_zone,
        Clock::time_point now);
    [[nodiscard]] std::vector<SupportSessionInfo> list_support_sessions(Clock::time_point now);
    [[nodiscard]] std::vector<SupportAuditEntry> support_audit_log() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Secret-free JSON formatter for support session listing and audit log.
[[nodiscard]] std::string format_support_sessions_json(
    const std::vector<SessionAuthority::SupportSessionInfo>& sessions,
    const std::vector<SessionAuthority::SupportAuditEntry>& audit,
    SessionAuthority::Clock::time_point now);

}  // namespace sbk::edge::manager::web
