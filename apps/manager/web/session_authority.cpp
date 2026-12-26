#include <sbk_edge/manager/web/session_authority.hpp>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <vector>
#include "strict_json.hpp"

namespace sbk::edge::manager::web {
namespace {
using Json = nlohmann::json;
using Digest = std::array<unsigned char, 32>;
bool identifier(std::string_view value) {
    return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}
bool ticket_identifier(std::string_view value) {
    return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}
unsigned char nibble(char c) {
    if (c >= '0' && c <= '9') { return static_cast<unsigned char>(c - '0'); }
    if (c >= 'a' && c <= 'f') { return static_cast<unsigned char>(c - 'a' + 10); }
    throw std::runtime_error("web_auth_invalid");
}
template<std::size_t Size> std::array<unsigned char, Size> unhex(std::string_view text) {
    if (text.size() != Size * 2) { throw std::runtime_error("web_auth_invalid"); }
    std::array<unsigned char, Size> result{};
    for (std::size_t i = 0; i < Size; ++i) { result[i] = static_cast<unsigned char>((nibble(text[i * 2]) << 4) | nibble(text[i * 2 + 1])); }
    return result;
}
std::string new_token() {
    Digest random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) { throw std::runtime_error("web_crypto_failed"); }
    constexpr char chars[] = "0123456789abcdef";
    std::string token;
    for (auto byte : random) { token.push_back(chars[byte >> 4]); token.push_back(chars[byte & 15U]); }
    OPENSSL_cleanse(random.data(), random.size());
    return token;
}
Digest token_digest(std::string_view token) {
    Digest value{};
    unsigned int size{};
    if (EVP_Digest(token.data(), token.size(), value.data(), &size, EVP_sha256(), nullptr) != 1 || size != value.size()) {
        throw std::runtime_error("web_crypto_failed");
    }
    return value;
}
std::string hex_encode(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) { text.push_back(digits[data[i] >> 4U]); text.push_back(digits[data[i] & 15U]); }
    return text;
}
bool known_role(std::string_view role) {
    return role == "viewer" || role == "operator" || role == "admin" || role == "restricted";
}
// Mật khẩu mới: 12..128 byte, không có ký tự điều khiển.
bool valid_password_text(std::string_view value) {
    return value.size() >= 12 && value.size() <= 128 && std::none_of(value.begin(), value.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20U || u == 0x7FU;
    });
}
constexpr int kPbkdf2Iterations = 600000;
bool pbkdf2(std::string_view password, const std::array<unsigned char, 16>& salt, Digest& out) {
    return PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(),
        static_cast<int>(salt.size()), kPbkdf2Iterations, EVP_sha256(), static_cast<int>(out.size()), out.data()) == 1;
}
bool token_shape(std::string_view token) {
    return token.size() == 64 && std::all_of(token.begin(), token.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
}  // namespace

bool role_allows_access(std::string_view role, SessionAccess access) noexcept {
    if (role == "admin") {
        switch (access) {
            case SessionAccess::read: case SessionAccess::ota_upload: case SessionAccess::alarm_read:
            case SessionAccess::alarm_ack: case SessionAccess::wan_write: case SessionAccess::config_backup:
            case SessionAccess::config_write: case SessionAccess::control_write:
            case SessionAccess::account_admin: case SessionAccess::password_change:
                return true;
        }
        return false;
    }
    if (role == "operator") {
        return access == SessionAccess::read || access == SessionAccess::alarm_read ||
               access == SessionAccess::password_change || access == SessionAccess::alarm_ack ||
               access == SessionAccess::control_write;
    }
    if (role == "viewer") {
        return access == SessionAccess::read || access == SessionAccess::alarm_read ||
               access == SessionAccess::password_change;
    }
    return false;  // restricted, rỗng hoặc role lạ
}

class SessionAuthority::Impl {
public:
    using Salt = std::array<unsigned char, 16>;
    struct Account {
        std::string user, role;
        Salt salt;
        Digest hash;
        bool disabled{};
        std::uint64_t credential_version{};  // tăng mỗi khi đổi mật khẩu/role/khóa: chống TOCTOU ngoài lock
    };
    struct Session {
        std::string user;
        std::string role;
        Clock::time_point issued, last;
        double credits{2};
        Clock::time_point rate;
        std::string backup_session;
    };
    struct SupportSession {
        std::string session_id;
        std::string issued_by;
        std::string support_actor;
        std::string ticket_id;
        std::vector<SessionAccess> scopes;
        Clock::time_point issued_at{};
        Clock::time_point expires_at{};
        double credits{2};
        Clock::time_point rate{};
        std::uint64_t request_count{};
    };

    std::vector<Account> accounts;
    std::chrono::seconds ttl, idle;
    std::map<Digest, Session> sessions;
    std::map<Digest, SupportSession> support_sessions;
    SupportSessionPolicy support_policy{};
    std::deque<SupportAuditEntry> support_audit;
    std::uint64_t audit_seq{};
    AccountPolicy account_policy{};
    std::deque<AccountAuditEntry> account_audit;
    std::uint64_t account_audit_seq{};
    std::mutex mutex;
    double login_credits{4};
    Clock::time_point login_rate{Clock::now()};

    Impl(std::string_view input, std::chrono::seconds lifetime, std::chrono::seconds inactivity) : ttl(lifetime), idle(inactivity) {
        if (input.size() > 16384 || ttl < std::chrono::seconds(2) || ttl > std::chrono::seconds(900) ||
            idle < std::chrono::seconds(1) || idle > ttl) { throw std::runtime_error("web_auth_invalid"); }
        const auto document = detail::parse_web_json(input);
        if (!document.is_object() || document.size() != 2 || !document.at("schema_version").is_number_unsigned() ||
            document.at("schema_version").get<std::uint64_t>() != 1 || !document.at("users").is_array() ||
            document.at("users").empty() || document.at("users").size() > 16) { throw std::runtime_error("web_auth_invalid"); }
        for (const auto& item : document.at("users")) {
            if (!item.is_object() || item.size() != 5 || !item.at("disabled").is_boolean()) { throw std::runtime_error("web_auth_invalid"); }
            Account account{item.at("id").get<std::string>(), item.at("role").get<std::string>(),
                unhex<16>(item.at("salt_hex").get<std::string>()), unhex<32>(item.at("password_hash_hex").get<std::string>()), item.at("disabled").get<bool>()};
            if (!identifier(account.user) || !known_role(account.role) ||
                std::any_of(accounts.begin(), accounts.end(), [&](const auto& a) { return a.user == account.user || a.salt == account.salt; })) {
                throw std::runtime_error("web_auth_invalid");
            }
            accounts.push_back(std::move(account));
        }
    }

    bool expired(const Session& s, Clock::time_point now) const {
        // `now` do mỗi request tự đọc trước khi vào lock nên có thể cũ hơn `last` do request đồng thời
        // ghi: lệch đó không được hủy phiên (chỉ `now < issued` mới là bất thường thật sự).
        return now < s.issued || now - s.issued >= ttl || now - s.last >= idle;
    }

    bool support_expired(const SupportSession& s, Clock::time_point now) const {
        return now < s.issued_at || now >= s.expires_at;
    }

    void append_audit_locked(
        SupportAuditEventKind kind,
        std::string_view session_id,
        std::string_view actor,
        std::string_view ticket_id,
        AccessZone zone,
        SessionAccess access,
        Clock::time_point at,
        std::string_view detail) {
        if (support_policy.max_audit_entries == 0) {
            return;
        }
        while (support_audit.size() >= support_policy.max_audit_entries) {
            support_audit.pop_front();
        }
        support_audit.push_back(SupportAuditEntry{
            ++audit_seq,
            kind,
            std::string(session_id),
            std::string(actor),
            std::string(ticket_id),
            zone,
            access,
            at,
            std::string(detail),
        });
    }

    void sweep_expired_support_locked(Clock::time_point now) {
        for (auto it = support_sessions.begin(); it != support_sessions.end(); ) {
            if (support_expired(it->second, now)) {
                append_audit_locked(
                    SupportAuditEventKind::expired,
                    it->second.session_id,
                    it->second.support_actor,
                    it->second.ticket_id,
                    AccessZone::vpn,
                    SessionAccess::read,
                    now,
                    "ttl_expired");
                it = support_sessions.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Verifies a local admin session without touching support session tables.
    std::optional<std::string> verify_local_admin_locked(
        std::string_view admin_token, AccessZone caller_zone, Clock::time_point now) {
        if (caller_zone != AccessZone::local_lan || !token_shape(admin_token)) {
            return std::nullopt;
        }
        const auto key = token_digest(admin_token);
        const auto found = sessions.find(key);
        if (found == sessions.end()) {
            return std::nullopt;
        }
        if (expired(found->second, now)) {
            sessions.erase(found);
            return std::nullopt;
        }
        if (found->second.role != "admin") {
            return std::nullopt;
        }
        return found->second.user;
    }

    Grant grant_local_locked(const Digest& key, Clock::time_point now, bool consume_rate, SessionAccess access) {
        const auto found = sessions.find(key);
        if (found == sessions.end()) { return {}; }
        if (expired(found->second, now)) { sessions.erase(found); return {}; }
        auto& session = found->second;
        if (!role_allows_access(session.role, access) ||
            (access == SessionAccess::config_backup && session.backup_session.empty())) { return {ReadPermission::forbidden}; }
        if (consume_rate) {
            // Request đồng thời có `now` cũ hơn lần ghi gần nhất được coi là cùng thời điểm (không hủy phiên).
            const auto at = std::max(now, session.rate);
            session.credits = std::min(2.0, session.credits + std::chrono::duration<double>(at - session.rate).count() * 2);
            session.rate = at;
            if (session.credits < 1) { return {ReadPermission::rate_limited}; }
            session.credits -= 1;
            if (access != SessionAccess::alarm_ack) { session.last = std::max(session.last, now); }
        }
        const auto backup = access == SessionAccess::config_backup;
        return {ReadPermission::allowed, is_write_access(access) ? session.user : std::string{},
            std::min(session.issued + ttl, session.last + idle), role_allows_access(session.role, SessionAccess::alarm_ack),
            backup ? session.backup_session : std::string{}, false};
    }

    // --- OP04 helpers (gọi khi đang giữ mutex) ---
    Account* find_account_locked(std::string_view user) {
        const auto it = std::find_if(accounts.begin(), accounts.end(), [&](const auto& a) { return a.user == user; });
        return it == accounts.end() ? nullptr : &*it;
    }

    std::size_t active_admin_count_locked() const {
        return static_cast<std::size_t>(std::count_if(accounts.begin(), accounts.end(),
            [](const auto& a) { return a.role == "admin" && !a.disabled; }));
    }

    void revoke_user_sessions_locked(std::string_view user) {
        std::erase_if(sessions, [&](const auto& entry) { return entry.second.user == user; });
    }

    bool salt_in_use_locked(const Salt& salt) const {
        return std::any_of(accounts.begin(), accounts.end(), [&](const auto& a) { return a.salt == salt; });
    }

    void append_account_audit_locked(AccountAuditKind kind, std::string_view actor, std::string_view target,
                                     AccessZone zone, Clock::time_point at, std::string_view detail) {
        if (account_policy.max_audit_entries == 0) { return; }
        while (account_audit.size() >= account_policy.max_audit_entries) { account_audit.pop_front(); }
        account_audit.push_back(AccountAuditEntry{++account_audit_seq, kind, std::string(actor), std::string(target),
            zone, at, std::string(detail)});
    }

    // Phiên cục bộ còn hạn của `token` (xóa nếu hết hạn); nullptr nếu không có.
    Session* local_session_locked(const Digest& key, Clock::time_point now) {
        const auto found = sessions.find(key);
        if (found == sessions.end()) { return nullptr; }
        if (expired(found->second, now)) { sessions.erase(found); return nullptr; }
        return &found->second;
    }

    // Kiểm tra caller là admin cục bộ trên local_lan cho API quản trị tài khoản.
    // Trả tên admin, hoặc nullopt kèm 403. Chỉ ghi audit khi biết rõ danh tính bị từ chối.
    std::optional<std::string> require_admin_locked(std::string_view token, AccessZone zone, Clock::time_point now,
                                                    std::string_view operation) {
        if (!token_shape(token)) { return std::nullopt; }
        const auto key = token_digest(token);
        if (support_sessions.contains(key)) {
            append_account_audit_locked(AccountAuditKind::operation_denied, "support_session", "", zone, now,
                std::string(operation) + ":support_session_forbidden");
            return std::nullopt;
        }
        const Session* session = local_session_locked(key, now);
        if (session == nullptr) { return std::nullopt; }
        if (zone != AccessZone::local_lan || !role_allows_access(session->role, SessionAccess::account_admin)) {
            append_account_audit_locked(AccountAuditKind::operation_denied, session->user, "", zone, now,
                std::string(operation) + (zone != AccessZone::local_lan ? ":local_lan_required" : ":admin_required"));
            return std::nullopt;
        }
        return session->user;
    }

    // Phát hành phiên mới cho `account` (đã giữ lock). Trả token.
    std::string issue_session_locked(const Account& account, Clock::time_point now) {
        auto token = new_token();
        auto backup_session = account.role == "admin" ? new_token().substr(0, 32) : std::string{};
        sessions.emplace(token_digest(token), Session{account.user, account.role, now, now, 2, now, std::move(backup_session)});
        return token;
    }
};

SessionAuthority::SessionAuthority(std::string_view json, std::chrono::seconds ttl, std::chrono::seconds idle)
    : impl_(std::make_unique<Impl>(json, ttl, idle)) {}
SessionAuthority::~SessionAuthority() = default;

bool SessionAuthority::admit_login(Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    if (now < impl_->login_rate) { return false; }
    impl_->login_credits = std::min(4.0, impl_->login_credits + std::chrono::duration<double>(now - impl_->login_rate).count());
    impl_->login_rate = now;
    if (impl_->login_credits < 1) { return false; }
    impl_->login_credits -= 1;
    return true;
}

LoginResult SessionAuthority::login(std::string_view user, std::string_view password, Clock::time_point deadline) {
    if (Clock::now() >= deadline) { return {504, {}, "request_deadline"}; }
    if (!identifier(user) || password.size() < 12 || password.size() > 128) { return {}; }
    // Chụp snapshot tài khoản dưới lock, chạy PBKDF2 ngoài lock, rồi kiểm lại trước khi cấp phiên.
    Impl::Account snapshot{};
    bool known = false;
    {
        std::lock_guard lock(impl_->mutex);
        const auto* account = impl_->find_account_locked(user);
        known = account != nullptr;
        snapshot = known ? *account : impl_->accounts.front();  // tài khoản giả để cân bằng thời gian
    }
    Digest hash{};
    const bool computed = pbkdf2(password, snapshot.salt, hash);
    const bool correct = computed && CRYPTO_memcmp(hash.data(), snapshot.hash.data(), hash.size()) == 0;
    OPENSSL_cleanse(hash.data(), hash.size());
    if (!computed) { return {500, {}, "internal_error"}; }
    if (!correct || !known || snapshot.disabled) { return {}; }
    auto token = new_token();
    auto backup_session = snapshot.role == "admin" ? new_token().substr(0, 32) : std::string{};
    const auto key = token_digest(token);
    const auto now = Clock::now();
    if (now >= deadline) { return {504, {}, "request_deadline"}; }
    std::lock_guard lock(impl_->mutex);
    const auto* current = impl_->find_account_locked(snapshot.user);
    if (current == nullptr || current->disabled || current->credential_version != snapshot.credential_version ||
        current->role != snapshot.role) {
        return {};  // đổi mật khẩu/role/khóa trong lúc đang băm: không cấp phiên
    }
    std::erase_if(impl_->sessions, [&](const auto& entry) { return entry.second.user == snapshot.user || impl_->expired(entry.second, now); });
    if (impl_->sessions.size() >= 16) { return {429, {}, "rate_limited"}; }
    impl_->sessions.emplace(key, Impl::Session{snapshot.user, snapshot.role, now, now, 2, now, std::move(backup_session)});
    return {200, std::move(token), nullptr};
}

ReadPermission SessionAuthority::authorize(std::string_view token, Clock::time_point now, bool consume_rate, SessionAccess access) {
    return grant(token, now, consume_rate, access).permission;
}

SessionAuthority::Grant SessionAuthority::grant(std::string_view token, Clock::time_point now, bool consume_rate, SessionAccess access) {
    if (!token_shape(token)) { return {}; }
    const auto key = token_digest(token);
    std::lock_guard lock(impl_->mutex);
    return impl_->grant_local_locked(key, now, consume_rate, access);
}

void SessionAuthority::logout(std::string_view token) {
    if (!token_shape(token)) { return; }
    const auto key = token_digest(token);
    std::lock_guard lock(impl_->mutex);
    impl_->sessions.erase(key);
}

SessionInfo SessionAuthority::describe_session(std::string_view token, Clock::time_point now) {
    SessionInfo info;
    if (!token_shape(token)) { return info; }
    const auto key = token_digest(token);
    std::lock_guard lock(impl_->mutex);
    const auto found = impl_->sessions.find(key);
    if (found == impl_->sessions.end()) { return info; }
    if (impl_->expired(found->second, now)) { impl_->sessions.erase(found); return info; }
    info.status = 200;
    info.username = found->second.user;
    info.role = found->second.role;
    info.reason = nullptr;
    return info;
}

std::string format_session_info_json(const SessionInfo& info) {
    return Json{{"authenticated", info.status == 200}, {"username", info.username}, {"role", info.role}}.dump();
}

void SessionAuthority::configure_support_policy(SupportSessionPolicy policy) {
    if (policy.min_ttl < std::chrono::seconds(1) || policy.max_ttl < policy.min_ttl ||
        policy.max_ttl > std::chrono::seconds(86400) || policy.max_active_sessions == 0 ||
        policy.max_active_sessions > 16 || policy.max_audit_entries > 1024) {
        throw std::runtime_error("support_policy_invalid");
    }
    std::lock_guard lock(impl_->mutex);
    impl_->support_policy = policy;
    while (impl_->support_audit.size() > policy.max_audit_entries) {
        impl_->support_audit.pop_front();
    }
}

SessionAuthority::SupportSessionCreateResult SessionAuthority::create_support_session(
    std::string_view admin_token,
    AccessZone caller_zone,
    const SupportSessionRequest& request,
    Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    const auto admin = impl_->verify_local_admin_locked(admin_token, caller_zone, now);
    if (!admin) {
        return {403, {}, {}, {}, "local_admin_required"};
    }
    if (!identifier(request.support_actor) || !ticket_identifier(request.ticket_id) ||
        request.scopes.empty()) {
        return {400, {}, {}, {}, "invalid_support_request"};
    }
    if (request.requested_ttl < impl_->support_policy.min_ttl ||
        request.requested_ttl > impl_->support_policy.max_ttl) {
        return {400, {}, {}, {}, "ttl_out_of_bounds"};
    }
    std::vector<SessionAccess> dedup_scopes;
    for (const auto scope : request.scopes) {
        if (!is_readonly_support_access(scope)) {
            return {403, {}, {}, {}, "write_scope_forbidden"};
        }
        if (std::find(dedup_scopes.begin(), dedup_scopes.end(), scope) == dedup_scopes.end()) {
            dedup_scopes.push_back(scope);
        }
    }

    impl_->sweep_expired_support_locked(now);
    if (impl_->support_sessions.size() >= impl_->support_policy.max_active_sessions) {
        return {429, {}, {}, {}, "support_session_limit"};
    }

    auto token = new_token();
    auto session_id = "sup-" + new_token().substr(0, 16);
    const auto key = token_digest(token);
    const auto expires_at = now + request.requested_ttl;

    impl_->support_sessions.emplace(key, Impl::SupportSession{
        session_id,
        *admin,
        request.support_actor,
        request.ticket_id,
        std::move(dedup_scopes),
        now,
        expires_at,
        2.0,
        now,
        0,
    });
    impl_->append_audit_locked(
        SupportAuditEventKind::created,
        session_id,
        request.support_actor,
        request.ticket_id,
        caller_zone,
        SessionAccess::read,
        now,
        "issued_by:" + *admin);
    return {201, std::move(session_id), std::move(token), expires_at, nullptr};
}

SessionAuthority::Grant SessionAuthority::grant_in_zone(
    std::string_view token,
    AccessZone zone,
    Clock::time_point now,
    bool consume_rate,
    SessionAccess access) {
    if (!token_shape(token)) {
        return {};
    }
    const auto key = token_digest(token);
    std::lock_guard lock(impl_->mutex);

    // 1. Check support session table first (strict VPN-only, read-only, hard absolute TTL).
    if (const auto it = impl_->support_sessions.find(key); it != impl_->support_sessions.end()) {
        auto& sup = it->second;
        if (impl_->support_expired(sup, now)) {
            impl_->append_audit_locked(
                SupportAuditEventKind::expired,
                sup.session_id,
                sup.support_actor,
                sup.ticket_id,
                zone,
                access,
                now,
                "ttl_expired");
            impl_->support_sessions.erase(it);
            return {ReadPermission::unauthenticated};
        }
        if (zone != AccessZone::vpn) {
            impl_->append_audit_locked(
                SupportAuditEventKind::access_denied,
                sup.session_id,
                sup.support_actor,
                sup.ticket_id,
                zone,
                access,
                now,
                "non_vpn_zone");
            return {ReadPermission::forbidden};
        }
        if (!is_readonly_support_access(access)) {
            impl_->append_audit_locked(
                SupportAuditEventKind::access_denied,
                sup.session_id,
                sup.support_actor,
                sup.ticket_id,
                zone,
                access,
                now,
                "write_forbidden");
            return {ReadPermission::forbidden};
        }
        if (std::find(sup.scopes.begin(), sup.scopes.end(), access) == sup.scopes.end()) {
            impl_->append_audit_locked(
                SupportAuditEventKind::access_denied,
                sup.session_id,
                sup.support_actor,
                sup.ticket_id,
                zone,
                access,
                now,
                "scope_denied");
            return {ReadPermission::forbidden};
        }
        if (consume_rate) {
            if (now < sup.rate) {
                return {ReadPermission::unauthenticated};
            }
            sup.credits = std::min(2.0, sup.credits + std::chrono::duration<double>(now - sup.rate).count() * 2.0);
            sup.rate = now;
            if (sup.credits < 1.0) {
                return {ReadPermission::rate_limited};
            }
            sup.credits -= 1.0;
        }
        // Absolute TTL is never extended by activity.
        ++sup.request_count;
        impl_->append_audit_locked(
            SupportAuditEventKind::access_granted,
            sup.session_id,
            sup.support_actor,
            sup.ticket_id,
            zone,
            access,
            now,
            "ok");
        return {ReadPermission::allowed, sup.support_actor, sup.expires_at, false, {}, true};
    }

    // 2. Local operator/admin/viewer sessions remain strictly independent on local_lan.
    if (!impl_->sessions.contains(key)) {
        return {ReadPermission::unauthenticated};
    }
    if (zone != AccessZone::local_lan) {
        return {ReadPermission::forbidden};
    }
    return impl_->grant_local_locked(key, now, consume_rate, access);
}

bool SessionAuthority::revoke_support_session(
    std::string_view admin_token,
    AccessZone caller_zone,
    std::string_view session_id,
    Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    const auto admin = impl_->verify_local_admin_locked(admin_token, caller_zone, now);
    if (!admin) {
        return false;
    }
    for (auto it = impl_->support_sessions.begin(); it != impl_->support_sessions.end(); ++it) {
        if (it->second.session_id == session_id) {
            impl_->append_audit_locked(
                SupportAuditEventKind::revoked,
                it->second.session_id,
                it->second.support_actor,
                it->second.ticket_id,
                caller_zone,
                SessionAccess::read,
                now,
                "revoked_by:" + *admin);
            impl_->support_sessions.erase(it);
            return true;
        }
    }
    return false;
}

std::size_t SessionAuthority::revoke_all_support_sessions(
    std::string_view admin_token,
    AccessZone caller_zone,
    Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    const auto admin = impl_->verify_local_admin_locked(admin_token, caller_zone, now);
    if (!admin) {
        return 0;
    }
    const auto count = impl_->support_sessions.size();
    for (const auto& [_, sup] : impl_->support_sessions) {
        impl_->append_audit_locked(
            SupportAuditEventKind::revoked,
            sup.session_id,
            sup.support_actor,
            sup.ticket_id,
            caller_zone,
            SessionAccess::read,
            now,
            "revoked_all_by:" + *admin);
    }
    impl_->support_sessions.clear();
    return count;
}

std::vector<SessionAuthority::SupportSessionInfo> SessionAuthority::list_support_sessions(Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    impl_->sweep_expired_support_locked(now);
    std::vector<SupportSessionInfo> out;
    out.reserve(impl_->support_sessions.size());
    for (const auto& [_, sup] : impl_->support_sessions) {
        out.push_back(SupportSessionInfo{
            sup.session_id,
            sup.issued_by,
            sup.support_actor,
            sup.ticket_id,
            sup.scopes,
            sup.issued_at,
            sup.expires_at,
            sup.request_count,
        });
    }
    return out;
}

std::vector<SessionAuthority::SupportAuditEntry> SessionAuthority::support_audit_log() const {
    std::lock_guard lock(impl_->mutex);
    return {impl_->support_audit.begin(), impl_->support_audit.end()};
}

// ---------------------------------------------------------------------------------------------
// OP04: vòng đời tài khoản và đổi credential. PBKDF2 luôn chạy NGOÀI lock; mỗi thao tác chụp
// credential_version dưới lock, băm ngoài lock rồi kiểm lại trước khi commit (409 nếu đã đổi).
// ---------------------------------------------------------------------------------------------

PasswordChangeResult SessionAuthority::change_password(
    std::string_view token, AccessZone caller_zone, std::string_view current_password,
    std::string_view new_password, Clock::time_point now, Clock::time_point deadline) {
    if (!token_shape(token)) { return {401, {}, "unauthenticated"}; }
    const auto key = token_digest(token);
    Impl::Account snapshot{};
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->support_sessions.contains(key)) {
            impl_->append_account_audit_locked(AccountAuditKind::operation_denied, "support_session", "", caller_zone,
                now, "password_change:support_session_forbidden");
            return {403, {}, "support_session_forbidden"};
        }
        const auto* session = impl_->local_session_locked(key, now);
        if (session == nullptr) { return {401, {}, "unauthenticated"}; }
        if (caller_zone != AccessZone::local_lan) {
            impl_->append_account_audit_locked(AccountAuditKind::operation_denied, session->user, session->user,
                caller_zone, now, "password_change:local_lan_required");
            return {403, {}, "local_lan_required"};
        }
        const auto* account = impl_->find_account_locked(session->user);
        if (account == nullptr || account->disabled) { return {401, {}, "unauthenticated"}; }
        if (!role_allows_access(account->role, SessionAccess::password_change)) {
            impl_->append_account_audit_locked(AccountAuditKind::operation_denied, account->user, account->user,
                caller_zone, now, "password_change:role_forbidden");
            return {403, {}, "role_forbidden"};
        }
        snapshot = *account;
    }
    if (now >= deadline) { return {504, {}, "request_deadline"}; }
    if (!valid_password_text(new_password)) { return {400, {}, "invalid_new_password"}; }
    if (new_password == current_password) { return {400, {}, "password_unchanged"}; }

    bool current_ok = false;
    if (current_password.size() >= 1 && current_password.size() <= 128) {
        Digest hash{};
        current_ok = pbkdf2(current_password, snapshot.salt, hash) &&
                     CRYPTO_memcmp(hash.data(), snapshot.hash.data(), hash.size()) == 0;
        OPENSSL_cleanse(hash.data(), hash.size());
    }
    if (!current_ok) {
        std::lock_guard lock(impl_->mutex);
        impl_->append_account_audit_locked(AccountAuditKind::credential_rejected, snapshot.user, snapshot.user,
            caller_zone, now, "wrong_current_password");
        return {401, {}, "credential_rejected"};
    }

    Impl::Salt new_salt{};
    for (int attempt = 0;; ++attempt) {
        if (RAND_bytes(new_salt.data(), static_cast<int>(new_salt.size())) != 1) { return {500, {}, "internal_error"}; }
        std::lock_guard lock(impl_->mutex);
        if (!impl_->salt_in_use_locked(new_salt)) { break; }
        if (attempt >= 8) { return {500, {}, "internal_error"}; }
    }
    Digest new_hash{};
    const bool hashed = pbkdf2(new_password, new_salt, new_hash);
    OPENSSL_cleanse(snapshot.hash.data(), snapshot.hash.size());
    if (!hashed) { OPENSSL_cleanse(new_hash.data(), new_hash.size()); return {500, {}, "internal_error"}; }
    if (Clock::now() >= deadline) { OPENSSL_cleanse(new_hash.data(), new_hash.size()); return {504, {}, "request_deadline"}; }

    std::lock_guard lock(impl_->mutex);
    const auto* session = impl_->local_session_locked(key, now);
    auto* account = impl_->find_account_locked(snapshot.user);
    if (session == nullptr || session->user != snapshot.user || account == nullptr || account->disabled ||
        account->credential_version != snapshot.credential_version || account->role != snapshot.role ||
        impl_->salt_in_use_locked(new_salt)) {
        OPENSSL_cleanse(new_hash.data(), new_hash.size());
        return {409, {}, "concurrent_update"};
    }
    account->salt = new_salt;
    account->hash = new_hash;
    ++account->credential_version;
    OPENSSL_cleanse(new_hash.data(), new_hash.size());
    impl_->revoke_user_sessions_locked(account->user);
    auto rotated = impl_->issue_session_locked(*account, now);
    impl_->append_account_audit_locked(AccountAuditKind::password_changed, account->user, account->user, caller_zone,
        now, "self_service");
    return {200, std::move(rotated), nullptr};
}

AccountMutationResult SessionAuthority::admin_reset_password(
    std::string_view admin_token, AccessZone caller_zone, std::string_view target_user,
    std::string_view new_password, Clock::time_point now, Clock::time_point deadline) {
    std::string admin;
    Impl::Account snapshot{};
    {
        std::lock_guard lock(impl_->mutex);
        auto who = impl_->require_admin_locked(admin_token, caller_zone, now, "password_reset");
        if (!who) { return {403, "local_admin_required"}; }
        admin = std::move(*who);
        const auto* target = identifier(target_user) ? impl_->find_account_locked(target_user) : nullptr;
        if (target == nullptr) { return {404, "unknown_account"}; }
        snapshot = *target;
    }
    if (now >= deadline) { return {504, "request_deadline"}; }
    if (!valid_password_text(new_password)) { return {400, "invalid_new_password"}; }

    Impl::Salt new_salt{};
    for (int attempt = 0;; ++attempt) {
        if (RAND_bytes(new_salt.data(), static_cast<int>(new_salt.size())) != 1) { return {500, "internal_error"}; }
        std::lock_guard lock(impl_->mutex);
        if (!impl_->salt_in_use_locked(new_salt)) { break; }
        if (attempt >= 8) { return {500, "internal_error"}; }
    }
    Digest new_hash{};
    const bool hashed = pbkdf2(new_password, new_salt, new_hash);
    OPENSSL_cleanse(snapshot.hash.data(), snapshot.hash.size());
    if (!hashed) { OPENSSL_cleanse(new_hash.data(), new_hash.size()); return {500, "internal_error"}; }
    if (Clock::now() >= deadline) { OPENSSL_cleanse(new_hash.data(), new_hash.size()); return {504, "request_deadline"}; }

    std::lock_guard lock(impl_->mutex);
    const auto still_admin = impl_->require_admin_locked(admin_token, caller_zone, now, "password_reset");
    auto* target = impl_->find_account_locked(snapshot.user);
    if (!still_admin || target == nullptr || target->credential_version != snapshot.credential_version ||
        impl_->salt_in_use_locked(new_salt)) {
        OPENSSL_cleanse(new_hash.data(), new_hash.size());
        return {409, "concurrent_update"};
    }
    target->salt = new_salt;
    target->hash = new_hash;
    ++target->credential_version;
    OPENSSL_cleanse(new_hash.data(), new_hash.size());
    impl_->revoke_user_sessions_locked(target->user);
    impl_->append_account_audit_locked(AccountAuditKind::password_reset, admin, target->user, caller_zone, now, "admin_reset");
    return {200, "ok"};
}

AccountMutationResult SessionAuthority::admin_set_account_disabled(
    std::string_view admin_token, AccessZone caller_zone, std::string_view target_user, bool disabled,
    Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    const auto admin = impl_->require_admin_locked(admin_token, caller_zone, now, "account_disable");
    if (!admin) { return {403, "local_admin_required"}; }
    auto* target = identifier(target_user) ? impl_->find_account_locked(target_user) : nullptr;
    if (target == nullptr) { return {404, "unknown_account"}; }
    if (target->disabled == disabled) { return {200, "unchanged"}; }
    if (disabled && target->role == "admin" && impl_->active_admin_count_locked() <= 1) {
        impl_->append_account_audit_locked(AccountAuditKind::operation_denied, *admin, target->user, caller_zone, now,
            "account_disable:last_active_admin_protected");
        return {409, "last_active_admin_protected"};
    }
    target->disabled = disabled;
    ++target->credential_version;
    if (disabled) { impl_->revoke_user_sessions_locked(target->user); }
    impl_->append_account_audit_locked(disabled ? AccountAuditKind::account_disabled : AccountAuditKind::account_enabled,
        *admin, target->user, caller_zone, now, disabled ? "disabled" : "enabled");
    return {200, "ok"};
}

AccountMutationResult SessionAuthority::admin_set_account_role(
    std::string_view admin_token, AccessZone caller_zone, std::string_view target_user, std::string_view new_role,
    Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    const auto admin = impl_->require_admin_locked(admin_token, caller_zone, now, "role_change");
    if (!admin) { return {403, "local_admin_required"}; }
    if (!known_role(new_role)) { return {400, "invalid_role"}; }
    auto* target = identifier(target_user) ? impl_->find_account_locked(target_user) : nullptr;
    if (target == nullptr) { return {404, "unknown_account"}; }
    if (target->role == new_role) { return {200, "unchanged"}; }
    if (target->role == "admin" && !target->disabled && impl_->active_admin_count_locked() <= 1) {
        impl_->append_account_audit_locked(AccountAuditKind::operation_denied, *admin, target->user, caller_zone, now,
            "role_change:last_active_admin_protected");
        return {409, "last_active_admin_protected"};
    }
    const std::string previous = target->role;
    target->role = std::string(new_role);
    ++target->credential_version;
    impl_->revoke_user_sessions_locked(target->user);  // buộc đăng nhập lại để nhận tập quyền mới
    impl_->append_account_audit_locked(AccountAuditKind::role_changed, *admin, target->user, caller_zone, now,
        previous + "->" + std::string(new_role));
    return {200, "ok"};
}

std::string SessionAuthority::export_accounts_v1_json() const {
    std::lock_guard lock(impl_->mutex);
    Json users = Json::array();
    for (const auto& a : impl_->accounts) {
        users.push_back({{"id", a.user}, {"role", a.role}, {"disabled", a.disabled},
            {"salt_hex", hex_encode(a.salt.data(), a.salt.size())},
            {"password_hash_hex", hex_encode(a.hash.data(), a.hash.size())}});
    }
    return Json{{"schema_version", 1}, {"users", std::move(users)}}.dump();
}

std::vector<AccountSummary> SessionAuthority::list_accounts(Clock::time_point now) {
    std::lock_guard lock(impl_->mutex);
    std::vector<AccountSummary> out;
    out.reserve(impl_->accounts.size());
    for (const auto& a : impl_->accounts) {
        const bool active = std::any_of(impl_->sessions.begin(), impl_->sessions.end(), [&](const auto& entry) {
            return entry.second.user == a.user && !impl_->expired(entry.second, now);
        });
        out.push_back(AccountSummary{a.user, a.role, a.disabled, active});
    }
    return out;
}

void SessionAuthority::configure_account_policy(AccountPolicy policy) {
    if (policy.max_audit_entries > 1024) { throw std::runtime_error("account_policy_invalid"); }
    std::lock_guard lock(impl_->mutex);
    impl_->account_policy = policy;
    while (impl_->account_audit.size() > policy.max_audit_entries) { impl_->account_audit.pop_front(); }
}

std::vector<AccountAuditEntry> SessionAuthority::account_audit_log() const {
    std::lock_guard lock(impl_->mutex);
    return {impl_->account_audit.begin(), impl_->account_audit.end()};
}

std::string format_accounts_json(const std::vector<AccountSummary>& accounts, const std::vector<AccountAuditEntry>& audit) {
    Json list = Json::array();
    for (const auto& a : accounts) {
        list.push_back({{"id", a.id}, {"role", a.role}, {"disabled", a.disabled}, {"has_active_session", a.has_active_session}});
    }
    Json events = Json::array();
    for (const auto& e : audit) {
        events.push_back({{"sequence", e.sequence}, {"kind", std::string(to_string(e.kind))}, {"actor", e.actor},
            {"target_user", e.target_user}, {"zone", std::string(to_string(e.zone))}, {"detail", e.detail}});
    }
    return Json{{"accounts", std::move(list)}, {"audit", std::move(events)}}.dump();
}

std::string format_support_sessions_json(
    const std::vector<SessionAuthority::SupportSessionInfo>& sessions,
    const std::vector<SessionAuthority::SupportAuditEntry>& audit,
    SessionAuthority::Clock::time_point now) {
    Json list = Json::array();
    for (const auto& s : sessions) {
        Json scopes = Json::array();
        for (const auto sc : s.scopes) {
            scopes.push_back(std::string(to_string(sc)));
        }
        const auto remaining_s = s.expires_at > now
            ? std::chrono::duration_cast<std::chrono::seconds>(s.expires_at - now).count()
            : std::int64_t{0};
        list.push_back({
            {"session_id", s.session_id},
            {"issued_by", s.issued_by},
            {"support_actor", s.support_actor},
            {"ticket_id", s.ticket_id},
            {"scopes", std::move(scopes)},
            {"remaining_ttl_s", remaining_s},
            {"request_count", s.request_count},
        });
    }
    Json events = Json::array();
    for (const auto& e : audit) {
        events.push_back({
            {"sequence", e.sequence},
            {"kind", std::string(to_string(e.kind))},
            {"session_id", e.session_id},
            {"actor", e.actor},
            {"ticket_id", e.ticket_id},
            {"zone", std::string(to_string(e.zone))},
            {"access", std::string(to_string(e.access))},
            {"detail", e.detail},
        });
    }
    const Json doc{
        {"active_support_sessions", std::move(list)},
        {"audit", std::move(events)},
    };
    return doc.dump();
}

}  // namespace sbk::edge::manager::web
