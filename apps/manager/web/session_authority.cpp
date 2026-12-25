#include <sbk_edge/manager/web/session_authority.hpp>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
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
}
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
    std::vector<Account> accounts;
    std::chrono::seconds ttl, idle;
    std::map<Digest, Session> sessions;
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
    const auto found = impl_->sessions.find(key);
    if (found == impl_->sessions.end()) { return {}; }
    if (impl_->expired(found->second, now)) { impl_->sessions.erase(found); return {}; }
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
        std::min(session.issued + impl_->ttl, session.last + impl_->idle), session.alarm_ack,
        backup ? session.backup_session : std::string{}};
}
void SessionAuthority::logout(std::string_view token) {
    if (!token_shape(token)) { return; }
    const auto key = token_digest(token);
    std::lock_guard lock(impl_->mutex);
    impl_->sessions.erase(key);
}
}  // namespace sbk::edge::manager::web
