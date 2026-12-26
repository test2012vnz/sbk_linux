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
enum class SessionAccess {
    read,
    ota_upload,
    alarm_read,
    alarm_ack,
    wan_write,
    config_backup,
    config_write,
    control_write,
    account_admin,
    password_change
};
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
        case SessionAccess::config_write: return "config_write";
        case SessionAccess::control_write: return "control_write";
        case SessionAccess::account_admin: return "account_admin";
        case SessionAccess::password_change: return "password_change";
    }
    return "unknown";
}

[[nodiscard]] constexpr bool is_readonly_support_access(SessionAccess access) noexcept {
    return access == SessionAccess::read || access == SessionAccess::alarm_read;
}

// Mọi quyền khác `read`/`alarm_read` đều là API ghi (bị chặn với phiên support MX10).
[[nodiscard]] constexpr bool is_write_access(SessionAccess access) noexcept {
    switch (access) {
        case SessionAccess::ota_upload:
        case SessionAccess::alarm_ack:
        case SessionAccess::wan_write:
        case SessionAccess::config_backup:
        case SessionAccess::config_write:
        case SessionAccess::control_write:
        case SessionAccess::account_admin:
        case SessionAccess::password_change:
            return true;
        case SessionAccess::read:
        case SessionAccess::alarm_read:
            return false;
    }
    return true;  // giá trị lạ: coi là ghi (fail-closed)
}

// Ma trận quyền theo role (fail-closed: role lạ/rỗng không có quyền nào). `config_backup` vẫn đòi
// thêm backup_session của phiên admin; mọi quyền chỉ áp dụng cho phiên cục bộ trên local_lan.
[[nodiscard]] bool role_allows_access(std::string_view role, SessionAccess access) noexcept;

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

// B3: danh tính phiên hiện tại cho `/api/v1/auth/session` (login + khôi phục phiên khi reload).
// status 200 => username/role hợp lệ; còn lại => 401 `unauthenticated`, username/role rỗng. Không chứa token.
struct SessionInfo { int status{401}; std::string username; std::string role; const char* reason{"unauthenticated"}; };

// OP04: đổi credential. `reason` là mã ngắn cố định (không chứa secret).
struct PasswordChangeResult { int status{401}; std::string rotated_token; const char* reason{"unauthenticated"}; };
struct AccountMutationResult { int status{403}; const char* reason{"local_admin_required"}; };

struct AccountSummary {
    std::string id;
    std::string role;
    bool disabled{};
    bool has_active_session{};
};

enum class AccountAuditKind {
    password_changed,
    credential_rejected,
    password_reset,
    account_disabled,
    account_enabled,
    role_changed,
    operation_denied
};

[[nodiscard]] constexpr std::string_view to_string(AccountAuditKind kind) noexcept {
    switch (kind) {
        case AccountAuditKind::password_changed: return "password_changed";
        case AccountAuditKind::credential_rejected: return "credential_rejected";
        case AccountAuditKind::password_reset: return "password_reset";
        case AccountAuditKind::account_disabled: return "account_disabled";
        case AccountAuditKind::account_enabled: return "account_enabled";
        case AccountAuditKind::role_changed: return "role_changed";
        case AccountAuditKind::operation_denied: return "operation_denied";
    }
    return "unknown";
}

struct AccountAuditEntry {
    std::uint64_t sequence{};
    AccountAuditKind kind{AccountAuditKind::operation_denied};
    std::string actor;
    std::string target_user;
    AccessZone zone{AccessZone::local_lan};
    std::chrono::steady_clock::time_point at{};
    std::string detail;  // mã ngắn cố định, không chứa secret
};

struct AccountPolicy {
    std::size_t max_audit_entries{128};  // 0 = tắt audit, tối đa 1024
};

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
    // Tra cứu chỉ-đọc username/role của phiên cục bộ: không tiêu rate credit, không gia hạn idle,
    // token sai dạng/không tồn tại/hết hạn/đã logout => 401 `unauthenticated`.
    [[nodiscard]] SessionInfo describe_session(std::string_view token, Clock::time_point now);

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

    // --- OP04: vòng đời tài khoản và đổi credential ---
    // Tự đổi mật khẩu: chỉ phiên cục bộ trên local_lan (support/restricted -> 403, token sai/hết hạn -> 401,
    // quá deadline -> 504, mật khẩu mới sai chuẩn -> 400, sai mật khẩu hiện tại -> 401, đổi đồng thời -> 409).
    // PBKDF2 luôn chạy ngoài lock; thành công thu hồi mọi phiên cũ của user và cấp `rotated_token`.
    [[nodiscard]] PasswordChangeResult change_password(
        std::string_view token,
        AccessZone caller_zone,
        std::string_view current_password,
        std::string_view new_password,
        Clock::time_point now,
        Clock::time_point deadline);
    [[nodiscard]] AccountMutationResult admin_reset_password(
        std::string_view admin_token,
        AccessZone caller_zone,
        std::string_view target_user,
        std::string_view new_password,
        Clock::time_point now,
        Clock::time_point deadline);
    // Chặn khóa admin active cuối cùng (409 last_active_admin_protected); khóa thì thu hồi phiên của target.
    [[nodiscard]] AccountMutationResult admin_set_account_disabled(
        std::string_view admin_token,
        AccessZone caller_zone,
        std::string_view target_user,
        bool disabled,
        Clock::time_point now);
    // Đổi role thu hồi phiên của target để buộc đăng nhập lại nhận tập quyền mới.
    [[nodiscard]] AccountMutationResult admin_set_account_role(
        std::string_view admin_token,
        AccessZone caller_zone,
        std::string_view target_user,
        std::string_view new_role,
        Clock::time_point now);

    // JSON bền đúng schemas/web-users-v1.schema.json (có salt/hash, KHÔNG có mật khẩu); chỉ cho Manager
    // lưu atomic, tuyệt đối không phải API response.
    [[nodiscard]] std::string export_accounts_v1_json() const;
    [[nodiscard]] std::vector<AccountSummary> list_accounts(Clock::time_point now);
    void configure_account_policy(AccountPolicy policy);
    [[nodiscard]] std::vector<AccountAuditEntry> account_audit_log() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Body 200 của `/api/v1/auth/session`: {"authenticated":true,"username":...,"role":...}. Chỉ nhận SessionInfo 200.
[[nodiscard]] std::string format_session_info_json(const SessionInfo& info);

// Secret-free JSON formatter for support session listing and audit log.
[[nodiscard]] std::string format_support_sessions_json(
    const std::vector<SessionAuthority::SupportSessionInfo>& sessions,
    const std::vector<SessionAuthority::SupportAuditEntry>& audit,
    SessionAuthority::Clock::time_point now);

// Secret-free JSON cho danh sách tài khoản và audit OP04: chỉ id/role/disabled/has_active_session
// và sự kiện; không bao giờ có salt, hash, mật khẩu hay token.
[[nodiscard]] std::string format_accounts_json(
    const std::vector<AccountSummary>& accounts,
    const std::vector<AccountAuditEntry>& audit);

}  // namespace sbk::edge::manager::web
