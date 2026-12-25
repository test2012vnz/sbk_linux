#include <sbk_edge/platform/linux/netlink_link_observer.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <linux/if.h>
#include <linux/if_arp.h>
#include <linux/if_link.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <span>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
using namespace std::chrono_literals;
constexpr auto dump_timeout = 100ms;
constexpr std::size_t max_messages = 4096, max_links = 512;

class Fd final {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) { (void)::close(fd_); } }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
private:
    int fd_;
};

template<class Visit>
bool attributes(std::span<const std::byte> bytes, Visit visit) {
    while (!bytes.empty()) {
        rtattr attr{};
        if (bytes.size() < sizeof(attr)) { return false; }
        std::memcpy(&attr, bytes.data(), sizeof(attr));
        const auto length = static_cast<std::size_t>(attr.rta_len);
        if (length < sizeof(attr) || RTA_ALIGN(length) > bytes.size()) { return false; }
        visit(attr.rta_type & NLA_TYPE_MASK, bytes.subspan(sizeof(attr), length - sizeof(attr)));
        bytes = bytes.subspan(RTA_ALIGN(length));
    }
    return true;
}

std::string_view string_attribute(std::span<const std::byte> value) {
    if (value.empty() || value.back() != std::byte{}) { return {}; }
    return {reinterpret_cast<const char*>(value.data()), value.size() - 1};
}

std::string mac_address(std::span<const std::byte> value) {
    constexpr char hex[] = "0123456789abcdef";
    if (value.size() != 6) { return {}; }
    std::string mac;
    for (const auto byte : value) {
        if (!mac.empty()) { mac.push_back(':'); }
        const auto octet = std::to_integer<unsigned>(byte);
        mac.push_back(hex[octet >> 4U]);
        mac.push_back(hex[octet & 15U]);
    }
    return mac;
}

bool collect_link(std::span<const std::byte> payload, unsigned type, bool reply, LinkObservation& result) {
    ifinfomsg info{};
    if (payload.size() < NLMSG_ALIGN(sizeof(info))) { return false; }
    std::memcpy(&info, payload.data(), sizeof(info));
    if (type == RTM_DELLINK) {
        if (result.deleted.size() == max_links) { return false; }
        result.deleted.push_back(info.ifi_index);
        return true;
    }
    if (!reply || info.ifi_type != ARPHRD_ETHER) { return true; }
    ObservedLink link{info.ifi_index, {}, {}, (info.ifi_flags & IFF_UP) != 0};
    bool veth = false, nested_valid = true;
    const auto valid = attributes(payload.subspan(NLMSG_ALIGN(sizeof(info))), [&](int field, auto value) {
        switch (field) {
        case IFLA_IFNAME: link.name = string_attribute(value); break;
        case IFLA_ADDRESS: link.mac = mac_address(value); break;
        case IFLA_CARRIER:
            if (value.size() == 1 && std::to_integer<int>(value.front()) <= 1) {
                link.carrier = std::to_integer<int>(value.front());
            }
            break;
        case IFLA_LINKINFO:
            nested_valid = attributes(value, [&](int nested, auto data) {
                if (nested == IFLA_INFO_KIND) { veth = string_attribute(data) == "veth"; }
            });
            break;
        default: break;
        }
    });
    if (!valid || !nested_valid) { return false; }
    link.veth = veth;
    if (!link.mac.empty()) {
        if (link.name.empty() || link.mac.empty() || link.index <= 0 || result.links.size() == max_links) { return false; }
        result.links.push_back(std::move(link));
    }
    return true;
}
}  // namespace

class NetlinkLinkObserver::Impl final {
public:
    Impl() : socket(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE)) {
        sockaddr_nl address{};
        address.nl_family = AF_NETLINK;
        address.nl_groups = RTMGRP_LINK;
        struct stat metadata{};
        if (socket.get() < 0 || ::stat("/proc/thread-self/ns/net", &metadata) != 0 ||
            ::bind(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            throw std::runtime_error("netlink_observer_unavailable");
        }
        scope = {metadata.st_dev, metadata.st_ino};
    }
    const Fd socket;
    std::pair<std::uint64_t, std::uint64_t> scope;
    unsigned sequence{};
    bool lost{};
};

NetlinkLinkObserver::NetlinkLinkObserver() : impl_(std::make_unique<Impl>()) {}
NetlinkLinkObserver::~NetlinkLinkObserver() = default;

std::pair<std::uint64_t, std::uint64_t> NetlinkLinkObserver::network_namespace() const noexcept {
    return impl_->scope;
}

LinkObservation NetlinkLinkObserver::read(const ResourceOperation& operation, int index) {
    if (impl_->lost || operation.interruption() || index < 0) { return {}; }
    const bool dump = index == 0;
    struct { nlmsghdr header; ifinfomsg info; } request{};
    request.header.nlmsg_len = sizeof(request);
    request.header.nlmsg_type = RTM_GETLINK;
    request.header.nlmsg_flags = dump ? NLM_F_REQUEST | NLM_F_DUMP : NLM_F_REQUEST;
    request.header.nlmsg_seq = ++impl_->sequence;
    request.info.ifi_family = AF_UNSPEC;
    request.info.ifi_index = index;
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    const auto socket = impl_->socket.get();
    const auto failed = [&] { impl_->lost = true; return LinkObservation{}; };
    if (::sendto(socket, &request, sizeof(request), 0, reinterpret_cast<const sockaddr*>(&kernel), sizeof(kernel)) !=
        static_cast<ssize_t>(sizeof(request))) { return failed(); }
    LinkObservation result;
    std::array<std::byte, 65536> buffer{};
    const auto deadline = std::min(operation.deadline, operation.clock.now() + dump_timeout);
    std::size_t messages = 0;
    bool done = false;
    while (!operation.cancellation.stop_requested() && operation.clock.now() < deadline) {
        sockaddr_nl sender{};
        iovec iov{buffer.data(), buffer.size()};
        msghdr packet{};
        packet.msg_name = &sender;
        packet.msg_namelen = sizeof(sender);
        packet.msg_iov = &iov;
        packet.msg_iovlen = 1;
        const auto received = ::recvmsg(socket, &packet, MSG_DONTWAIT);
        if (received < 0 && errno == EINTR) { continue; }
        if (received < 0 && errno == EAGAIN) {
            if (done) { result.valid = true; return result; }
            pollfd descriptor{socket, POLLIN, 0};
            const auto time_left = std::chrono::ceil<std::chrono::milliseconds>(deadline - operation.clock.now());
            if (time_left > 0ms) { (void)::poll(&descriptor, 1, static_cast<int>(std::min(time_left, 10ms).count())); }
            continue;
        }
        if (received <= 0 || sender.nl_pid != 0 || (packet.msg_flags & MSG_TRUNC)) { return failed(); }
        std::span bytes(buffer.data(), static_cast<std::size_t>(received));
        while (!bytes.empty()) {
            nlmsghdr header{};
            if (++messages > max_messages || bytes.size() < sizeof(header)) { return failed(); }
            std::memcpy(&header, bytes.data(), sizeof(header));
            const auto length = static_cast<std::size_t>(header.nlmsg_len);
            if (length < sizeof(header) || NLMSG_ALIGN(length) > bytes.size() ||
                (header.nlmsg_flags & NLM_F_DUMP_INTR) || header.nlmsg_type == NLMSG_OVERRUN ||
                header.nlmsg_type == NLMSG_ERROR) { return failed(); }
            const auto payload = bytes.subspan(sizeof(header), length - sizeof(header));
            const bool reply = header.nlmsg_seq == request.header.nlmsg_seq;
            if (reply && dump && header.nlmsg_type == NLMSG_DONE) {
                int error{};
                if (payload.size() < sizeof(error)) { return failed(); }
                std::memcpy(&error, payload.data(), sizeof(error));
                if (error != 0) { return failed(); }
                done = true;
            }
            if ((header.nlmsg_type == RTM_NEWLINK || header.nlmsg_type == RTM_DELLINK) &&
                !collect_link(payload, header.nlmsg_type, reply, result)) { return failed(); }
            if (reply && !dump && header.nlmsg_type == RTM_NEWLINK) { done = true; }
            bytes = bytes.subspan(NLMSG_ALIGN(length));
        }
    }
    return failed();
}

}  // namespace sbk::edge::platform::linux
