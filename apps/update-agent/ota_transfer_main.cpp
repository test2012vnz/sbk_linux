#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/update/ota_ingress.hpp>
#include "lab_clock.hpp"

#include <curl/curl.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace {
namespace native = sbk::edge::platform::linux;
namespace updater = sbk::edge::update;
namespace ingress = updater::ingress;
using Error = native::StagingError;
using Producer = native::ArtifactStaging::StreamProducer;
using namespace std::chrono_literals;
constexpr std::size_t block_size = 65536;
constexpr native::StagingLimits staging_limits{ingress::maximum_bytes, 1024ULL * 1024 * 1024, 0};

// Same limits plus a free-space reserve sized from the filesystem that holds the
// staging root. An unreadable filesystem keeps the zero reserve; opening the
// staging root then fails on its own checks.
native::StagingLimits limits_for(const std::filesystem::path& root) {
    auto limits = staging_limits;
    struct statvfs space{};
    if (::statvfs(root.c_str(), &space) == 0 && space.f_frsize != 0) {
        limits.reserve_free_bytes = ingress::staging_reserve(
            static_cast<std::uint64_t>(space.f_blocks) * static_cast<std::uint64_t>(space.f_frsize));
    }
    return limits;
}

class Socket final {
public:
    explicit Socket(int fd) : fd_(fd) {}
    ~Socket() { if (fd_ >= 0) { (void)::close(fd_); } }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    int get() const noexcept { return fd_; }
private:
    int fd_;
};
class Clock final : public updater::UpdateClock {
public:
    std::optional<updater::ClockPair> now() const noexcept override {
        return updater::development::sample_lab_clock(::clock_gettime);
    }
};
const Clock clock_source;

std::optional<updater::UpdateWindow> window(std::chrono::milliseconds length, std::stop_token stop = {}) {
    const auto now = clock_source.now();
    if (!now) { return {}; }
    return updater::UpdateWindow{clock_source, *now, now->monotonic_ms + length.count(), 10, stop};
}

native::DurableFilesOpen open_history(const std::filesystem::path& root) {
    return native::open_durable_files(root.parent_path() / (root.filename().string() + ".transfer"));
}

bool reconcile(native::ArtifactStaging& store, sbk::edge::platform::DurableFiles& history,
        ingress::TransferRecord& record, const updater::UpdateWindow& operation) {
    if (record.outcome) { return true; }
    const auto committed = store.acquire(record.artifact, operation);
    if (committed.artifact) {
        record.outcome = Error::none;
    } else if (committed.error == Error::missing && store.recover(operation) == Error::none) {
        record.outcome = Error::transfer_interrupted;
    } else {
        return false;
    }
    return ingress::write_transfer(history, record, operation);
}

Error stage(const std::filesystem::path& root, const native::ArtifactIdentity& id,
        const updater::UpdateWindow& transfer, const Producer& produce, bool track) {
    auto opened = native::open_artifact_staging(root, limits_for(root));
    if (!opened.store) { return opened.error; }
    auto& store = *opened.store;
    native::DurableFilesOpen history;
    if (track) {
        history = open_history(root);
        if (!history.ok()) { return Error::io; }
        auto previous = ingress::read_transfer(*history.files);
        if (previous && !reconcile(store, *history.files, *previous, transfer)) { return Error::recovery_required; }
    }
    if (const auto recovered = store.recover(transfer); recovered != Error::none) { return recovered; }
    bool recorded = false;
    bool history_failed = false;
    const auto result = store.import_stream(id, transfer, [&](const auto& sink) {
        if (history.ok()) {
            recorded = ingress::write_transfer(*history.files, {id, std::nullopt}, transfer);
            history_failed = !recorded;
            if (!recorded) { return false; }
        }
        return produce(sink);
    }).error;
    if (result == Error::busy || result == Error::commit_indeterminate) { return result; }
    // A separate bounded operation can remove incoming and record the outcome
    // under the same owner lock after the transfer window is spent.
    const auto cleanup = window(5s);
    if (result != Error::none && (!cleanup || store.recover(*cleanup) != Error::none)) { return Error::recovery_required; }
    if (history_failed) { return Error::io; }
    if (recorded && (!cleanup || !ingress::write_transfer(*history.files, {id, result}, *cleanup))) {
        return result == Error::none ? Error::commit_indeterminate : Error::recovery_required;
    }
    return result;
}

Error status(const std::filesystem::path& root, const updater::Identity& job, std::stop_token stop = {},
        std::optional<native::ArtifactIdentity>* staged = nullptr) {
    const auto check = window(ingress::idle_timeout, stop);
    if (!check) { return Error::window_closed; }
    auto staging = native::open_artifact_staging(root, limits_for(root));
    if (!staging.store) { return staging.error; }
    auto history = open_history(root);
    if (!history.ok()) { return Error::io; }
    auto record = ingress::read_transfer(*history.files);
    if (!record || record->artifact.job != job) { return Error::missing; }
    if (!reconcile(*staging.store, *history.files, *record, *check)) { return Error::recovery_required; }
    if (*record->outcome != Error::none) { return *record->outcome; }
    const auto ready = staging.store->ready_status(record->artifact, *check);
    // Root can have a durable result after a previously staged payload was retired.
    if (staged && (ready == Error::none || ready == Error::missing)) { *staged = record->artifact; }
    return ready;
}

Error require_ready(const std::filesystem::path& root, const native::ArtifactIdentity& id) {
    native::ProcessSignalBridge signals;
    const auto check = window(30s, signals.cancellation());
    if (!check) { return Error::window_closed; }
    auto staging = native::open_artifact_staging(root, limits_for(root), {}, native::StagingAccess::inspect);
    if (!staging.store) { return staging.error; }
    auto history = open_history(root);
    if (!history.ok()) { return Error::io; }
    const auto record = ingress::read_transfer(*history.files);
    if (!record || record->artifact != id) { return Error::missing; }
    if (!record->outcome) { return Error::recovery_required; }
    if (*record->outcome != Error::none) { return *record->outcome; }
    return staging.store->acquire(id, *check).error;
}

// Operator path for a staged artifact that will not be used (wrong package,
// rejected by the signature or compatibility stage). Without it the single
// `ready` slot answers `busy` to every later upload. Same trust as the other
// commands: the caller already owns the private staging root. The staging owner
// lock refuses it while another process holds the artifact.
Error discard(const std::filesystem::path& root, const updater::Identity& job) {
    native::ProcessSignalBridge signals;
    const auto operation = window(30s, signals.cancellation());
    if (!operation) { return Error::window_closed; }
    auto staging = native::open_artifact_staging(root, limits_for(root));
    if (!staging.store) { return staging.error; }
    auto history = open_history(root);
    if (!history.ok()) { return Error::io; }
    auto record = ingress::read_transfer(*history.files);
    if (!record || record->artifact.job != job) { return Error::missing; }
    if (!reconcile(*staging.store, *history.files, *record, *operation)) { return Error::recovery_required; }
    // A failed or interrupted transfer left nothing staged to discard.
    if (*record->outcome != Error::none) { return Error::none; }
    const auto result = staging.store->discard(record->artifact, *operation);
    if (result != Error::none && result != Error::missing) { return result; }
    // The record must stop claiming a staged artifact, or status would report success.
    record->outcome = Error::missing;
    return ingress::write_transfer(*history.files, *record, *operation) ? Error::none : Error::commit_indeterminate;
}

std::uint8_t report(Error result) {
    // No URL, credential, headers, paths or received body in diagnostics.
    std::clog << ingress::error_name(result) << '\n';
    return static_cast<std::uint8_t>(result);
}

class SocketReader final {
public:
    SocketReader(int fd, const updater::UpdateWindow& transfer) : fd_(fd), transfer_(transfer) {}
    std::optional<std::size_t> read(std::span<char> destination) {
        const auto start = std::chrono::steady_clock::now();
        while (transfer_.live() && std::chrono::steady_clock::now() - start < ingress::idle_timeout) {
            const auto bytes = ::recv(fd_, destination.data(), destination.size(), MSG_DONTWAIT);
            if (bytes >= 0) { return static_cast<std::size_t>(bytes); }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { return {}; }
            pollfd socket{fd_, POLLIN, 0};
            if (::poll(&socket, 1, 100) < 0 && errno != EINTR) { return {}; }
        }
        return {};
    }
    std::optional<std::string> header() {
        std::string text;
        for (std::size_t i = 0; i < ingress::maximum_header; ++i) {
            char byte{};
            if (read({&byte, 1}) != 1) { return {}; }
            if (byte == '\n') { return text; }
            text += byte;
        }
        return {};
    }
    bool body(std::uint64_t length, const native::ArtifactStaging::ByteSink& sink) {
        std::array<char, block_size> buffer{};
        while (length != 0) {
            const auto bytes = read({buffer.data(), static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), length))});
            if (!bytes || !*bytes || !sink({buffer.data(), *bytes})) { return false; }
            length -= *bytes;
        }
        char marker{};
        if (read({&marker, 1}) != 1 || marker != ingress::complete_marker) { return false; }
        return read({&marker, 1}) == 0;
    }
private:
    int fd_;
    const updater::UpdateWindow& transfer_;
};

std::uint8_t read_status(const std::filesystem::path& root, const std::filesystem::path& receipts,
        const updater::Identity& job, std::stop_token stop) {
    std::optional<native::ArtifactIdentity> staged;
    const auto result = status(root, job, stop, &staged);
    if (staged && !receipts.empty()) {
        try {
            auto store = native::open_existing_durable_files(receipts);
            if (!store.ok()) { return report(Error::recovery_required); }
            if (const auto phase = ingress::read_root_result(*store.files, *staged)) {
                const auto code = static_cast<std::uint8_t>(*phase);
                std::clog << ingress::receipt_name(code) << '\n';
                return code;
            }
        } catch (const std::exception&) { return report(Error::recovery_required); }
    }
    return report(result);
}

std::uint8_t receive(int peer, const std::filesystem::path& root, const std::filesystem::path& receipts,
        std::stop_token stop, bool track) {
    const auto transfer = window(ingress::transfer_timeout, stop);
    if (!transfer) { return report(Error::window_closed); }
    SocketReader reader(peer, *transfer);
    const auto header = reader.header();
    if (!header) { return report(Error::invalid_input); }
    if (header->starts_with(ingress::status_prefix)) {
        const auto job = ingress::job_identity(std::string_view(*header).substr(ingress::status_prefix.size()));
        char extra{};
        if (!job || reader.read({&extra, 1}).value_or(1) != 0) { return report(Error::invalid_input); }
        return track ? read_status(root, receipts, *job, stop) : report(Error::missing);
    }
    const auto id = ingress::identity(*header);
    if (!id) { return report(Error::invalid_input); }
    return report(stage(root, *id, *transfer, [&](const auto& sink) { return reader.body(id->bytes, sink); }, track));
}

int listen(const std::filesystem::path& root, std::string_view name, std::string_view uid, bool track,
        const std::filesystem::path& receipts = {}) {
    uid_t allowed{};
    const auto parsed = std::from_chars(uid.data(), uid.data() + uid.size(), allowed);
    sockaddr_un address{};
    const auto size = ingress::socket_address(name, address);
    if (parsed.ec != std::errc{} || parsed.ptr != uid.data() + uid.size() || !size ||
            (!receipts.empty() && (!track || ::geteuid() != 0 || !receipts.is_absolute() || receipts == root ||
                 receipts == root.parent_path() / (root.filename().string() + ".transfer")))) { return 2; }
    native::ProcessSignalBridge signals;
    Socket listener(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (listener.get() < 0 || ::bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), *size)
            || ::listen(listener.get(), 1)) { return 3; }
    std::cout << "listening\n" << std::flush;
    while (!signals.cancellation().stop_requested()) {
        pollfd pending{listener.get(), POLLIN, 0};
        const auto ready = ::poll(&pending, 1, 100);
        if (ready < 0 && errno != EINTR) { return 3; }
        if (ready <= 0) { continue; }
        Socket peer(::accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
        if (peer.get() < 0 || !ingress::peer_is(peer.get(), allowed)) { continue; }
        std::uint8_t result{};
        try { result = receive(peer.get(), root, receipts, signals.cancellation(), track); }
        catch (const std::exception&) { result = report(Error::io); }
        (void)::send(peer.get(), &result, sizeof(result), MSG_NOSIGNAL);
    }
    return 0;
}

bool download(const std::string& url, const char* ca, const updater::UpdateWindow& transfer,
        const native::ArtifactStaging::ByteSink& sink) {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl || curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str()) != CURLE_OK) { return false; }
    struct Context {
        const native::ArtifactStaging::ByteSink& sink;
        const updater::UpdateWindow& transfer;
    } ctx{sink, transfer};
    const auto write = +[](char* data, std::size_t size, std::size_t count, void* user) -> std::size_t {
        auto& context = *static_cast<Context*>(user);
        if (size != 1) { return 0; } // libcurl's write callback supplies one-byte units.
        try { return context.sink({data, count}) ? count : 0; } catch (...) { return 0; }
    };
    const auto progress = +[](void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        return static_cast<Context*>(user)->transfer.live() ? 0 : 1;
    };
    const auto set = [&](CURLoption option, auto value) { return curl_easy_setopt(curl.get(), option, value) == CURLE_OK; };
    if (!set(CURLOPT_PROTOCOLS_STR, "https") || !set(CURLOPT_DISALLOW_USERNAME_IN_URL, 1L)
            || !set(CURLOPT_PROXY, "") || !set(CURLOPT_FOLLOWLOCATION, 0L) || !set(CURLOPT_FAILONERROR, 1L)
            || !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L)
            || !set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2))
            || !set(CURLOPT_NOSIGNAL, 1L) || !set(CURLOPT_CONNECTTIMEOUT, 5L)
            || !set(CURLOPT_LOW_SPEED_LIMIT, 1L) || !set(CURLOPT_LOW_SPEED_TIME, static_cast<long>(ingress::idle_timeout.count()))
            || !set(CURLOPT_TIMEOUT, static_cast<long>((transfer.deadline_ms - transfer.issued.monotonic_ms) / 1000 + 1))
            || !set(CURLOPT_WRITEFUNCTION, write) || !set(CURLOPT_WRITEDATA, &ctx)
            || !set(CURLOPT_NOPROGRESS, 0L) || !set(CURLOPT_XFERINFOFUNCTION, progress) || !set(CURLOPT_XFERINFODATA, &ctx)
            || (ca && !set(CURLOPT_CAINFO, ca))) { return false; }
    long status{};
    return curl_easy_perform(curl.get()) == CURLE_OK &&
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) == CURLE_OK && status == 200;
}

int fetch(const std::filesystem::path& root, const native::ArtifactIdentity& id, const char* ca, bool track) {
    // Read the signed URL from stdin rather than exposing it in argv/logs.
    std::array<char, 4097> input{};
    if (!std::cin.getline(input.data(), static_cast<std::streamsize>(input.size())) || std::cin.eof()) { return 2; }
    const std::string url(input.data(), static_cast<std::size_t>(std::cin.gcount() - 1));
    if (!url.starts_with("https://") || url.find_first_of("\r\t ") != url.npos || url.find('\0') != url.npos) { return 2; }
    native::ProcessSignalBridge signals;
    const auto transfer = window(ingress::transfer_budget(id.bytes), signals.cancellation());
    if (!transfer || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) { return 3; }
    const auto result = stage(root, id, *transfer, [&](const auto& sink) { return download(url, ca, *transfer, sink); }, track);
    curl_global_cleanup();
    (void)report(result);
    return result == Error::none ? 0 : 1;
}
}

int main(int argc, char** argv) {
    try {
        const bool track = argc > 1 && std::string_view(argv[1]) == "--track";
        if (track) { --argc; ++argv; }
        if (argc == 5 && std::string_view(argv[1]) == "listen") { return listen(argv[2], argv[3], argv[4], track); }
        if (track && argc == 6 && std::string_view(argv[1]) == "listen" && *argv[5]) {
            return listen(argv[2], argv[3], argv[4], true, argv[5]);
        }
        if (track && argc == 4 && std::string_view(argv[1]) == "status") {
            const auto job = ingress::job_identity(argv[3]);
            if (job) {
                const auto outcome = status(argv[2], *job);
                (void)report(outcome);
                return outcome == Error::none ? 0 : 1;
            }
        }
        if ((argc == 6 || argc == 7) && std::string_view(argv[1]) == "fetch") {
            const auto id = ingress::identity(argv[3], argv[4], argv[5]);
            if (id) { return fetch(argv[2], *id, argc == 7 ? argv[6] : nullptr, track); }
        }
        if (track && argc == 4 && std::string_view(argv[1]) == "discard") {
            const auto job = ingress::job_identity(argv[3]);
            if (job) {
                const auto outcome = discard(argv[2], *job);
                (void)report(outcome);
                return outcome == Error::none ? 0 : 1;
            }
        }
        if (track && argc == 6 && std::string_view(argv[1]) == "require-ready") {
            const auto id = ingress::identity(argv[3], argv[4], argv[5]);
            if (id) { return require_ready(argv[2], *id) == Error::none ? 0 : 1; }
        }
    } catch (...) { std::clog << "storage_io\n"; return 3; }
    return 2;
}
