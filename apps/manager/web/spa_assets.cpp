#include <sbk_edge/manager/web/spa_assets.hpp>

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::manager::web {
namespace {

constexpr std::size_t max_path_bytes = 256;
constexpr std::size_t max_depth = 4;
constexpr std::string_view error_csp = "default-src 'none'";

constexpr std::array<std::string_view, 15> spa_routes{"/", "/login", "/status", "/ports", "/devices", "/control",
    "/history", "/reports", "/network", "/alarms", "/settings", "/system", "/support", "/commissioning", "/ota"};

struct Mime {
    std::string_view extension;
    std::string_view type;
};
constexpr std::array<Mime, 9> mime_types{{{"html", "text/html; charset=utf-8"}, {"js", "text/javascript; charset=utf-8"},
    {"mjs", "text/javascript; charset=utf-8"}, {"css", "text/css; charset=utf-8"}, {"woff2", "font/woff2"},
    {"svg", "image/svg+xml"}, {"png", "image/png"}, {"ico", "image/x-icon"}, {"json", "application/json"}}};

class Fd final {
public:
    explicit Fd(int fd = -1) noexcept : fd_(fd) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { reset(); fd_ = other.fd_; other.fd_ = -1; }
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int release() noexcept { const int fd = fd_; fd_ = -1; return fd; }
    void reset() noexcept {
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }
private:
    int fd_;
};

SpaAssetResponse failure(int status, std::string_view reason) {
    SpaAssetResponse out;
    out.status = status;
    out.csp = std::string(error_csp);
    out.body = "{\"error\":\"" + std::string(reason) + "\"}";
    return out;
}

bool valid_name_char(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

bool valid_raw_path(std::string_view path) noexcept {
    if (path.empty() || path.size() > max_path_bytes || path.front() != '/' || path.find("..") != std::string_view::npos) {
        return false;
    }
    for (const char c : path) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f || u >= 0x80 || c == '\\' || c == '%') { return false; }
    }
    return true;
}

enum class ReadResult { ok, missing, too_large };

ReadResult read_regular(int dir_fd, const char* name, std::size_t max_bytes, std::string& out) {
    Fd file(::openat(dir_fd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file.valid()) { return ReadResult::missing; }
    struct stat st{};
    if (::fstat(file.get(), &st) != 0 || !S_ISREG(st.st_mode)) { return ReadResult::missing; }
    if (st.st_size < 0 || static_cast<unsigned long long>(st.st_size) > max_bytes) { return ReadResult::too_large; }
    const auto size = static_cast<std::size_t>(st.st_size);
    out.assign(size, '\0');
    std::size_t done = 0;
    while (done < size) {
        const auto n = ::read(file.get(), out.data() + done, size - done);
        if (n < 0 && errno == EINTR) { continue; }
        if (n <= 0) { out.clear(); return ReadResult::missing; }
        done += static_cast<std::size_t>(n);
    }
    return ReadResult::ok;
}

}  // namespace

SpaAssetServer::SpaAssetServer(const std::filesystem::path& dist_root, std::size_t max_bytes) : max_bytes_(max_bytes) {
    Fd root(::open(dist_root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!root.valid()) { throw std::runtime_error("spa_root_invalid"); }
    Fd index(::openat(root.get(), "index.html", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    struct stat st{};
    if (!index.valid() || ::fstat(index.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
        throw std::runtime_error("spa_root_invalid");
    }
    root_fd_ = root.release();
}

SpaAssetServer::~SpaAssetServer() {
    if (root_fd_ >= 0) { ::close(root_fd_); }
}

bool SpaAssetServer::is_spa_route(std::string_view path) const noexcept {
    for (const auto route : spa_routes) {
        if (path == route) { return true; }
    }
    return false;
}

SpaAssetResponse SpaAssetServer::serve(std::string_view method, std::string_view raw_path) const {
    if (method != "GET") { return failure(405, "method_not_allowed"); }
    auto path = raw_path.substr(0, raw_path.find('?'));
    if (!valid_raw_path(path)) { return failure(400, "invalid_path"); }
    if (path == "/api" || path.starts_with("/api/")) { return failure(404, "not_found"); }

    SpaAssetResponse out;
    if (is_spa_route(path)) {
        std::string body;
        const auto result = read_regular(root_fd_, "index.html", max_bytes_, body);
        if (result == ReadResult::too_large) { return failure(413, "asset_too_large"); }
        if (result != ReadResult::ok) { return failure(404, "not_found"); }
        out.status = 200;
        out.content_type = "text/html; charset=utf-8";
        out.cache_control = "no-store";
        out.csp = std::string(spa_csp_header);
        out.body = std::move(body);
        return out;
    }

    std::array<std::string, max_depth> segments;
    std::size_t count = 0;
    for (std::size_t pos = 1; pos <= path.size();) {
        const auto end = path.find('/', pos);
        const auto segment = path.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
        if (segment.empty() || segment.front() == '.' || count == max_depth) { return failure(404, "not_found"); }
        for (const char c : segment) {
            if (!valid_name_char(c)) { return failure(404, "not_found"); }
        }
        segments[count++] = std::string(segment);
        if (end == std::string_view::npos) { break; }
        pos = end + 1;
    }
    if (count == 0) { return failure(404, "not_found"); }

    const auto& leaf = segments[count - 1];
    const auto dot = leaf.rfind('.');
    if (dot == std::string::npos || dot + 1 == leaf.size()) { return failure(404, "not_found"); }
    const std::string_view extension(leaf.data() + dot + 1, leaf.size() - dot - 1);
    std::string_view type;
    for (const auto& mime : mime_types) {
        if (mime.extension == extension) { type = mime.type; break; }
    }
    if (type.empty()) { return failure(404, "not_found"); }

    Fd current(::dup(root_fd_));
    if (!current.valid()) { return failure(404, "not_found"); }
    for (std::size_t i = 0; i + 1 < count; ++i) {
        Fd next(::openat(current.get(), segments[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!next.valid()) { return failure(404, "not_found"); }
        current = std::move(next);
    }
    std::string body;
    const auto result = read_regular(current.get(), leaf.c_str(), max_bytes_, body);
    if (result == ReadResult::too_large) { return failure(413, "asset_too_large"); }
    if (result != ReadResult::ok) { return failure(404, "not_found"); }

    out.status = 200;
    out.content_type = std::string(type);
    out.cache_control = segments[0] == "assets" && count > 1 ? "public, max-age=31536000, immutable" : "no-cache";
    out.csp = extension == "html" ? std::string(spa_csp_header) : "default-src 'none'; sandbox";
    out.body = std::move(body);
    return out;
}

}  // namespace sbk::edge::manager::web
