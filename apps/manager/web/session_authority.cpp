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
bool token_shape(std::string_view token) {
    return token.size() == 64 && std::all_of(token.begin(), token.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
}  // namespace

class SessionAuthority::Impl {
public:
    struct Account { std::string user, role; std::array<unsigned char, 16> salt; Digest hash; bool disabled{}; };
    struct Session {
        std::string user;
        bool read{}, ota_upload{}, alarm_ack{};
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
            if (!identifier(account.user) || (account.role != "viewer" && account.role != "operator" && account.role != "admin" && account.role != "restricted") ||
                std::any_of(accounts.begin(), accounts.end(), [&](const auto& a) { return a.user == account.user || a.salt == account.salt; })) {
                throw std::runtime_error("web_auth_invalid");
            }
            accounts.push_back(std::move(account));
        }
    }

    bool expired(const Session& s, Clock::time_point now) const {
        return now < s.issued || now < s.last || now - s.issued >= ttl || now - s.last >= idle;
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
        if (!found->second.ota_upload) {  // admin role flag
            return std::nullopt;
        }
        return found->second.user;
    }

    Grant grant_local_locked(const Digest& key, Clock::time_point now, bool consume_rate, SessionAccess access) {
        const auto found = sessions.find(key);
        if (found == sessions.end()) { return {}; }
        if (expired(found->second, now)) { sessions.erase(found); return {}; }
        auto& session = found->second;
        if (!session.read || ((access == SessionAccess::ota_upload || access == SessionAccess::wan_write) && !session.ota_upload) ||
            (access == SessionAccess::alarm_ack && !session.alarm_ack) ||
            (access == SessionAccess::config_backup && session.backup_session.empty())) { return {ReadPermission::forbidden}; }
        if (consume_rate) {
            if (now < session.rate) { return {}; }
            session.credits = std::min(2.0, session.credits + std::chrono::duration<double>(now - session.rate).count() * 2);
            session.rate = now;
            if (session.credits < 1) { return {ReadPermission::rate_limited}; }
            session.credits -= 1;
            if (access != SessionAccess::alarm_ack) { session.last = now; }
        }
        const auto backup = access == SessionAccess::config_backup;
        return {ReadPermission::allowed, (access == SessionAccess::alarm_ack || access == SessionAccess::wan_write || backup) ? session.user : std::string{},
            std::min(session.issued + ttl, session.last + idle), session.alarm_ack,
            backup ? session.backup_session : std::string{}, false};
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
    const auto found = std::find_if(impl_->accounts.begin(), impl_->accounts.end(), [&](const auto& a) { return a.user == user; });
    const auto& account = found == impl_->accounts.end() ? impl_->accounts.front() : *found;
    Digest hash{};
    const auto computed = PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), account.salt.data(),
        static_cast<int>(account.salt.size()), 600000, EVP_sha256(), static_cast<int>(hash.size()), hash.data());
    const bool correct = computed == 1 && CRYPTO_memcmp(hash.data(), account.hash.data(), hash.size()) == 0;
    OPENSSL_cleanse(hash.data(), hash.size());
    if (computed != 1) { return {500, {}, "internal_error"}; }
    if (!correct || found == impl_->accounts.end() || account.disabled) { return {}; }
    auto token = new_token();
    auto backup_session = account.role == "admin" ? new_token().substr(0, 32) : std::string{};
    const auto key = token_digest(token);
    const auto now = Clock::now();
    if (now >= deadline) { return {504, {}, "request_deadline"}; }
    std::lock_guard lock(impl_->mutex);
    std::erase_if(impl_->sessions, [&](const auto& entry) { return entry.second.user == account.user || impl_->expired(entry.second, now); });
    if (impl_->sessions.size() >= 16) { return {429, {}, "rate_limited"}; }
    impl_->sessions.emplace(key, Impl::Session{account.user, account.role != "restricted", account.role == "admin",
        account.role == "admin" || account.role == "operator", now, now, 2, now, std::move(backup_session)});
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
