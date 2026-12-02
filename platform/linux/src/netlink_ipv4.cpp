#include <sbk_edge/platform/linux/netlink_ipv4.hpp>
#include <sbk_edge/platform/linux/xfrm_metadata.hpp>

#include "netlink_message.hpp"

#include <linux/capability.h>
#include <linux/fib_rules.h>
#include <linux/if.h>
#include <linux/if_arp.h>
#include <linux/ipv6.h>
#include <linux/net_namespace.h>
#include <linux/nsfs.h>
#include <linux/rtnetlink.h>
#include <linux/xfrm.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <initializer_list>
#include <span>
#include <utility>

namespace sbk::edge::platform::linux_net {
namespace {
using Bytes = std::span<const std::byte>;
struct InitNamespacePin {
    int descriptor{-1};
    ~InitNamespacePin() { if (descriptor >= 0) { ::close(descriptor); } }
};
InitNamespacePin init_pin; // Set once by the single-threaded trusted lab bootstrap.
constexpr std::uint32_t sequence = 1;  // A fresh socket per request.
constexpr std::size_t max_datagram = 64 * 1024;
constexpr std::size_t max_dump = 1024 * 1024;
constexpr std::size_t max_entries = 1024;
constexpr int cancellation_poll_ms = 10;

template<class T>
std::optional<T> load(Bytes input) {
    if (input.size() < sizeof(T)) { return {}; }
    T value{};
    std::memcpy(&value, input.data(), sizeof(T));
    return value;
}

template<class T>
bool field(Bytes input, T& value) {
    const auto parsed = load<T>(input);
    if (!parsed || input.size() != sizeof(T)) { return false; }
    value = *parsed;
    return true;
}

template<class T>
bool field(Bytes input, std::optional<T>& value) {
    if (value || input.size() != sizeof(T)) { return false; }
    value = load<T>(input);
    return true;
}

bool string_field(Bytes input, std::string& value) {
    if (input.empty() || input.back() != std::byte{} ||
        std::find(input.begin(), input.end() - 1, std::byte{}) != input.end() - 1) { return false; }
    value.assign(reinterpret_cast<const char*>(input.data()), input.size() - 1);
    return true;
}

template<class Handler>
bool attributes(Bytes bytes, Handler handler) {
    while (!bytes.empty()) {
        const auto attr = load<rtattr>(bytes);
        if (!attr || attr->rta_len < sizeof(rtattr) || attr->rta_len > bytes.size()) { return false; }
        const auto aligned = static_cast<std::size_t>(RTA_ALIGN(attr->rta_len));
        if (aligned > bytes.size() && attr->rta_len != bytes.size()) { return false; }
        const auto type = static_cast<unsigned>(attr->rta_type & NLA_TYPE_MASK);
        if (!handler(type, bytes.subspan(sizeof(rtattr), attr->rta_len - sizeof(rtattr)))) { return false; }
        bytes = bytes.subspan(std::min(aligned, bytes.size()));
    }
    return true;
}

bool parse_link(Bytes bytes, Link& link) {
    const auto info = load<ifinfomsg>(bytes);
    if (!info || info->ifi_index <= 0) { return false; }
    auto& id = link.identity;
    id.index = info->ifi_index;
    id.ethernet = info->ifi_type == ARPHRD_ETHER;
    link.up = (info->ifi_flags & IFF_UP) != 0;
    return attributes(bytes.subspan(sizeof(*info)), [&](unsigned type, Bytes attr) {
        switch (type) {
        case IFLA_IFNAME: return string_field(attr, id.name);
        case IFLA_IFALIAS: return string_field(attr, id.alias);
        case IFLA_PARENT_DEV_NAME: return string_field(attr, id.parent_device);
        case IFLA_PARENT_DEV_BUS_NAME: return string_field(attr, id.parent_bus);
        case IFLA_LINK: return field(attr, id.peer_index);
        case IFLA_MASTER: return field(attr, id.master_index);
        case IFLA_LINK_NETNSID: return field(attr, id.peer_namespace);
        case IFLA_AF_SPEC:
            return attributes(attr, [&](unsigned family, Bytes config) {
                if (family != AF_INET6) { return true; }
                return attributes(config, [&](unsigned field, Bytes value) {
                    if (field != IFLA_INET6_CONF) { return true; }
                    constexpr auto offset = DEVCONF_DISABLE_IPV6 * sizeof(std::int32_t);
                    if (value.size() >= offset + sizeof(std::int32_t)) {
                        id.ipv6_disabled = load<std::int32_t>(value.subspan(offset)) == 1;
                    }
                    return true;
                });
            });
        case IFLA_ADDRESS:
            if (attr.size() == id.mac.size()) { return field(attr, id.mac); }
            return true;
        case IFLA_LINKINFO:
            return attributes(attr, [&](unsigned kind, Bytes value) {
                if (kind == IFLA_INFO_KIND) { return string_field(value, id.kind); }
                if (kind != IFLA_INFO_DATA || id.kind != "xfrm") { return true; }
                return attributes(value, [&](unsigned type, Bytes field_data) {
                    if (type == IFLA_XFRM_IF_ID) { return field(field_data, id.xfrm_id); }
                    if (type == IFLA_XFRM_LINK) { return field(field_data, id.xfrm_parent); }
                    return true;
                });
            });
        default: return true;
        }
    }) && !id.name.empty();
}

bool parse_address(Bytes bytes, Address& address) {
    const auto info = load<ifaddrmsg>(bytes);
    if (!info || info->ifa_index == 0 || !std::in_range<int>(info->ifa_index)) { return false; }
    address.index = static_cast<int>(info->ifa_index);
    std::optional<Ipv4> local, endpoint;
    std::optional<std::uint32_t> lifetime;
    auto flags = static_cast<unsigned>(info->ifa_flags);
    bool simple = true;
    const auto ok = attributes(bytes.subspan(sizeof(*info)), [&](unsigned type, Bytes attr) {
        if (info->ifa_family != AF_INET) { return true; }
        switch (type) {
        case IFA_LOCAL: return field(attr, local);
        case IFA_ADDRESS: return field(attr, endpoint);
        case IFA_FLAGS: return field(attr, flags);
        case IFA_CACHEINFO: {
            ifa_cacheinfo cache{};
            if (!field(attr, cache)) { return false; }
            simple = simple && cache.ifa_prefered <= cache.ifa_valid;
            lifetime = cache.ifa_valid;
            return true;
        }
        case IFA_LABEL: return true;
        default: simple = false; return true;
        }
    });
    if (ok && info->ifa_family == AF_INET && info->ifa_prefixlen <= 32 && info->ifa_scope == RT_SCOPE_UNIVERSE &&
        local && endpoint == local && simple) {
        if (flags == IFA_F_PERMANENT && (!lifetime || *lifetime == UINT32_MAX)) {
            address.ipv4 = Ipv4Prefix{*local, info->ifa_prefixlen};
        } else if ((flags & ~static_cast<unsigned>(IFA_F_DEPRECATED)) == 0 && lifetime && *lifetime != UINT32_MAX) {
            address.ipv4 = Ipv4Prefix{*local, info->ifa_prefixlen};
            address.lifetime = lifetime;
        }
    }
    return ok;
}

bool parse_route(Bytes bytes, Route& route) {
    const auto info = load<rtmsg>(bytes);
    if (!info) { return false; }
    route.family = info->rtm_family;
    route.table = info->rtm_table;
    route.protocol = info->rtm_protocol;
    route.type = info->rtm_type;
    route.scope = info->rtm_scope;
    route.prefix = info->rtm_dst_len;
    route.other_attributes = info->rtm_flags != 0 || info->rtm_src_len != 0 || info->rtm_tos != 0;
    return attributes(bytes.subspan(sizeof(*info)), [&](unsigned type, Bytes attr) {
        switch (type) {
        case RTA_OIF: return field(attr, route.index) && route.index > 0;
        case RTA_TABLE: return field(attr, route.table);
        case RTA_DST: return route.family != AF_INET || field(attr, route.destination);
        case RTA_GATEWAY: return route.family != AF_INET || field(attr, route.gateway);
        case RTA_PREFSRC: return route.family != AF_INET || field(attr, route.source);
        case RTA_MULTIPATH:
        case RTA_NH_ID: route.indirect = true; return true;
        default: route.other_attributes = true; return true;
        }
    });
}

bool parse_default_rule(Bytes bytes, unsigned& table_bit) {
    const auto rule = load<fib_rule_hdr>(bytes);
    if (!rule || rule->family != AF_INET || rule->action != FR_ACT_TO_TBL || rule->flags != 0 ||
        rule->dst_len != 0 || rule->src_len != 0 || rule->tos != 0) { return false; }
    std::uint32_t table = rule->table;
    std::uint32_t priority{};
    const auto valid = attributes(bytes.subspan(sizeof(*rule)), [&](unsigned type, Bytes attr) {
        switch (type) {
        case FRA_TABLE: return field(attr, table);
        case FRA_PRIORITY: return field(attr, priority);
        case FRA_PROTOCOL: {
            std::uint8_t protocol{};
            return field(attr, protocol) && (protocol == RTPROT_UNSPEC || protocol == RTPROT_KERNEL);
        }
        case FRA_SUPPRESS_IFGROUP:
        case FRA_SUPPRESS_PREFIXLEN: {
            std::uint32_t suppressed{};
            return field(attr, suppressed) && suppressed == UINT32_MAX;
        }
        default: return false;
        }
    });
    if (!valid || (rule->table != RT_TABLE_UNSPEC && rule->table != table)) { return false; }
    if (table == RT_TABLE_LOCAL && priority == 0) { table_bit = 1U; }
    else if (table == RT_TABLE_MAIN && priority == 32766U) { table_bit = 2U; }
    else if (table == RT_TABLE_DEFAULT && priority == 32767U) { table_bit = 4U; }
    else { return false; }
    return true;
}

class Socket {
public:
    explicit Socket(int protocol) : fd_(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, protocol)) {}
    ~Socket() { if (fd_ >= 0) { ::close(fd_); } }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    int fd() const { return fd_; }
private:
    int fd_;
};

struct Attribute {
    std::uint16_t type;
    Bytes value;
};

template<class T>
Attribute attr(std::uint16_t type, const T& value) {
    return {type, std::as_bytes(std::span{&value, 1})};
}

template<class Message>
bool transact(const NamespaceId& target, std::uint16_t type, const Message& body,
              std::initializer_list<Attribute> attrs, bool dump, bool add, const Continue& live,
              const detail::OnMessage& on_message, bool replace = false, bool direct = false,
              int protocol = NETLINK_ROUTE) {
    if (!live() || current_namespace() != target) { return false; }
    if (!dump && !direct) {
        const auto init = init_namespace();
        if (!init || *init == target || !has_net_admin()) { return false; }
    }
    const Socket socket(protocol);
    if (socket.fd() < 0) { return false; }
    sockaddr_nl local{};
    local.nl_family = AF_NETLINK;
    socklen_t size = sizeof(local);
    if (::bind(socket.fd(), reinterpret_cast<const sockaddr*>(&local), size) != 0 ||
        ::getsockname(socket.fd(), reinterpret_cast<sockaddr*>(&local), &size) != 0 ||
        size != sizeof(local) || local.nl_family != AF_NETLINK || local.nl_pid == 0) { return false; }

    std::array<std::byte, NLMSG_SPACE(sizeof(Message)) + 256> request{};
    auto length = static_cast<std::size_t>(NLMSG_LENGTH(sizeof(Message)));
    std::memcpy(request.data() + NLMSG_HDRLEN, &body, sizeof(body));
    if (attrs.size() != 0) { length = static_cast<std::size_t>(NLMSG_ALIGN(length)); }
    for (const auto& attr : attrs) {
        const auto space = static_cast<std::size_t>(RTA_SPACE(attr.value.size()));
        if (space > request.size() - length) { return false; }
        const rtattr header{static_cast<std::uint16_t>(RTA_LENGTH(attr.value.size())), attr.type};
        std::memcpy(request.data() + length, &header, sizeof(header));
        std::memcpy(request.data() + length + sizeof(header), attr.value.data(), attr.value.size());
        length += space;
    }
    const unsigned flags = NLM_F_REQUEST | (dump ? NLM_F_DUMP : (direct ? 0 : NLM_F_ACK)) |
        (add ? NLM_F_CREATE | (replace ? NLM_F_REPLACE : NLM_F_EXCL) : 0);
    const nlmsghdr header{static_cast<std::uint32_t>(length), type, static_cast<std::uint16_t>(flags),
                          sequence, local.nl_pid};
    std::memcpy(request.data(), &header, sizeof(header));
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    if (!live() || ::sendto(socket.fd(), request.data(), length, 0, reinterpret_cast<const sockaddr*>(&kernel),
                           sizeof(kernel)) != static_cast<ssize_t>(length)) { return false; }

    std::array<std::byte, max_datagram> buffer;
    struct Erase {
        std::array<std::byte, max_datagram>& bytes;
        bool secret;
        ~Erase() { if (secret) { ::explicit_bzero(bytes.data(), bytes.size()); } }
    } erase{buffer, protocol == NETLINK_XFRM};
    std::size_t consumed{};
    while (live()) {
        pollfd ready{socket.fd(), POLLIN, 0};
        const auto polled = ::poll(&ready, 1, cancellation_poll_ms);
        if (polled == 0 || (polled < 0 && errno == EINTR)) { continue; }
        if (polled < 0 || ready.revents != POLLIN) { return false; }
        sockaddr_nl sender{};
        iovec data{buffer.data(), buffer.size()};
        msghdr message{};
        message.msg_name = &sender;
        message.msg_namelen = sizeof(sender);
        message.msg_iov = &data;
        message.msg_iovlen = 1;
        const auto count = ::recvmsg(socket.fd(), &message, 0);
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) { continue; }
        if (count <= 0 || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 ||
            message.msg_namelen != sizeof(sender) || sender.nl_family != AF_NETLINK ||
            sender.nl_pid != 0 || sender.nl_groups != 0) { return false; }
        consumed += static_cast<std::size_t>(count);
        if (consumed > max_dump) { return false; }
        const auto received = detail::receive(Bytes(buffer).first(static_cast<std::size_t>(count)),
            local.nl_pid, sequence, type, dump, on_message, direct);
        if (protocol == NETLINK_XFRM) { ::explicit_bzero(buffer.data(), static_cast<std::size_t>(count)); }
        if (received != detail::Receive::more) { return received == detail::Receive::complete && live(); }
    }
    return false;
}

template<class Message, class Entry>
bool collect(const NamespaceId& target, std::uint16_t request, std::uint16_t response, const Message& body,
             const Continue& live, std::vector<Entry>& entries, bool (*parse)(Bytes, Entry&)) {
    return transact(target, request, body, {}, true, false, live, [&](unsigned type, Bytes payload) {
        if (type != response || entries.size() == max_entries || !live()) { return false; }
        return parse(payload, entries.emplace_back());
    });
}

std::optional<NamespaceId> namespace_id(const char* path) {
    struct stat value{};
    if (::stat(path, &value) != 0) { return {}; }
    return NamespaceId{value.st_dev, value.st_ino};
}
}  // namespace

detail::Receive detail::receive(Bytes bytes, std::uint32_t port, std::uint32_t seq, std::uint16_t operation,
                                bool dump, const OnMessage& on_message, bool direct) {
    if (bytes.empty()) { return Receive::invalid; }
    while (!bytes.empty()) {
        const auto header = load<nlmsghdr>(bytes);
        if (!header || header->nlmsg_len < NLMSG_HDRLEN || header->nlmsg_len > bytes.size() ||
            header->nlmsg_seq != seq || header->nlmsg_pid != port || (header->nlmsg_flags & NLM_F_DUMP_INTR)) {
            return Receive::invalid;
        }
        const auto payload = bytes.subspan(NLMSG_HDRLEN, header->nlmsg_len - NLMSG_HDRLEN);
        const auto aligned = static_cast<std::size_t>(NLMSG_ALIGN(header->nlmsg_len));
        if (aligned > bytes.size() && header->nlmsg_len != bytes.size()) { return Receive::invalid; }
        const bool last = aligned >= bytes.size();
        if (header->nlmsg_type == NLMSG_ERROR) {
            const auto ack = load<nlmsgerr>(payload);
            const bool valid = !dump && !direct && last && ack && ack->error == 0 && ack->msg.nlmsg_seq == seq &&
                ack->msg.nlmsg_pid == port && ack->msg.nlmsg_type == operation;
            return valid ? Receive::complete : Receive::invalid;
        }
        if (header->nlmsg_type == NLMSG_DONE) {
            const auto status = load<int>(payload);
            const bool valid = dump && last && (header->nlmsg_flags & NLM_F_MULTI) && status && *status == 0;
            return valid ? Receive::complete : Receive::invalid;
        }
        if (direct) {
            return last && (header->nlmsg_flags & NLM_F_MULTI) == 0 && on_message(header->nlmsg_type, payload)
                ? Receive::complete : Receive::invalid;
        }
        if (!dump || (header->nlmsg_flags & NLM_F_MULTI) == 0 || header->nlmsg_type < NLMSG_MIN_TYPE ||
            !on_message(header->nlmsg_type, payload)) { return Receive::invalid; }
        bytes = bytes.subspan(std::min(aligned, bytes.size()));
    }
    return Receive::more;
}

std::optional<NamespaceId> current_namespace() { return namespace_id("/proc/thread-self/ns/net"); }
std::optional<NamespaceId> init_namespace() {
    const auto observed = namespace_id("/proc/1/ns/net");
    if (init_pin.descriptor < 0) { return observed; }
    const auto pinned = namespace_of_fd(init_pin.descriptor);
    if (observed && observed != pinned) { return {}; }
    return pinned;
}
std::optional<NamespaceId> namespace_of_fd(int fd) {
    struct stat value{};
    if (::fstat(fd, &value) != 0) { return {}; }
    return NamespaceId{value.st_dev, value.st_ino};
}
bool pin_lab_init_namespace(int descriptor, NamespaceId expected) {
    if (init_pin.descriptor >= 0 || descriptor < 0 || ::ioctl(descriptor, NS_GET_NSTYPE) != CLONE_NEWNET ||
        expected.device == 0 || expected.inode == 0 || namespace_of_fd(descriptor) != expected || current_namespace() == expected) { return false; }
    if (const auto observed = namespace_id("/proc/1/ns/net"); observed && *observed != expected) { return false; }
    const int copy = ::fcntl(descriptor, F_DUPFD_CLOEXEC, 3);
    if (copy < 0) { return false; }
    init_pin.descriptor = copy;
    return true;
}

bool has_net_admin() {
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    std::array<__user_cap_data_struct, _LINUX_CAPABILITY_U32S_3> data{};
    return ::syscall(SYS_capget, &header, data.data()) == 0 &&
        (data[CAP_NET_ADMIN / 32].effective & (1U << (CAP_NET_ADMIN % 32))) != 0;
}

std::optional<NetworkState> NetlinkIpv4::read(const Continue& live) const {
    NetworkState state;
    ifinfomsg link{};
    ifaddrmsg address{};
    rtmsg route{};
    if (!collect(target_, RTM_GETLINK, RTM_NEWLINK, link, live, state.links, parse_link) ||
        !collect(target_, RTM_GETADDR, RTM_NEWADDR, address, live, state.addresses, parse_address) ||
        !collect(target_, RTM_GETROUTE, RTM_NEWROUTE, route, live, state.routes, parse_route)) { return {}; }
    return state;
}

bool NetlinkIpv4::set_up(int index, bool up, const Continue& live) const {
    ifinfomsg link{};
    link.ifi_index = index;
    link.ifi_change = IFF_UP;
    link.ifi_flags = up ? IFF_UP : 0;
    return transact(target_, RTM_NEWLINK, link, {}, false, false, live, {});
}

std::optional<int> NetlinkIpv4::peer_namespace(int fd, const Continue& live) const {
    std::optional<int> identity;
    const bool ok = transact(target_, RTM_GETNSID, rtgenmsg{}, {attr(NETNSA_FD, fd)}, false, false, live,
        [&](unsigned type, Bytes payload) {
            constexpr auto skip = NLMSG_ALIGN(sizeof(rtgenmsg));
            return type == RTM_NEWNSID && payload.size() >= skip &&
                attributes(payload.subspan(skip), [&](unsigned field_type, Bytes value) {
                    return field_type != NETNSA_NSID || field(value, identity);
                });
        }, false, true);
    return ok && identity && *identity >= 0 ? identity : std::nullopt;
}

bool NetlinkIpv4::address(int index, const Ipv4Prefix& value, bool add, const Continue& live,
                          std::optional<std::uint32_t> lifetime, bool replace) const {
    const ifaddrmsg address{AF_INET, value.length, 0, RT_SCOPE_UNIVERSE, static_cast<unsigned>(index)};
    if (add && lifetime) {
        if (*lifetime == 0 || *lifetime == UINT32_MAX) { return false; }
        const ifa_cacheinfo cache{*lifetime, *lifetime, 0, 0};
        return transact(target_, RTM_NEWADDR, address,
            {attr(IFA_LOCAL, value.address), attr(IFA_ADDRESS, value.address), attr(IFA_CACHEINFO, cache)},
            false, true, live, {}, replace);
    }
    return transact(target_, add ? RTM_NEWADDR : RTM_DELADDR, address,
        {attr(IFA_LOCAL, value.address), attr(IFA_ADDRESS, value.address)}, false, add, live, {});
}

bool NetlinkIpv4::default_route(int index, const Ipv4& gateway, bool add, const Continue& live, bool dhcp) const {
    const auto protocol = static_cast<unsigned char>(dhcp ? RTPROT_DHCP : RTPROT_STATIC);
    const rtmsg route{AF_INET, 0, 0, 0, RT_TABLE_MAIN, protocol, RT_SCOPE_UNIVERSE, RTN_UNICAST, 0};
    return transact(target_, add ? RTM_NEWROUTE : RTM_DELROUTE, route,
        {attr(RTA_GATEWAY, gateway), attr(RTA_OIF, index)}, false, add, live, {});
}

bool NetlinkIpv4::create_xfrm(const std::string& name, const std::string& alias, int parent, std::uint32_t id,
                               const Continue& live) const {
    if (name.empty() || name.size() >= IFNAMSIZ || alias.empty() || alias.size() > 96 || parent <= 0 || id == 0) {
        return false;
    }
    const auto text = [](std::uint16_t type, const std::string& value) {
        return Attribute{type, std::as_bytes(std::span(value.c_str(), value.size() + 1))};
    };
    struct XfrmLinkInfo {
        rtattr kind{static_cast<std::uint16_t>(RTA_LENGTH(5)), IFLA_INFO_KIND};
        char xfrm[8]{'x', 'f', 'r', 'm'};
        rtattr data{static_cast<std::uint16_t>(RTA_LENGTH(2 * RTA_SPACE(4))),
                    static_cast<std::uint16_t>(IFLA_INFO_DATA | NLA_F_NESTED)};
        rtattr parent_header{static_cast<std::uint16_t>(RTA_LENGTH(4)), IFLA_XFRM_LINK};
        int parent{};
        rtattr id_header{static_cast<std::uint16_t>(RTA_LENGTH(4)), IFLA_XFRM_IF_ID};
        std::uint32_t id{};
    } detail;
    static_assert(sizeof(detail) == 32);
    detail.parent = parent;
    detail.id = id;
    return transact(target_, RTM_NEWLINK, ifinfomsg{}, {text(IFLA_IFNAME, name), text(IFLA_IFALIAS, alias),
        attr(static_cast<std::uint16_t>(IFLA_LINKINFO | NLA_F_NESTED), detail)}, false, true, live, {});
}

bool NetlinkIpv4::delete_link(int index, const Continue& live) const {
    if (index <= 0) { return false; }
    ifinfomsg link{};
    link.ifi_index = index;
    return transact(target_, RTM_DELLINK, link, {}, false, false, live, {});
}

bool NetlinkIpv4::set_alias(int index, const std::string& alias, const Continue& live) const {
    if (index <= 0 || alias.empty() || alias.size() > 96) { return false; }
    ifinfomsg link{};
    link.ifi_index = index;
    return transact(target_, RTM_NEWLINK, link,
        {Attribute{IFLA_IFALIAS, std::as_bytes(std::span(alias.c_str(), alias.size() + 1))}}, false, false, live, {});
}

bool NetlinkIpv4::protected_route(int index, const Ipv4Prefix& prefix, const Ipv4& source, bool add,
                                  const Continue& live) const {
    if (index <= 0 || prefix.length == 0 || prefix.length > 32) { return false; }
    const rtmsg route{AF_INET, prefix.length, 0, 0, RT_TABLE_MAIN, RTPROT_STATIC, RT_SCOPE_LINK, RTN_UNICAST, 0};
    return transact(target_, add ? RTM_NEWROUTE : RTM_DELROUTE, route,
        {attr(RTA_DST, prefix.address), attr(RTA_OIF, index), attr(RTA_PREFSRC, source)}, false, add, live, {});
}

bool NetlinkIpv4::uses_default_ipv4_rules(const Continue& live) const {
    fib_rule_hdr filter{};
    filter.family = AF_INET;
    unsigned tables{};
    const bool valid = transact(target_, RTM_GETRULE, filter, {}, true, false, live,
        [&](unsigned type, Bytes bytes) {
            unsigned bit{};
            if (type != RTM_NEWRULE || !parse_default_rule(bytes, bit) || (tables & bit) != 0) { return false; }
            tables |= bit;
            return true;
        });
    return valid && tables == 7U;
}

std::optional<Route> NetlinkIpv4::route_to(const Ipv4& destination, const Ipv4& source, const Continue& live) const {
    const rtmsg route{AF_INET, 32, 32, 0, 0, 0, 0, 0, 0};
    Route result;
    const bool valid = transact(target_, RTM_GETROUTE, route, {attr(RTA_DST, destination), attr(RTA_SRC, source)},
        false, false, live, [&](unsigned type, Bytes bytes) {
            return type == RTM_NEWROUTE && parse_route(bytes, result);
        }, false, true);
    return valid && result.family == AF_INET && result.type == RTN_UNICAST && result.index > 0 && !result.indirect
        ? std::optional{result} : std::nullopt;
}

std::optional<XfrmMetadata> read_xfrm_metadata(NamespaceId target, std::uint32_t if_id, const Continue& live) {
    auto ipv4 = [](xfrm_address_t address) {
        Ipv4 result{};
        std::memcpy(result.data(), &address.a4, result.size());
        return result;
    };
    const auto init = init_namespace();
    if (if_id == 0 || !init || *init == target || current_namespace() != target || !has_net_admin()) { return {}; }
    XfrmMetadata result;
    const bool sas = transact(target, XFRM_MSG_GETSA, xfrm_usersa_id{}, {}, true, false, live,
        [&](unsigned type, Bytes bytes) {
            const auto sa = load<xfrm_usersa_info>(bytes);
            std::optional<std::uint32_t> id;
            if (!sa || type != XFRM_MSG_NEWSA || !attributes(bytes.subspan(sizeof(*sa)), [&](unsigned field_type, Bytes value) {
                return field_type != XFRMA_IF_ID || field(value, id);
            })) { return false; }
            if (id != if_id) { return true; }
            if (result.sas.size() == max_entries || sa->family != AF_INET) { return false; }
            result.sas.push_back({ipv4(sa->saddr), ipv4(sa->id.daddr), ntohl(sa->id.spi), sa->reqid,
                                  sa->id.proto == IPPROTO_ESP && sa->mode == XFRM_MODE_TUNNEL});
            return true;
        }, false, false, NETLINK_XFRM);
    if (!sas) { return {}; }
    const bool policies = transact(target, XFRM_MSG_GETPOLICY, xfrm_userpolicy_id{}, {}, true, false, live,
        [&](unsigned type, Bytes bytes) {
            const auto policy = load<xfrm_userpolicy_info>(bytes);
            std::optional<std::uint32_t> id;
            std::optional<xfrm_user_tmpl> tunnel;
            bool exact = true;
            if (!policy || type != XFRM_MSG_NEWPOLICY ||
                !attributes(bytes.subspan(sizeof(*policy)), [&](unsigned field_type, Bytes value) {
                    if (field_type == XFRMA_TMPL) { exact = field(value, tunnel) && exact; }
                    if (field_type == XFRMA_MARK || field_type == XFRMA_SEC_CTX) { exact = false; }
                    return field_type != XFRMA_IF_ID || field(value, id);
                })) { return false; }
            if (id != if_id) { return true; }
            const auto& selector = policy->sel;
            if (result.policies.size() == max_entries || selector.family != AF_INET || selector.prefixlen_s > 32 ||
                selector.prefixlen_d > 32) { return false; }
            using Direction = XfrmPolicy::Direction;
            const auto direction = policy->dir == XFRM_POLICY_OUT ? Direction::outbound :
                policy->dir == XFRM_POLICY_IN ? Direction::inbound :
                policy->dir == XFRM_POLICY_FWD ? Direction::forward : Direction::invalid;
            XfrmPolicy metadata{{ipv4(selector.saddr), selector.prefixlen_s}, {ipv4(selector.daddr), selector.prefixlen_d},
                {}, {}, 0, direction, false};
            if (exact && tunnel && tunnel->family == AF_INET && policy->action == XFRM_POLICY_ALLOW &&
                selector.proto == 0 && selector.ifindex == 0 && selector.sport_mask == 0 && selector.dport_mask == 0) {
                metadata.tunnel_source = ipv4(tunnel->saddr);
                metadata.tunnel_destination = ipv4(tunnel->id.daddr);
                metadata.reqid = tunnel->reqid;
                metadata.esp_tunnel = tunnel->id.proto == IPPROTO_ESP && tunnel->mode == XFRM_MODE_TUNNEL &&
                    tunnel->optional == 0;
            }
            result.policies.push_back(metadata);
            return true;
        }, false, false, NETLINK_XFRM);
    return policies ? std::optional{std::move(result)} : std::nullopt;
}

}  // namespace sbk::edge::platform::linux_net
