#include <sbk_edge/history/telemetry_feed.hpp>

#include <bit>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace sbk::edge::history {
namespace {

constexpr std::uint32_t signature = 0x31484253;
constexpr std::size_t header_bytes = 50;
constexpr std::size_t point_bytes = 22;
constexpr auto frame_bytes = header_bytes + max_feed_points * point_bytes;
using Frame = std::array<std::uint8_t, frame_bytes>;

sockaddr_un address(std::string_view path) {
    sockaddr_un value{};
    if (path.empty() || path.front() != '/' || path.size() >= sizeof(value.sun_path) ||
        path.find('\0') != path.npos) {
        throw std::invalid_argument("history feed path");
    }
    value.sun_family = AF_UNIX;
    std::memcpy(value.sun_path, path.data(), path.size());
    return value;
}

template<class T>
void write(std::uint8_t*& bytes, T value) noexcept {
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        *bytes++ = static_cast<std::uint8_t>(static_cast<std::uint64_t>(value) >> (index * 8));
    }
}

template<class T>
T read(const std::uint8_t*& bytes) noexcept {
    std::uint64_t value{};
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        value |= static_cast<std::uint64_t>(*bytes++) << (index * 8);
    }
    return static_cast<T>(value);
}

bool decode(const Frame& frame, std::size_t bytes, FeedBatch& result) noexcept {
    if (bytes < header_bytes) { return false; }
    const auto* input = frame.data();
    if (read<std::uint32_t>(input) != signature) { return false; }
    auto& stamp = result.stamp;
    std::copy_n(input, stamp.binding.runtime_epoch.bytes.size(), stamp.binding.runtime_epoch.bytes.begin());
    input += stamp.binding.runtime_epoch.bytes.size();
    stamp.binding.device_id = read<std::uint32_t>(input);
    stamp.binding.identity_generation = read<std::uint64_t>(input);
    stamp.binding.config_revision = read<std::uint64_t>(input);
    stamp.sequence = read<std::uint64_t>(input);
    const auto count = read<std::uint16_t>(input);
    if (!stamp.binding.valid() || stamp.sequence == 0 || count == 0 || count > max_feed_points ||
        bytes != header_bytes + count * point_bytes) { return false; }
    for (auto& point : std::span{result.points}.first(count)) {
        point.key.id = static_cast<domain::PointId>(read<std::uint16_t>(input));
        point.key.instance = read<std::uint16_t>(input);
        const auto quality = read<std::uint8_t>(input);
        const auto present = read<std::uint8_t>(input);
        point.monotonic_ms = std::bit_cast<std::int64_t>(read<std::uint64_t>(input));
        const auto value = std::bit_cast<double>(read<std::uint64_t>(input));
        if (quality > 9 || quality == 8 || present > 1 || point.monotonic_ms <= 0 || !std::isfinite(value) ||
            (present == 1) != (quality == static_cast<std::uint8_t>(domain::PointQuality::good))) { return false; }
        point.quality = static_cast<domain::PointQuality>(quality);
        point.value = present == 1 ? std::optional{value} : std::nullopt;
    }
    result.count = count;
    return true;
}

}  // namespace

FeedPublisher::FeedPublisher(const std::filesystem::path& socket) : path_(socket.native()) {
    (void)address(path_);
    fd_ = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd_ < 0) { throw std::runtime_error("history feed socket"); }
}
FeedPublisher::~FeedPublisher() { ::close(fd_); }

bool FeedPublisher::offer(const domain::DeviceSnapshot& snapshot) const noexcept {
    if (snapshot.size() > max_feed_points || snapshot.size() == 0) { return false; }
    Frame frame{};
    auto* output = frame.data();
    write(output, signature);
    const auto& stamp = snapshot.stamp();
    const auto& binding = stamp.binding;
    output = std::copy(binding.runtime_epoch.bytes.begin(), binding.runtime_epoch.bytes.end(), output);
    write(output, binding.device_id);
    write(output, binding.identity_generation);
    write(output, binding.config_revision);
    write(output, stamp.sequence);
    write(output, static_cast<std::uint16_t>(snapshot.size()));
    for (const auto& point : snapshot.samples()) {
        write(output, static_cast<std::uint16_t>(point.key.id));
        write(output, point.key.instance);
        write(output, static_cast<std::uint8_t>(point.reading.quality));
        const bool present = point.reading.quality == domain::PointQuality::good && point.reading.value.has_value();
        write(output, static_cast<std::uint8_t>(present));
        const auto mono = std::chrono::duration_cast<std::chrono::milliseconds>(
            point.reading.sampled_at.value_or(snapshot.received_at()).time_since_epoch()).count();
        write(output, std::bit_cast<std::uint64_t>(mono));
        write(output, std::bit_cast<std::uint64_t>(present ? *point.reading.value : 0.0));
    }
    const auto dest = address(path_);
    const auto length = static_cast<std::size_t>(output - frame.data());
    return ::sendto(fd_, frame.data(), length, MSG_DONTWAIT | MSG_NOSIGNAL,
        reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)) == static_cast<ssize_t>(length);
}

FeedReceiver::FeedReceiver(const std::filesystem::path& socket, uid_t runtime_uid) : path_(socket), uid_(runtime_uid) {
    const auto target = address(path_.native());
    struct stat parent{};
    if (::lstat(path_.parent_path().c_str(), &parent) != 0 || !S_ISDIR(parent.st_mode) ||
        parent.st_uid != ::geteuid() || (parent.st_mode & 0022) != 0) {
        throw std::runtime_error("history feed directory");
    }
    auto lock_path = path_;
    lock_path += ".lock";
    lock_ = ::open(lock_path.c_str(), O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_RDWR, 0600);
    bool bound = false;
    try {
        struct stat metadata{};
        if (lock_ < 0 || ::fstat(lock_, &metadata) != 0 || !S_ISREG(metadata.st_mode) ||
            metadata.st_uid != ::geteuid() || (metadata.st_mode & 0777) != 0600 || ::flock(lock_, LOCK_EX | LOCK_NB) != 0) {
            throw std::runtime_error("history feed owner");
        }
        if (::lstat(path_.c_str(), &metadata) == 0 &&
            (!S_ISSOCK(metadata.st_mode) || metadata.st_uid != ::geteuid() || ::unlink(path_.c_str()) != 0)) {
            throw std::runtime_error("history feed stale socket");
        }
        fd_ = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        constexpr int pass_credentials = 1;
        if (fd_ < 0 || ::setsockopt(fd_, SOL_SOCKET, SO_PASSCRED, &pass_credentials, sizeof(pass_credentials)) != 0 ||
            ::bind(fd_, reinterpret_cast<const sockaddr*>(&target), sizeof(target)) != 0) {
            throw std::runtime_error("history feed bind");
        }
        bound = true;
        if (::chmod(path_.c_str(), 0660) != 0) { throw std::runtime_error("history feed permissions"); }
    } catch (...) {
        if (bound) { ::unlink(path_.c_str()); }
        if (fd_ >= 0) { ::close(fd_); }
        if (lock_ >= 0) { ::close(lock_); }
        throw;
    }
}
FeedReceiver::~FeedReceiver() {
    ::close(fd_);
    ::unlink(path_.c_str());
    ::close(lock_);
}

FeedReceiver::Result FeedReceiver::take(FeedBatch& batch) const noexcept {
    Frame frame{};
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
    iovec data{frame.data(), frame.size()};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    const auto length = ::recvmsg(fd_, &message, MSG_DONTWAIT);
    if (length < 0) { return errno == EAGAIN || errno == EINTR ? Result::empty : Result::rejected; }
    const auto* credentials = CMSG_FIRSTHDR(&message);
    if ((message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 || !credentials ||
        credentials->cmsg_level != SOL_SOCKET || credentials->cmsg_type != SCM_CREDENTIALS ||
        credentials->cmsg_len != CMSG_LEN(sizeof(ucred))) { return Result::rejected; }
    ucred peer{};
    std::memcpy(&peer, CMSG_DATA(credentials), sizeof(peer));
    return peer.uid == uid_ && decode(frame, static_cast<std::size_t>(length), batch) ? Result::sample : Result::rejected;
}

}  // namespace sbk::edge::history
