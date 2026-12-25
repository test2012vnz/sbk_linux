#include "ota_upload.hpp"
#include <sbk_edge/update/ota_ingress.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <poll.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::manager::web {
namespace {
namespace ingress = update::ingress;
using Error = platform::linux::StagingError;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
#ifdef SBK_EDGE_HORUS_WEB
const char* horus_receipt(std::uint8_t code) {
    switch (code) {
    case 40: return "verifying";
    case 41: return "verified";
    case 42: return "installing";
    case 43: return "trial";
    case 44: return "verification_failed";
    case 45: return "install_failed";
    default: return nullptr;
    }
}
constexpr auto maximum_bytes = ota_web_limit;
constexpr auto relay_backpressure = 500ms;
#else
constexpr auto maximum_bytes = ingress::maximum_bytes;
constexpr auto relay_backpressure = 50ms;
#endif

drogon::HttpResponsePtr result(int status, std::string_view code) {
    auto reply = drogon::HttpResponse::newHttpResponse();
    reply->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
    reply->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    reply->setBody("{\"state\":\"" + std::string(code) + "\"}");
    reply->addHeader("Cache-Control", "no-store");
    reply->addHeader("X-Content-Type-Options", "nosniff");
    return reply;
}
int response_status(Error error) {
    switch (error) {
    case Error::none: return 201;
    case Error::busy: return 409;
    case Error::invalid_input:
    case Error::transfer_interrupted: return 400;
    case Error::limit: return 413;
    case Error::hash_mismatch: return 422;
    case Error::no_space: return 507;
    case Error::window_closed: return 408;
    default: return 503;
    }
}

class Relay final {
public:
    explicit Relay(std::shared_ptr<std::atomic_bool> busy)
        : Relay(Clock::now() + ingress::transfer_timeout) { busy_ = std::move(busy); }
    explicit Relay(Clock::time_point deadline) : deadline_(deadline) {}
    ~Relay() { close(); if (busy_) { *busy_ = false; } }
    bool connect(const OtaEndpoint& endpoint) {
        sockaddr_un address{};
#ifdef SBK_EDGE_HORUS_WEB
        if (endpoint.socket != horus_ota_socket || endpoint.uid != 0) { return false; }
        address.sun_family = AF_UNIX;
        std::memcpy(address.sun_path, horus_ota_socket.data(), horus_ota_socket.size());
        const auto size = std::optional<socklen_t>{offsetof(sockaddr_un, sun_path) + horus_ota_socket.size() + 1};
#else
        const auto size = ingress::socket_address(endpoint.socket, address);
#endif
        if (!size) { return false; }
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
#ifdef SBK_EDGE_HORUS_WEB
        // The compact receiver hashes and writes ext4 synchronously. A
        // bounded socket buffer absorbs its short writeback stalls.
        const int send_buffer = 256 * 1024;
        if (fd_ < 0 || ::setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) != 0) {
            return false;
        }
#endif
        return fd_ >= 0 && ::connect(fd_, reinterpret_cast<const sockaddr*>(&address), *size) == 0
            && ingress::peer_is(fd_, endpoint.uid);
    }
    bool write(std::string_view bytes) {
        // Bounded local backpressure. A slow or unresponsive updater must
        // not hold the Web event loop for the lifetime of an upload.
        const auto until = std::min(deadline_, Clock::now() + relay_backpressure);
        while (!bytes.empty() && Clock::now() < until) {
            const auto count = ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            if (count > 0) { bytes.remove_prefix(static_cast<std::size_t>(count)); continue; }
            if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { return false; }
            pollfd pending{fd_, POLLOUT, 0};
            if (::poll(&pending, 1, 5) < 0 && errno != EINTR) { return false; }
        }
        return bytes.empty();
    }
    void append(std::string_view bytes) {
        if (!failed_ && !write(bytes)) {
            failed_ = true;
            (void)::shutdown(fd_, SHUT_WR);
        }
    }
    void finish() {
        if (!failed_) { (void)write({&ingress::complete_marker, 1}); }
        (void)::shutdown(fd_, SHUT_WR);
    }
    std::optional<std::uint8_t> settle(Clock::time_point until, bool allow_receipt) {
        while (Clock::now() < until) {
            std::uint8_t value{};
            const auto bytes = ::recv(fd_, &value, sizeof(value), MSG_DONTWAIT);
            if (bytes == 1 && (value <= static_cast<std::uint8_t>(Error::transfer_interrupted) ||
                                (allow_receipt && ingress::receipt_name(value))
#ifdef SBK_EDGE_HORUS_WEB
                                || (allow_receipt && horus_receipt(value))
#endif
                                )) {
                return value;
            }
            if (bytes >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { return {}; }
            pollfd pending{fd_, POLLIN, 0};
            const auto budget = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now());
            if (budget <= 0ms || (::poll(&pending, 1, static_cast<int>(std::min(budget, 100ms).count())) < 0 && errno != EINTR)) {
                return {};
            }
        }
        return {};
    }
    std::optional<Error> settle() {
        const auto code = settle(std::min(deadline_ + ingress::idle_timeout, Clock::now() + ingress::idle_timeout), false);
        return code ? std::optional{static_cast<Error>(*code)} : std::nullopt;
    }
    bool close_send() { return ::shutdown(fd_, SHUT_WR) == 0; }
    void close() { if (fd_ >= 0) { (void)::close(std::exchange(fd_, -1)); } }
private:
    std::shared_ptr<std::atomic_bool> busy_;
    Clock::time_point deadline_;
    int fd_{-1};
    bool failed_{};
};
}

drogon::HttpResponsePtr ota_body_limit(const drogon::HttpRequestPtr& request) {
    constexpr std::size_t ordinary_body_limit = 4096;
    const auto& length = request->getHeader("content-length");
    std::uint64_t bytes{};
    if (!length.empty()) {
        const auto end = length.data() + length.size();
        const auto parsed = std::from_chars(length.data(), end, bytes);
        if (parsed.ec != std::errc{} || parsed.ptr != end) { return result(400, "bad_request"); }
    }
    if (!request->getHeader("transfer-encoding").empty() || !request->getHeader("content-encoding").empty()) {
        return result(400, "unsupported_body_encoding");
    }
    const auto limit = request->path() == ota_upload_path && request->method() == drogon::Post
        ? maximum_bytes : ordinary_body_limit;
    return bytes > limit ? result(413, "size_limit") : nullptr;
}

void upload_ota(const drogon::HttpRequestPtr& request, const drogon::RequestStreamPtr& stream,
        OtaResponse reply, const OtaEndpoint& endpoint, const std::shared_ptr<std::atomic_bool>& busy,
        const OtaSubmit& submit) {
    const auto reject = [&](int status, std::string_view message) {
        if (stream) { stream->setStreamReader(drogon::RequestStreamReader::newNullReader()); }
        reply(result(status, message));
    };
    const auto& job = request->getHeader("x-ota-job");
    const auto& hash = request->getHeader("x-ota-sha256");
    const auto& length = request->getHeader("content-length");
    const auto identity = ingress::identity(job, hash, length);
    if (!stream || !request->query().empty() || request->getHeader("content-type") != "application/octet-stream"
            || !identity) { reject(400, "bad_request"); return; }
    if (identity->bytes > maximum_bytes) { reject(413, "size_limit"); return; }
    if (busy->exchange(true)) { reject(409, "busy"); return; }
    std::shared_ptr<Relay> relay;
    try { relay = std::make_shared<Relay>(busy); }
    catch (...) { *busy = false; reject(503, "unavailable"); return; }
    if (!relay->connect(endpoint) || !relay->write(job + " " + hash + " " + length + "\n")) {
        reject(503, "updater_unavailable");
        return;
    }
    stream->setStreamReader(drogon::RequestStreamReader::newReader(
        [relay](const char* bytes, std::size_t size) { relay->append({bytes, size}); },
        [relay, submit, reply = std::move(reply)](std::exception_ptr failure) {
            if (failure) {
                relay->close();
                reply(result(400, "transfer_interrupted"));
                return;
            }
            relay->finish();
            if (!submit([relay, reply] {
                const auto settled = relay->settle();
                relay->close();
                reply(settled ? result(response_status(*settled), ingress::error_name(*settled))
                    : result(503, "commit_indeterminate"));
            })) {
                relay->close();
                reply(result(503, "commit_indeterminate"));
            }
        }));
}

drogon::HttpResponsePtr read_ota_status(const OtaEndpoint& endpoint, std::string_view job, Clock::time_point deadline,
        bool install) {
    if (!ingress::job_identity(job)) { return result(400, "bad_request"); }
    Relay relay(deadline);
    if (Clock::now() >= deadline || !relay.connect(endpoint) ||
            !relay.write(std::string(install ? "install " : ingress::status_prefix) + std::string(job) + "\n") || !relay.close_send()) {
        return result(503, "updater_unavailable");
    }
    const auto status = relay.settle(deadline, true);
    if (!status || Clock::now() >= deadline) { return result(503, "updater_unavailable"); }
    if (const auto receipt = ingress::receipt_name(*status)) { return result(200, receipt); }
#ifdef SBK_EDGE_HORUS_WEB
    if (const auto receipt = horus_receipt(*status)) { return result(install && *status == 42 ? 202 : 200, receipt); }
#endif
    const auto error = static_cast<Error>(*status);
    switch (error) {
    case Error::none:
    case Error::limit:
    case Error::no_space:
    case Error::hash_mismatch:
    case Error::transfer_interrupted: return result(200, ingress::error_name(error));
    case Error::missing: return result(404, "missing");
    case Error::busy: return result(409, "busy");
    default: return result(503, ingress::error_name(error));
    }
}
}
