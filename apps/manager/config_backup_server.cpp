#include <sbk_edge/manager/config_backup_server.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace sbk::edge::manager {
namespace {
using namespace std::chrono_literals;
using namespace backup_ipc;
using Json = nlohmann::json;
constexpr std::size_t session_limit = 16;
constexpr std::size_t preview_limit = 4;
constexpr auto preview_lifetime = 2min;
constexpr auto io_budget = 2s;

class Fd final {
public:
    explicit Fd(int fd) : fd_(fd) { if (fd < 0) { throw std::runtime_error("op03_socket_fd"); } }
    ~Fd() { ::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const noexcept { return fd_; }
private:
    int fd_;
};

class WebLease final : public AdmissionLease {
public:
    explicit WebLease(Clock::time_point expires) : expires_(expires) {}
    bool valid() const noexcept override { return Clock::now() < expires_.load(); }
    void renew(Clock::time_point expires) { expires_.store(expires); }
    void revoke() { expires_.store(Clock::time_point::min()); }
private:
    std::atomic<Clock::time_point> expires_;
};

OwnerId hex_id(std::span<const unsigned char, 16> bytes) {
    constexpr std::string_view hex = "0123456789abcdef";
    OwnerId id;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        id[i * 2] = hex[bytes[i] >> 4];
        id[i * 2 + 1] = hex[bytes[i] & 15];
    }
    return id;
}

OwnerId random_id() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) { throw std::runtime_error("op03_identity"); }
    return hex_id(bytes);
}

std::string audit_actor(const std::string& account) {
    const auto input = "sbk.op03.web:" + account;
    std::array<unsigned char, 32> bytes{};
    unsigned length{};
    if (EVP_Digest(input.data(), input.size(), bytes.data(), &length, EVP_sha256(), nullptr) != 1 || length != bytes.size()) {
        throw std::runtime_error("op03_actor");
    }
    return std::string(id_text(hex_id(std::span{bytes}.first<16>())));
}

bool valid_account(std::string_view account) {
    return !account.empty() && account.size() <= 64 && std::ranges::all_of(account, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}

Reply json(int status, Json data) { return {status, data.dump()}; }
Reply status_reply(int status, std::string_view outcome) { return json(status, {{"status", outcome}}); }

std::pair<int, std::string_view> describe(BackupStatus status) {
    switch (status) {
    case BackupStatus::ready: return {200, "ready"};
    case BackupStatus::denied: return {403, "forbidden"};
    case BackupStatus::unavailable: return {503, "unavailable"};
    case BackupStatus::capacity: return {413, "size_limit"};
    case BackupStatus::wrong_board: return {422, "wrong_board"};
    case BackupStatus::wrong_store: return {422, "wrong_store"};
    case BackupStatus::integrity_error: return {422, "integrity_error"};
    case BackupStatus::unsupported: return {422, "unsupported_schema"};
    case BackupStatus::network_changed: return {409, "network_changed"};
    case BackupStatus::storage_missing: return {409, "storage_missing"};
    case BackupStatus::conflict: return {409, "conflict"};
    default: return {400, "invalid"};
    }
}

Reply operation_reply(OwnerOutcome outcome) {
    switch (outcome) {
    case OwnerOutcome::accepted: return status_reply(200, "pending");
    case OwnerOutcome::saved: return status_reply(200, "saved");
    case OwnerOutcome::no_change: return status_reply(200, "no_change");
    case OwnerOutcome::not_committed: return status_reply(200, "not_committed");
    case OwnerOutcome::operation_unknown: return status_reply(200, "operation_unknown");
    case OwnerOutcome::indeterminate: return status_reply(503, "indeterminate");
    case OwnerOutcome::conflict: return status_reply(409, "conflict");
    case OwnerOutcome::cancelled: return status_reply(409, "cancelled");
    case OwnerOutcome::denied: return status_reply(403, "forbidden");
    case OwnerOutcome::capacity: return status_reply(503, "capacity");
    case OwnerOutcome::busy: return status_reply(503, "busy");
    default: return status_reply(503, "unavailable");
    }
}

std::string checked_path(const Endpoint& endpoint) {
    const std::filesystem::path path(endpoint.socket);
    struct stat parent{};
    if (!valid_endpoint(endpoint) || path.lexically_normal() != path || path.filename().empty() ||
        ::lstat(path.parent_path().c_str(), &parent) || !S_ISDIR(parent.st_mode) ||
        parent.st_uid != ::geteuid() || (parent.st_mode & 0022) != 0) { throw std::runtime_error("op03_socket_path"); }
    return endpoint.socket;
}

void listen_at(int fd, int lock, const std::string& path) {
    struct stat entry{};
    if (::fstat(lock, &entry) || !S_ISREG(entry.st_mode) || entry.st_uid != ::geteuid() || entry.st_nlink != 1 ||
        (entry.st_mode & 0077) != 0 || ::flock(lock, LOCK_EX | LOCK_NB)) { throw std::runtime_error("op03_socket_lock"); }
    if (::lstat(path.c_str(), &entry) == 0 && (!S_ISSOCK(entry.st_mode) || entry.st_uid != ::geteuid() || ::unlink(path.c_str()))) {
        throw std::runtime_error("op03_stale_socket");
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address))) { throw std::runtime_error("op03_socket_bind"); }
    if (::chmod(path.c_str(), 0660) || ::listen(fd, 4)) {
        (void)::unlink(path.c_str());
        throw std::runtime_error("op03_socket_listen");
    }
}
}  // namespace

class ConfigBackupWebAuthority::Impl {
public:
    explicit Impl(std::shared_ptr<const OwnerAuthority> fallback) : fallback(std::move(fallback)) {}

    bool admit(const AuthContext& auth, const Request& request) {
        std::lock_guard hold(mutex);
        std::erase_if(sessions, [](const auto& entry) { return !entry.second.lease->valid(); });
        if (auto next = sessions.find(auth.session); next != sessions.end()) {
            if (next->second.account != request.account) { return false; }
            next->second.lease->renew(request.expires);
            return true;
        }
        if (sessions.size() >= session_limit) { return false; }
        sessions.emplace(auth.session, Entry{request.account, audit_actor(request.account), std::make_shared<WebLease>(request.expires)});
        return true;
    }

    void revoke(const AuthContext& auth, const std::string& account) {
        std::lock_guard hold(mutex);
        const auto entry = sessions.find(auth.session);
        if (entry != sessions.end() && entry->second.account == account) {
            entry->second.lease->revoke();
        }
    }

    struct Entry { std::string account, actor; std::shared_ptr<WebLease> lease; };
    const std::shared_ptr<const OwnerAuthority> fallback;
    mutable std::mutex mutex;
    std::map<OwnerId, Entry> sessions;
};

ConfigBackupWebAuthority::ConfigBackupWebAuthority(std::shared_ptr<const OwnerAuthority> fallback)
    : impl_(std::make_unique<Impl>(std::move(fallback))) {}
ConfigBackupWebAuthority::~ConfigBackupWebAuthority() = default;

std::optional<Authorization> ConfigBackupWebAuthority::authorize(const AuthContext& auth, const AuthorizationScope& scope) const {
    {
        std::lock_guard hold(impl_->mutex);
        const auto entry = impl_->sessions.find(auth.session);
        if (entry != impl_->sessions.end()) {
            if (!entry->second.lease->valid() || (scope.action != OwnerAction::read_view &&
                !(scope.action == OwnerAction::save && scope.restore_site_storage) &&
                scope.action != OwnerAction::query_operation)) { return {}; }
            return Authorization{entry->second.actor, storage::ChangeSource::web, entry->second.lease};
        }
    }
    return impl_->fallback ? impl_->fallback->authorize(auth, scope) : std::nullopt;
}

class ConfigBackupServer::Impl {
public:
    Impl(Endpoint endpoint, ConfigOwner& owner, std::shared_ptr<ConfigBackupWebAuthority> authority,
        std::shared_ptr<const domain::HardwareProfile> hardware, OwnerId board)
        : path_(checked_path(endpoint)), peer_(endpoint.peer), owner_(owner), authority_(std::move(authority)),
          adapter_(owner, authority_, std::move(hardware), board),
          lock_(::open((path_ + ".lock").c_str(), O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_RDWR, 0600)),
          listener_(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) {
        if (!valid_owner_id(board)) { throw std::runtime_error("op03_board_identity"); }
        listen_at(listener_.get(), lock_.get(), path_);
        try { worker_ = std::jthread([this](std::stop_token stop) { run(stop); }); }
        catch (...) { (void)::unlink(path_.c_str()); throw; }
    }
    ~Impl() {
        worker_.request_stop();
        worker_.join();
        (void)::unlink(path_.c_str());
    }

private:
    struct Ticket {
        AuthContext auth;
        std::string account;
        OwnerId operation;
        Clock::time_point expires;
        std::shared_ptr<const ConfigRestoreTicket> preview;
        OperationHandle result;
    };

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            pollfd event{listener_.get(), POLLIN, 0};
            if (::poll(&event, 1, 100) <= 0) { continue; }
            try {
                Fd client(::accept4(listener_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
                if (!peer_is(client.get(), peer_)) { continue; }
                const auto deadline = Clock::now() + io_budget;
                const auto request = receive_request(client.get(), deadline);
                if (request) { (void)send_reply(client.get(), dispatch(*request), deadline); }
            } catch (const std::exception&) { /* Close only this client. */ }
        }
    }

    Reply dispatch(const Request& request) {
        const auto session = parse_owner_id(request.session);
        if (!session || !valid_account(request.account) || Clock::now() >= request.expires) { return status_reply(403, "forbidden"); }
        const auto id = parse_owner_id(request.id);
        if (((request.action == Action::restore || request.action == Action::status) ? !id : !request.id.empty()) ||
            (request.action == Action::preview ? request.body.empty() : !request.body.empty())) { return status_reply(400, "invalid"); }
        const AuthContext auth{*session};
        if (request.action == Action::revoke) {
            authority_->impl_->revoke(auth, request.account);
            std::erase_if(tickets_, [&](const auto& pair) { return pair.second.auth.session == *session && !pair.second.result; });
            return status_reply(200, "revoked");
        }
        if (!authority_->impl_->admit(auth, request)) { return status_reply(429, "busy"); }
        const auto now = Clock::now();
        std::erase_if(tickets_, [&](const auto& pair) {
            return pair.second.expires <= now && (!pair.second.result || pair.second.result.result());
        });
        switch (request.action) {
        case Action::export_backup: {
            auto backup = adapter_.export_confirmed(auth);
            const auto [code, label] = describe(backup.status);
            return backup.status == BackupStatus::ready ? Reply{code, std::move(backup.bytes)} : status_reply(code, label);
        }
        case Action::preview: return preview(auth, request, now);
        case Action::restore: return restore(auth, *id);
        case Action::status: return query(auth, request, *id, now);
        default: return status_reply(400, "invalid");
        }
    }

    Reply preview(const AuthContext& auth, const Request& request, Clock::time_point now) {
        std::erase_if(tickets_, [&](const auto& pair) { return pair.second.auth.session == auth.session && !pair.second.result; });
        if (tickets_.size() >= preview_limit) { return status_reply(429, "busy"); }
        const auto operation = random_id();
        const auto trace = random_id();
        auto preview = adapter_.preview(auth, request.body, operation, trace);
        const auto [code, label] = describe(preview.status);
        Json body{{"status", label}, {"site_changed", preview.site_changed}, {"storage_changed", preview.storage_changed},
            {"network_changed", preview.network_changed}};
        if (preview.expected) { body["revision"] = std::to_string(preview.expected->revision); }
        if (preview.ticket) {
            const auto id = random_id();
            const auto expires = std::min(request.expires, now + preview_lifetime);
            tickets_.emplace(id, Ticket{auth, request.account, operation, expires, std::move(preview.ticket), {}});
            body["preview_id"] = id_text(id);
            body["operation_id"] = id_text(operation);
        }
        return json(code, std::move(body));
    }

    Reply restore(const AuthContext& auth, const OwnerId& id) {
        const auto entry = tickets_.find(id);
        if (entry == tickets_.end()) { return status_reply(409, "preview_expired"); }
        auto& ticket = entry->second;
        if (ticket.auth.session != auth.session) { return status_reply(403, "forbidden"); }
        if (Clock::now() >= ticket.expires) { return status_reply(409, "preview_expired"); }
        if (!ticket.result) {
            auto queued = adapter_.restore(auth, *ticket.preview, ticket.expires);
            if (!queued.handle) { return operation_reply(queued.outcome); }
            ticket.result = std::move(queued.handle);
            ticket.preview.reset();
        }
        return json(202, {{"status", "accepted"}, {"operation_id", id_text(ticket.operation)}});
    }

    Reply query(const AuthContext& auth, const Request& request, const OwnerId& id, Clock::time_point now) {
        const auto entry = std::ranges::find_if(tickets_, [&](const auto& pair) { return pair.second.operation == id; });
        if (entry != tickets_.end()) {
            if (entry->second.account != request.account) { return status_reply(403, "forbidden"); }
            if (!entry->second.result) { return status_reply(200, "awaiting_confirmation"); }
            const auto* result = entry->second.result.result();
            return operation_reply(result ? result->outcome : OwnerOutcome::accepted);
        }
        OwnerRequest query;
        query.action = OwnerAction::query_operation;
        query.auth = auth;
        query.operation_id = id;
        query.trace_id = random_id();
        query.deadline = std::min(now + 400ms, request.expires);
        const auto queued = owner_.submit(query);
        if (!queued.handle) { return operation_reply(queued.outcome); }
        if (!queued.handle.wait_until(query.deadline)) { return status_reply(503, "unavailable"); }
        return operation_reply(queued.handle.result()->outcome);
    }

    const std::string path_;
    const uid_t peer_;
    ConfigOwner& owner_;
    const std::shared_ptr<ConfigBackupWebAuthority> authority_;
    ConfigBackupRestore adapter_;
    Fd lock_, listener_;
    std::map<OwnerId, Ticket> tickets_;
    std::jthread worker_;
};

ConfigBackupServer::ConfigBackupServer(Endpoint endpoint, ConfigOwner& owner, std::shared_ptr<ConfigBackupWebAuthority> authority,
    std::shared_ptr<const domain::HardwareProfile> hardware, OwnerId board)
    : impl_(std::make_unique<Impl>(std::move(endpoint), owner, std::move(authority), std::move(hardware), board)) {}
ConfigBackupServer::~ConfigBackupServer() = default;

}  // namespace sbk::edge::manager
