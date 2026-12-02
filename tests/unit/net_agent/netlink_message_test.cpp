#include "netlink_message.hpp"
#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <gtest/gtest.h>
#include <linux/rtnetlink.h>

#include <cerrno>
#include <cstring>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

TEST(NetnsProof, RejectsRegularFileWrongNamespaceTypeAndCurrentNamespace) {
    namespace network = sbk::edge::platform::linux_net;
    const int regular = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(regular, 0);
    EXPECT_FALSE(network::pin_lab_init_namespace(regular, {1, 1}));
    ::close(regular);
    const int mount = ::open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(mount, 0);
    EXPECT_FALSE(network::pin_lab_init_namespace(mount, *network::namespace_of_fd(mount)));
    ::close(mount);
    const int current = ::open("/proc/self/ns/net", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(current, 0);
    const auto identity = network::namespace_of_fd(current);
    ASSERT_TRUE(identity);
    EXPECT_FALSE(network::pin_lab_init_namespace(current, *identity));
    EXPECT_FALSE(network::pin_lab_init_namespace(current, {identity->device, identity->inode + 1}));
    ::close(current);
}

namespace {
using namespace sbk::edge::platform::linux_net::detail;
constexpr std::uint32_t port = 77, sequence = 9;

template<class T>
void append(std::vector<std::byte>& buffer, std::uint16_t type, std::uint16_t flags, const T& body,
            std::uint32_t seq = sequence, std::uint32_t destination = port) {
    const auto start = buffer.size();
    buffer.resize(start + NLMSG_SPACE(sizeof(T)));
    const nlmsghdr header{NLMSG_LENGTH(sizeof(T)), type, flags, seq, destination};
    std::memcpy(buffer.data() + start, &header, sizeof(header));
    std::memcpy(buffer.data() + start + NLMSG_HDRLEN, &body, sizeof(body));
}

const OnMessage refuse = [](auto, auto) { return false; };

TEST(NetAgentNetlink, ValidatesAckAndRejectsKernelErrorOrWrongTransaction) {
    const nlmsgerr ack{0, {NLMSG_HDRLEN, RTM_NEWADDR, NLM_F_REQUEST, sequence, port}};
    std::vector<std::byte> packet;
    append(packet, NLMSG_ERROR, 0, ack);
    EXPECT_EQ(receive(packet, port, sequence, RTM_NEWADDR, false, refuse), Receive::complete);
    EXPECT_EQ(receive(packet, port, sequence + 1, RTM_NEWADDR, false, refuse), Receive::invalid);
    EXPECT_EQ(receive(packet, port + 1, sequence, RTM_NEWADDR, false, refuse), Receive::invalid);
    EXPECT_EQ(receive(packet, port, sequence, RTM_DELADDR, false, refuse), Receive::invalid);
    EXPECT_EQ(receive(packet, port, sequence, RTM_NEWADDR, true, refuse), Receive::invalid);
    packet.clear();
    append(packet, NLMSG_ERROR, 0, nlmsgerr{-EEXIST, ack.msg});
    EXPECT_EQ(receive(packet, port, sequence, RTM_NEWADDR, false, refuse), Receive::invalid);
}

TEST(NetAgentNetlink, ValidatesMultipartTerminalAndRejectsInterruptedOrTruncatedDump) {
    unsigned messages{};
    const OnMessage read = [&](unsigned type, std::span<const std::byte> payload) {
        ++messages;
        return type == RTM_NEWLINK && payload.size() == sizeof(ifinfomsg);
    };
    std::vector<std::byte> packet;
    append(packet, RTM_NEWLINK, NLM_F_MULTI, ifinfomsg{});
    EXPECT_EQ(receive(packet, port, sequence, RTM_GETLINK, true, read), Receive::more);
    append(packet, NLMSG_DONE, NLM_F_MULTI, 0);
    EXPECT_EQ(receive(packet, port, sequence, RTM_GETLINK, true, read), Receive::complete);
    EXPECT_EQ(messages, 2U);
    packet.pop_back();
    EXPECT_EQ(receive(packet, port, sequence, RTM_GETLINK, true, read), Receive::invalid);
    packet.clear();
    append(packet, NLMSG_DONE, NLM_F_MULTI | NLM_F_DUMP_INTR, 0);
    EXPECT_EQ(receive(packet, port, sequence, RTM_GETLINK, true, read), Receive::invalid);
    packet.clear();
    append(packet, NLMSG_DONE, NLM_F_MULTI, -EINTR);
    EXPECT_EQ(receive(packet, port, sequence, RTM_GETLINK, true, read), Receive::invalid);
    packet.clear();
    append(packet, NLMSG_DONE, NLM_F_MULTI, 0);
    append(packet, RTM_NEWLINK, NLM_F_MULTI, ifinfomsg{});
    EXPECT_EQ(receive(packet, port, sequence, RTM_GETLINK, true, read), Receive::invalid);
}
}  // namespace
