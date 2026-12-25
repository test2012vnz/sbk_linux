#include <sbk_edge/platform/linux/port_observer.hpp>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <linux/magic.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux {
namespace {
class Fd final {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) { (void)::close(fd_); } }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }
    void adopt(int fd) { fd_ = fd; }
private:
    int fd_;
};

std::string identity(const struct stat& stat) {
    return std::to_string(stat.st_dev) + ":" + std::to_string(stat.st_ino);
}

}  // namespace

class ObservedNode::Descriptor final {
public:
    Fd fd{-1};
};

ObservedNode::ObservedNode() : descriptor_(std::make_shared<Descriptor>()) {}

bool ObservedNode::same_live_node(const ObservedNode& other) const {
    struct stat a{}, b{};
    return ::fstat(descriptor_->fd.get(), &a) == 0 && ::fstat(other.descriptor_->fd.get(), &b) == 0 &&
        a.st_nlink && b.st_nlink && a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_rdev == b.st_rdev;
}

class PortObserver::Impl final {
public:
    Impl(std::string_view netns, std::string_view devpts)
        : directory(::open("/dev/pts", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)),
          observer() {
        struct stat net{}, pts{};
        struct statfs filesystem{};
        if (!::geteuid() || directory.get() < 0 ||
            ::stat("/proc/self/ns/net", &net) != 0 || identity(net) != netns ||
            ::fstat(directory.get(), &pts) != 0 || identity(pts) != devpts ||
            ::fstatfs(directory.get(), &filesystem) != 0 || filesystem.f_type != DEVPTS_SUPER_MAGIC) {
            throw std::runtime_error("p3_lab_scope_invalid");
        }
    }
    const Fd directory;
    NetlinkLinkObserver observer;
};

PortObserver::PortObserver(std::string_view netns, std::string_view devpts)
    : impl_(std::make_unique<Impl>(netns, devpts)) {}
PortObserver::~PortObserver() = default;

bool PortObserver::valid_node_path(std::string_view path) {
    constexpr std::string_view prefix = "/dev/pts/";
    if (!path.starts_with(prefix)) { return false; }
    path.remove_prefix(prefix.size());
    return !path.empty() && path.size() <= 10 && std::ranges::all_of(path, [](char ch) { return ch >= '0' && ch <= '9'; });
}

NodeObservation PortObserver::node(std::string_view path) const {
    if (!valid_node_path(path)) { return {}; }
    const std::string name(path.substr(std::string_view("/dev/pts/").size()));
    const auto dir = impl_->directory.get();
    Fd node(::openat(dir, name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
    if (node.get() < 0) { return {{}, errno == ENOENT}; }
    struct stat opened{}, current{}, parent{};
    if (::fstat(node.get(), &opened) != 0 || !S_ISCHR(opened.st_mode) ||
        ::fstat(dir, &parent) != 0 || opened.st_dev != parent.st_dev || opened.st_uid != ::geteuid() ||
        ::faccessat(dir, name.c_str(), R_OK | W_OK, AT_EACCESS | AT_SYMLINK_NOFOLLOW) != 0 ||
        ::fstatat(dir, name.c_str(), &current, AT_SYMLINK_NOFOLLOW) != 0 ||
        current.st_dev != opened.st_dev || current.st_ino != opened.st_ino || current.st_rdev != opened.st_rdev) {
        return {};
    }
    ObservedNode pinned;
    pinned.descriptor_->fd.adopt(node.release());
    return {std::move(pinned), false};
}

LinkObservation PortObserver::links() {
    const SteadyClock clock;
    auto result = impl_->observer.read({clock, clock.now() + std::chrono::milliseconds(100)});
    std::erase_if(result.links, [](const auto& link) { return !link.veth; });
    return result;
}

}  // namespace sbk::edge::platform::linux
