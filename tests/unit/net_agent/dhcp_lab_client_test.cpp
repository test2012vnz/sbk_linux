#include "dhcp_lab_client.hpp"

#include <gtest/gtest.h>

namespace {
namespace dh = sbk::edge::net_agent::dhcp_lab;
using namespace std::chrono_literals;

TEST(NetAgentDhcp, ValidatesLeaseAndPreservesRouterAndResolverPriority) {
    const auto lease = dh::parameters("192.0.2.20", "255.255.255.0", "192.0.2.1 192.0.2.2",
                                     "192.0.2.9 192.0.2.8");
    ASSERT_TRUE(lease);
    EXPECT_EQ(lease->address.length, 24U);
    EXPECT_EQ(lease->gateway, dh::ip("192.0.2.1"));
    ASSERT_EQ(lease->dns.size(), 2U);
    EXPECT_EQ(lease->dns.front(), dh::ip("192.0.2.9"));
    const auto isolated = dh::parameters("192.0.2.20", "255.255.255.0", "", "");
    ASSERT_TRUE(isolated);
    EXPECT_FALSE(isolated->gateway);
    EXPECT_TRUE(isolated->dns.empty());
}

TEST(NetAgentDhcp, RejectsNonHostIpBrokenMaskAndInvalidOptions) {
    EXPECT_FALSE(dh::parameters("192.0.2.0", "255.255.255.0", "", ""));
    EXPECT_FALSE(dh::parameters("192.0.2.255", "255.255.255.0", "", ""));
    EXPECT_FALSE(dh::parameters("127.0.0.2", "255.255.255.0", "", ""));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.0.255.0", "", ""));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.255.255.254", "", ""));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.255.255.0", "198.51.100.1", ""));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.255.255.0", "192.0.2.20", ""));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.255.255.0", "", "0.0.0.0"));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.255.255.0", "", "192.0.2.1 192.0.2.1"));
    EXPECT_FALSE(dh::parameters("192.0.2.20", "255.255.255.0", "",
                               "192.0.2.1 192.0.2.2 192.0.2.3 192.0.2.4 192.0.2.5"));
}

TEST(NetAgentDhcp, LeaseDeadlineUsesProvenStartAndPreservesCleanupMargin) {
    EXPECT_EQ(dh::safe_deadline(10s, 100s, 120), 130s);
    EXPECT_FALSE(dh::safe_deadline(10s, 129s, 120));
    EXPECT_FALSE(dh::safe_deadline(10s, 130s, 120));
    EXPECT_FALSE(dh::safe_deadline(10s, 9s, 120));
    EXPECT_FALSE(dh::safe_deadline(10s, 10s, 0));
    EXPECT_FALSE(dh::safe_deadline(10s, 10s, UINT32_MAX));
    EXPECT_FALSE(dh::safe_deadline(dh::BootTime::max() - 1s, dh::BootTime::max() - 1s, 120));
}
}  // namespace
