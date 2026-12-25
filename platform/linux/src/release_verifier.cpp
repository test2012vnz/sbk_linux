#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sbk_edge/platform/linux/release_verifier.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <set>
#include <signal.h>
#include <spawn.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
namespace {
using Error = ReleaseVerifyError;
using Window = update::UpdateWindow;
using Steady = std::chrono::steady_clock;
class Fd {
public:
    Fd() = default;
    explicit Fd(int value) : value_(value) {}
    ~Fd() { if (value_ >= 0) { (void)::close(value_); } }
    Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete;
    Fd(Fd&& x) noexcept : value_(std::exchange(x.value_, -1)) {}
    Fd& operator=(Fd&& x) noexcept {
        if (this != &x) { if (value_ >= 0) { (void)::close(value_); } value_ = std::exchange(x.value_, -1); } return *this;
    }
    int get() const { return value_; }
    int release() { return std::exchange(value_, -1); }
private: int value_{-1};
};
bool equal(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size && a.st_uid == b.st_uid &&
        a.st_mode == b.st_mode && a.st_nlink == b.st_nlink && a.st_mtim.tv_sec == b.st_mtim.tv_sec &&
        a.st_mtim.tv_nsec == b.st_mtim.tv_nsec && a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
bool valid_path(const std::filesystem::path& path) {
    const auto text = path.string();
    return path.is_absolute() && path == path.lexically_normal() && text.size() <= 1024 && text.find('\0') == text.npos && !path.filename().empty();
}
Fd directory(const std::filesystem::path& path) {
    Fd root(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    for (const auto& part : path.relative_path()) {
        Fd next(::openat(root.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct stat st{};
        if (next.get() < 0 || ::fstat(next.get(), &st) || (st.st_uid != 0 && st.st_uid != ::geteuid())) { return Fd{}; }
        if ((st.st_mode & 0022U) && !(st.st_mode & S_ISVTX)) { return Fd{}; }
        root = std::move(next);
    }
    return root;
}
Fd open_file(const std::filesystem::path& path) {
    if (!valid_path(path)) { return Fd{}; }
    auto parent = directory(path.parent_path());
    return parent.get() < 0 ? Fd{} : Fd(::openat(parent.get(), path.filename().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
}
bool nonzero(const update::Digest& digest) { return std::any_of(digest.begin(), digest.end(), [](auto b) { return b != 0; }); }
struct Input {
    std::filesystem::path path;
    Fd fd;
    struct stat stamp{};
    bool unchanged() const {
        auto current = open_file(path); struct stat now{}, pinned{};
        return current.get() >= 0 && !::fstat(current.get(), &now) && !::fstat(fd.get(), &pinned) &&
            equal(stamp, now) && equal(stamp, pinned);
    }
};
struct Budget {
    const Window& window;
    Steady::time_point end;
    bool live() const { return window.live() && Steady::now() < end; }
};
std::pair<Input, Error> pin_file(const VerifierFile& config, bool executable, const Budget& budget) {
    Input result; result.path = config.path; result.fd = open_file(config.path);
    if (!nonzero(config.sha256) || result.fd.get() < 0 || ::fstat(result.fd.get(), &result.stamp)) { return {Input{}, Error::invalid_policy}; }
    const auto& st = result.stamp;
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || (st.st_uid != 0 && st.st_uid != ::geteuid()) ||
        (st.st_mode & 07022U) || st.st_size <= 0 || st.st_size > (executable ? 32 * 1024 * 1024 : 64 * 1024) ||
        (executable ? !(st.st_mode & 0111U) : ((st.st_mode & 0077U) || st.st_uid != ::geteuid()))) { return {Input{}, Error::invalid_policy}; }
    std::unique_ptr<EVP_MD_CTX, decltype(&::EVP_MD_CTX_free)> hash(::EVP_MD_CTX_new(), &::EVP_MD_CTX_free);
    if (!hash || ::EVP_DigestInit_ex(hash.get(), ::EVP_sha256(), nullptr) != 1) { return {Input{}, Error::io}; }
    std::array<char, 65536> buffer{}; off_t offset = 0;
    while (offset < st.st_size) {
        if (!budget.live()) { return {Input{}, Error::window_closed}; }
        const auto size = static_cast<std::size_t>(std::min<off_t>(st.st_size - offset, static_cast<off_t>(buffer.size())));
        const auto count = ::pread(result.fd.get(), buffer.data(), size, offset);
        if (count <= 0 || static_cast<std::size_t>(count) > size || ::EVP_DigestUpdate(hash.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) { return {Input{}, Error::io}; }
        offset += count;
    }
    update::Digest digest{}; unsigned length{};
    if (::EVP_DigestFinal_ex(hash.get(), digest.data(), &length) != 1 || length != digest.size()) { return {Input{}, Error::io}; }
    if (digest != config.sha256 || !result.unchanged()) { return {Input{}, Error::invalid_policy}; }
    if (executable) {
        std::array<char, 4> magic{};
        if (::pread(result.fd.get(), magic.data(), magic.size(), 0) != 4 || magic != std::array<char, 4>{127, 'E', 'L', 'F'}) { return {Input{}, Error::invalid_policy}; }
    }
    return {std::move(result), budget.live() ? Error::none : Error::window_closed};
}
struct Child {
    pid_t pid{-1};
    ~Child() {
        if (pid <= 0) { return; }
        // Keep the leader unreaped until killpg: its PID cannot be reused here.
        (void)::kill(-pid, SIGKILL);
        int status{};
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
};
struct Run { Error error{Error::io}; std::string bytes; int exit_code{}; std::size_t output_bytes{}; };
Run run(const Input& program, const Input& target, int bundle, int keyring, int owner_lock, const char* mode,
        std::string_view library, const Budget& budget, std::size_t maximum, int destination = -1) {
    if (!budget.live()) { return {Error::window_closed, {}, 0}; }
    int output[2], errors[2];
    if (::pipe2(output, O_CLOEXEC)) { return {}; }
    Fd out_read(output[0]), out_write(output[1]);
    if (::pipe2(errors, O_CLOEXEC)) { return {}; }
    Fd err_read(errors[0]), err_write(errors[1]), null(::open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null.get() < 0 || ::fcntl(out_read.get(), F_SETFL, O_NONBLOCK) || ::fcntl(err_read.get(), F_SETFL, O_NONBLOCK)) { return {}; }
    auto high = [](int fd) { return Fd(::fcntl(fd, F_DUPFD_CLOEXEC, 16)); };
    auto exec = high(program.fd.get()), tool = high(target.fd.get()), data = high(bundle),
         key = high(keyring >= 0 ? keyring : null.get()), out = high(out_write.get()), err = high(err_write.get()), in = high(null.get()), lease = high(owner_lock);
    if (exec.get() < 0 || tool.get() < 0 || data.get() < 0 || key.get() < 0 || out.get() < 0 || err.get() < 0 || in.get() < 0 || lease.get() < 0) { return {}; }
    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions)) { return {}; }
    struct Actions { posix_spawn_file_actions_t* p; ~Actions() { ::posix_spawn_file_actions_destroy(p); } } cleanup{&actions};
    const std::array<std::pair<int, int>, 8> mappings{{{in.get(), 0}, {out.get(), 1}, {err.get(), 2},
        {data.get(), 3}, {key.get(), 4}, {tool.get(), 5}, {exec.get(), 6}, {lease.get(), 7}}};
    for (const auto& [from, to] : mappings) { if (::posix_spawn_file_actions_adddup2(&actions, from, to)) { return {}; } }
    if (::posix_spawn_file_actions_addclosefrom_np(&actions, 8) || ::posix_spawn_file_actions_addchdir_np(&actions, "/")) { return {}; }
    posix_spawnattr_t attributes;
    if (::posix_spawnattr_init(&attributes)) { return {}; }
    struct Attributes { posix_spawnattr_t* p; ~Attributes() { ::posix_spawnattr_destroy(p); } } attr_cleanup{&attributes};
    sigset_t mask, defaults; ::sigemptyset(&mask); ::sigemptyset(&defaults);
    for (int signal : {SIGINT, SIGTERM, SIGPIPE, SIGCHLD, SIGHUP, SIGIO}) { ::sigaddset(&defaults, signal); }
    if (::posix_spawnattr_setpgroup(&attributes, 0) || ::posix_spawnattr_setsigmask(&attributes, &mask) ||
        ::posix_spawnattr_setsigdefault(&attributes, &defaults) ||
        ::posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF)) { return {}; }
    std::string libraries = "LD_LIBRARY_PATH=" + std::string(library);
    std::array<char*, 5> environment{const_cast<char*>("PATH=/usr/bin:/bin"), const_cast<char*>("LC_ALL=C"),
        const_cast<char*>("LANG=C"), library.empty() ? nullptr : libraries.data(), nullptr};
    auto parent_pid = std::to_string(::getpid());
    std::array<char*, 4> args{const_cast<char*>("sbk-ota-reader"), const_cast<char*>(mode),
        parent_pid.data(), nullptr};
    Child child;
    if (::posix_spawn(&child.pid, "/proc/self/fd/6", &actions, &attributes, args.data(), environment.data())) { child.pid = -1; return {}; }
    out_write = Fd{}; err_write = Fd{}; out = Fd{}; err = Fd{};
    std::string result; std::size_t stderr_bytes = 0, output_bytes = 0;
    bool stdout_closed = false, stderr_closed = false;
    for (;;) {
        if (!budget.live()) { return {Error::window_closed, {}, 0}; }
        for (unsigned which = 0; which < 2; ++which) {
            bool& closed = which ? stderr_closed : stdout_closed;
            if (closed) { continue; }
            std::array<char, 8192> buffer{};
            const auto count = ::read(which ? err_read.get() : out_read.get(), buffer.data(), buffer.size());
            if (count == 0) { closed = true; }
            else if (count > 0) {
                const auto size = static_cast<std::size_t>(count);
                if (which) { if (size > 16384 - stderr_bytes) { return {Error::output_limit, {}, 0}; } stderr_bytes += size; }
                else {
                    if (size > maximum - output_bytes) { return {Error::output_limit, {}, 0}; }
                    if (destination < 0) {
                        result.append(buffer.data(), size);
                    } else {
                        std::size_t written{};
                        while (written < size) {
                            if (!budget.live()) { return {Error::window_closed, {}, 0}; }
                            const auto amount = ::write(destination, buffer.data() + written, size - written);
                            if (amount < 0 && errno == EINTR) { continue; }
                            if (amount <= 0) { return {}; }
                            written += static_cast<std::size_t>(amount);
                        }
                    }
                    output_bytes += size;
                }
            } else if (errno != EINTR && errno != EAGAIN) { return {}; }
        }
        siginfo_t status{};
        if (::waitid(P_PID, static_cast<id_t>(child.pid), &status, WEXITED | WNOHANG | WNOWAIT)) {
            if (errno == EINTR) { continue; }
            if (errno == ECHILD) { child.pid = -1; }
            return {};
        }
        if (status.si_pid == child.pid) {
            if (status.si_code != CLD_EXITED || status.si_status != 0) { return {Error::child_failed, {}, status.si_code == CLD_EXITED ? status.si_status : -1}; }
            // Also terminate descendants that might keep a pipe open after exit.
            (void)::kill(-child.pid, SIGKILL);
            if (stdout_closed && stderr_closed) { return {Error::none, std::move(result), 0, output_bytes}; }
        }
        std::array<pollfd, 2> poll{{{stdout_closed ? -1 : out_read.get(), POLLIN, 0}, {stderr_closed ? -1 : err_read.get(), POLLIN, 0}}};
        (void)::poll(poll.data(), poll.size(), 5);
    }
}
std::optional<std::int64_t> utc() {
    timespec now{};
    if (::clock_gettime(CLOCK_REALTIME, &now) || now.tv_sec < 0 || now.tv_sec > INT64_MAX / 1000 - 1000 || now.tv_nsec < 0 || now.tv_nsec >= 1000000000) { return {}; }
    return static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}
update::Digest digest(const std::string& text) {
    if (text.size() != 64) { throw std::runtime_error("protocol"); }
    auto nibble = [](char c) -> unsigned { if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); } throw std::runtime_error("protocol"); };
    update::Digest value{};
    for (std::size_t i = 0; i < value.size(); ++i) { value[i] = static_cast<std::uint8_t>(nibble(text[i * 2]) * 16 + nibble(text[i * 2 + 1])); }
    if (!nonzero(value)) { throw std::runtime_error("protocol"); } return value;
}
struct Signed {
    update::Digest product{}, manifest{};
    std::string compatible, version;
    std::int64_t begin{}, end{};
    std::optional<HorusSignedPayloads> horus;
};
Signed metadata(std::string_view text, bool retained) {
    using Json = nlohmann::json;
    std::set<std::string> keys;
    const auto json = Json::parse(text, [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > 2) { throw std::runtime_error("protocol"); }
        if (event == Json::parse_event_t::key && !keys.insert(value.get<std::string>()).second) { throw std::runtime_error("protocol"); }
        return true;
    });
    const bool horus = json.at("compatible") == "sbk.edge.horus-r1.ota-bench";
    std::set<std::string> expected{"protocol", "manifest_sha256", "rauc_manifest_sha256", "compatible", "version",
        "valid_from_utc_ms", "valid_until_utc_ms"};
    if (horus) {
        expected.insert({"target_bootname", "fit_sha256", "fit_bytes", "rootfs_sha256", "rootfs_bytes"});
    }
    if (!json.is_object() || keys != expected || (retained && !horus) || json.at("protocol") !=
        (retained ? "sbk.edge.horus-retained-reader.v1" :
                   (horus ? "sbk.edge.rauc-reader.v3" : "sbk.edge.rauc-reader.v2"))) { throw std::runtime_error("protocol"); }
    auto integer = [&](const char* key) {
        const auto& value = json.at(key);
        if (!value.is_number_integer() || (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX))) { throw std::runtime_error("protocol"); }
        return value.get<std::int64_t>();
    };
    Signed result{digest(json.at("manifest_sha256").get<std::string>()), digest(json.at("rauc_manifest_sha256").get<std::string>()),
        json.at("compatible").get<std::string>(), json.at("version").get<std::string>(), integer("valid_from_utc_ms"), integer("valid_until_utc_ms"), {}};
    if (result.compatible.empty() || result.compatible.size() > 64 || result.version.empty() || result.version.size() > 64 || result.begin >= result.end) { throw std::runtime_error("protocol"); }
    if (horus) {
        const auto& slot = json.at("target_bootname");
        const auto fit_bytes = integer("fit_bytes");
        const auto rootfs_bytes = integer("rootfs_bytes");
        if ((slot != "A" && slot != "B") || fit_bytes <= 0 || fit_bytes > 24LL * 1024 * 1024 ||
            rootfs_bytes <= 0 || rootfs_bytes > 32LL * 1024 * 1024) { throw std::runtime_error("protocol"); }
        result.horus = HorusSignedPayloads{slot == "A" ? EmmcBootSlot::a : EmmcBootSlot::b,
            {digest(json.at("fit_sha256").get<std::string>()), static_cast<std::uint64_t>(fit_bytes)},
            {digest(json.at("rootfs_sha256").get<std::string>()), static_cast<std::uint64_t>(rootfs_bytes)}};
    }
    return result;
}
constexpr std::uint64_t cms_limit = 64 * 1024;
std::optional<std::string> read_bytes(int fd, std::uint64_t offset, std::size_t size, const Window& window) {
    std::string result(size, '\0');
    for (std::size_t done = 0; done != size;) {
        if (!window.live()) { return {}; }
        const auto count = ::pread(fd, result.data() + done, size - done, static_cast<off_t>(offset + done));
        if (count < 0 && errno == EINTR) { continue; }
        if (count <= 0) { return {}; }
        done += static_cast<std::size_t>(count);
    }
    return result;
}
std::uint64_t big_endian(std::string_view bytes) {
    std::uint64_t value{};
    for (const auto byte : bytes) { value = (value << 8) | static_cast<unsigned char>(byte); }
    return value;
}
std::string retained_binding(const ArtifactIdentity& id) {
    const auto hex = [](const auto& value) {
        constexpr std::string_view alphabet = "0123456789abcdef";
        std::string encoded;
        encoded.reserve(2 * value.size());
        for (const auto byte : value) {
            encoded += alphabet[byte >> 4];
            encoded += alphabet[byte & 15U];
        }
        return encoded;
    };
    return "\nsbk.edge.horus-retained-evidence.v1 " + hex(id.job) + ' ' + hex(id.sha256) + ' ' + std::to_string(id.bytes) + '\n';
}
}
struct SignatureVerifiedRelease::Impl {
    std::shared_ptr<const StagedArtifact> artifact;
    std::optional<ArtifactIdentity> retained_bundle;
    std::shared_ptr<const update::ReleaseDocument> document;
    std::array<Input, 4> inputs;
    Signed signed_meta;
    std::string library, product_bytes;
    update::ClockPair issued;
    std::int64_t deadline{}, suspend{};
    std::stop_token original_stop;
};
HorusExtractedImages::~HorusExtractedImages() {
    (void)::close(fit_);
    (void)::close(rootfs_);
}
int HorusExtractedImages::fit_fd() const noexcept { return fit_; }
int HorusExtractedImages::rootfs_fd() const noexcept { return rootfs_; }
SignatureVerifiedRelease::SignatureVerifiedRelease(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
SignatureVerifiedRelease::~SignatureVerifiedRelease() = default;
const update::ReleaseDocument& SignatureVerifiedRelease::document() const noexcept { return *impl_->document; }
const update::Digest& SignatureVerifiedRelease::rauc_manifest_sha256() const noexcept { return impl_->signed_meta.manifest; }
const std::optional<HorusSignedPayloads>& SignatureVerifiedRelease::horus_payloads() const noexcept { return impl_->signed_meta.horus; }
const std::shared_ptr<const StagedArtifact>& SignatureVerifiedRelease::artifact() const noexcept { return impl_->artifact; }
const ArtifactIdentity& SignatureVerifiedRelease::bundle_identity() const noexcept {
    return impl_->retained_bundle ? *impl_->retained_bundle : impl_->artifact->identity();
}
bool SignatureVerifiedRelease::retained_horus_evidence() const noexcept { return impl_->retained_bundle.has_value(); }
std::optional<std::string> SignatureVerifiedRelease::make_horus_evidence(const Window& window) const {
    if (retained_horus_evidence() || !horus_payloads() || check(window) != Error::none) { return {}; }
    const auto size = bundle_identity().bytes;
    if (size <= 8) { return {}; }
    const auto fd = impl_->artifact->borrow_native_fd();
    const auto footer = read_bytes(fd, size - 8, 8, window);
    if (!footer) { return {}; }
    const auto cms_size = big_endian(*footer);
    if (!cms_size || cms_size > cms_limit || cms_size >= size - 8) { return {}; }
    auto cms = read_bytes(fd, size - 8 - cms_size, static_cast<std::size_t>(cms_size), window);
    if (!cms || check(window) != Error::none) { return {}; }
    std::string result = footer->substr(4);
    result += *cms;
    result += retained_binding(bundle_identity());
    result += impl_->product_bytes;
    if (result.size() > horus_retained_evidence_max_bytes) { return {}; }
    return result;
}
Error SignatureVerifiedRelease::check(const Window& window) const {
    if (!window.live() || !Window{window.clock, impl_->issued, impl_->deadline, impl_->suspend, impl_->original_stop}.live()) { return Error::window_closed; }
    const auto now = utc();
    if (!now || *now < impl_->signed_meta.begin || *now >= impl_->signed_meta.end) { return Error::certificate_time; }
    if (impl_->artifact->check(window) != StagingError::none) { return Error::staging_changed; }
    for (const auto& input : impl_->inputs) { if (!input.unchanged()) { return Error::input_changed; } }
    const auto final_now = utc();
    if (!final_now || *final_now < impl_->signed_meta.begin || *final_now >= impl_->signed_meta.end) { return Error::certificate_time; }
    return window.live() && Window{window.clock, impl_->issued, impl_->deadline, impl_->suspend, impl_->original_stop}.live() ? Error::none : Error::window_closed;
}
HorusExtractionResult SignatureVerifiedRelease::with_horus_image(HorusImage image, const Window& window,
        const std::function<void(int)>& consumer) const {
    const auto& payloads = horus_payloads();
    if (!payloads || !consumer || retained_horus_evidence() || (image != HorusImage::fit && image != HorusImage::rootfs)) {
        return {Error::invalid_policy, {}, 0};
    }
    if (const auto error = check(window); error != Error::none) { return {error, {}, 0}; }
    Budget budget{window, Steady::now() + std::chrono::seconds(30)};
    const auto extract = [&](const char* mode, SignedImageDigest expected, Fd& output) -> HorusExtractionResult {
        Fd writable(::memfd_create(mode, MFD_CLOEXEC | MFD_ALLOW_SEALING));
        if (writable.get() < 0) { return {Error::io, {}, 0}; }
        auto result = run(impl_->inputs[1], impl_->inputs[2], impl_->artifact->borrow_native_fd(), -1,
            impl_->artifact->borrow_owner_lock_fd(), mode, impl_->library, budget,
            static_cast<std::size_t>(expected.bytes), writable.get());
        if (result.error != Error::none) { return {result.error, {}, result.exit_code}; }
        if (result.output_bytes != expected.bytes) { return {Error::metadata_mismatch, {}, 0}; }
        if (::fcntl(writable.get(), F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL)) {
            return {Error::io, {}, 0};
        }
        std::unique_ptr<EVP_MD_CTX, decltype(&::EVP_MD_CTX_free)> hash(::EVP_MD_CTX_new(), &::EVP_MD_CTX_free);
        if (!hash || ::EVP_DigestInit_ex(hash.get(), ::EVP_sha256(), nullptr) != 1) { return {Error::io, {}, 0}; }
        std::array<char, 65536> buffer{};
        for (std::uint64_t offset = 0; offset < expected.bytes;) {
            if (!budget.live()) { return {Error::window_closed, {}, 0}; }
            const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(expected.bytes - offset, buffer.size()));
            const auto count = ::pread(writable.get(), buffer.data(), size, static_cast<off_t>(offset));
            if (count < 0 && errno == EINTR) { continue; }
            if (count <= 0 || ::EVP_DigestUpdate(hash.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) {
                return {Error::io, {}, 0};
            }
            offset += static_cast<std::uint64_t>(count);
        }
        update::Digest actual{};
        unsigned length{};
        if (::EVP_DigestFinal_ex(hash.get(), actual.data(), &length) != 1 || length != actual.size()) { return {Error::io, {}, 0}; }
        if (actual != expected.sha256) { return {Error::metadata_mismatch, {}, 0}; }
        const auto path = "/proc/self/fd/" + std::to_string(writable.get());
        output = Fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
        struct stat original{}, reopened{};
        if (output.get() < 0 || ::fstat(writable.get(), &original) || ::fstat(output.get(), &reopened) || !equal(original, reopened)) {
            return {Error::io, {}, 0};
        }
        return {};
    };
    Fd output;
    const bool fit = image == HorusImage::fit;
    if (auto result = extract(fit ? "horus-fit" : "horus-rootfs", fit ? payloads->fit : payloads->rootfs, output);
        result.error != Error::none) { return result; }
    if (const auto error = check(window); error != Error::none) { return {error, {}, 0}; }
    consumer(output.get());
    return {check(window), {}, 0};
}
HorusExtractionResult SignatureVerifiedRelease::extract_horus_images(const Window& window) const {
    Fd fit, rootfs;
    auto duplicate = [](int fd, Fd& result) { result = Fd(::fcntl(fd, F_DUPFD_CLOEXEC, 3)); };
    if (auto result = with_horus_image(HorusImage::fit, window, [&](int fd) { duplicate(fd, fit); });
        result.error != Error::none) { return result; }
    if (auto result = with_horus_image(HorusImage::rootfs, window, [&](int fd) { duplicate(fd, rootfs); });
        result.error != Error::none) { return result; }
    if (fit.get() < 0 || rootfs.get() < 0) { return {Error::io, {}, 0}; }
    if (const auto error = check(window); error != Error::none) { return {error, {}, 0}; }
    return {Error::none, std::unique_ptr<HorusExtractedImages>(new HorusExtractedImages(fit.release(), rootfs.release())), 0};
}
ReleaseVerifyResult LinuxReleaseVerifier::verify(std::shared_ptr<const StagedArtifact> artifact, const Window& window) const {
    return verify_impl(std::move(artifact), nullptr, window);
}
ReleaseVerifyResult LinuxReleaseVerifier::verify_horus_evidence(std::shared_ptr<const StagedArtifact> artifact,
        const ArtifactIdentity& expected, const Window& window) const {
    return verify_impl(std::move(artifact), &expected, window);
}
ReleaseVerifyResult LinuxReleaseVerifier::verify_impl(std::shared_ptr<const StagedArtifact> artifact,
        const ArtifactIdentity* retained, const Window& window) const {
    if (!artifact || policy_.maximum_wall_ms <= 0 || policy_.maximum_wall_ms > 30000) { return {Error::invalid_policy, {}, 0}; }
    if (!window.live()) { return {Error::window_closed, {}, 0}; }
    Budget budget{window, Steady::now() + std::chrono::milliseconds(policy_.maximum_wall_ms)};
    if (artifact->check(window) != StagingError::none) { return {Error::staging_changed, {}, 0}; }
    if (!policy_.library_directory.empty()) {
        if (!valid_path(policy_.library_directory) || policy_.library_directory.string().find(':') != std::string::npos) { return {Error::invalid_policy, {}, 0}; }
        auto library_root = directory(policy_.library_directory); struct stat permissions{};
        if (library_root.get() < 0 || ::fstat(library_root.get(), &permissions) || (permissions.st_mode & 0022U)) { return {Error::invalid_policy, {}, 0}; }
    }
    auto impl = std::make_unique<SignatureVerifiedRelease::Impl>();
    const std::array<VerifierFile, 4> policies{policy_.reader, policy_.sandbox, policy_.unsquashfs, policy_.keyring};
    for (std::size_t i = 0; i < policies.size(); ++i) {
        auto [input, error] = pin_file(policies[i], i != 3, budget);
        if (error != Error::none) { return {error, {}, 0}; } impl->inputs[i] = std::move(input);
    }
    impl->library = policy_.library_directory.string();
    std::string product_bytes;
    if (retained) {
        const auto& proof = artifact->identity();
        if (proof.job != retained->job || !nonzero(retained->sha256) || !retained->bytes || proof.bytes < 5 ||
            proof.bytes > horus_retained_evidence_max_bytes) { return {Error::metadata_mismatch, {}, 0}; }
        const auto data = read_bytes(artifact->borrow_native_fd(), 0, static_cast<std::size_t>(proof.bytes), window);
        if (!data) { return {Error::io, {}, 0}; }
        const auto cms_size = big_endian(std::string_view(*data).substr(0, 4));
        if (!cms_size || cms_size > cms_limit || cms_size >= data->size() - 4) { return {Error::reader_protocol, {}, 0}; }
        auto body = std::string_view(*data).substr(4 + static_cast<std::size_t>(cms_size));
        const auto binding = retained_binding(*retained);
        if (!body.starts_with(binding)) { return {Error::metadata_mismatch, {}, 0}; }
        body.remove_prefix(binding.size());
        if (body.empty() || body.size() > update::release_manifest_max_bytes) { return {Error::invalid_manifest, {}, 0}; }
        product_bytes = body;
        impl->retained_bundle = *retained;
    }
    auto signed_bytes = run(impl->inputs[1], impl->inputs[0], artifact->borrow_native_fd(), impl->inputs[3].fd.get(),
        artifact->borrow_owner_lock_fd(), retained ? "retained-signature" : "signature", impl->library, budget, 4096);
    if (signed_bytes.error != Error::none) { return {signed_bytes.error, {}, signed_bytes.exit_code}; }
    try { impl->signed_meta = metadata(signed_bytes.bytes, retained != nullptr); } catch (...) { return {Error::reader_protocol, {}, 0}; }
    const auto now = utc();
    if (!now || *now < impl->signed_meta.begin || *now >= impl->signed_meta.end) { return {Error::certificate_time, {}, 0}; }
    if (!retained) {
        auto product = run(impl->inputs[1], impl->inputs[2], artifact->borrow_native_fd(), -1, artifact->borrow_owner_lock_fd(),
            "manifest", impl->library, budget, update::release_manifest_max_bytes);
        if (product.error != Error::none) { return {product.error, {}, product.exit_code}; }
        product_bytes = std::move(product.bytes);
    }
    auto parsed = update::parse_release_manifest(product_bytes);
    if (!parsed.document) { return {Error::invalid_manifest, {}, 0}; }
    if (parsed.document->sha256() != impl->signed_meta.product) { return {Error::manifest_hash, {}, 0}; }
    const auto& release = parsed.document->manifest();
    const auto version = std::to_string(release.version.major) + "." + std::to_string(release.version.minor) + "." + std::to_string(release.version.patch);
    if (release.platform.compatible != impl->signed_meta.compatible || version != impl->signed_meta.version) { return {Error::metadata_mismatch, {}, 0}; }
    if (!budget.live()) { return {Error::window_closed, {}, 0}; }
    impl->artifact = std::move(artifact); impl->document = std::move(parsed.document);
    if (impl->signed_meta.horus && !retained) { impl->product_bytes = std::move(product_bytes); }
    const auto sampled = window.clock.now();
    if (!sampled || sampled->monotonic_ms > INT64_MAX - policy_.maximum_wall_ms) { return {Error::window_closed, {}, 0}; }
    impl->issued = window.issued; impl->deadline = std::min(window.deadline_ms, sampled->monotonic_ms + policy_.maximum_wall_ms);
    impl->suspend = window.suspend_ms;
    impl->original_stop = window.stop;
    auto view = std::shared_ptr<const SignatureVerifiedRelease>(new SignatureVerifiedRelease(std::move(impl)));
    if (auto error = view->check(window); error != Error::none) { return {error, {}, 0}; }
    return {Error::none, std::move(view), 0};
}
}
