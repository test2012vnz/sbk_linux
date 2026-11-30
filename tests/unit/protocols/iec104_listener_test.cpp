#include "iec104-read-lab.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <thread>

namespace sbk::edge::lab {
namespace {

using namespace std::chrono_literals;
using Outcome = EvnControlLab::Outcome;

struct Socket {
    const int fd{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    ~Socket() { if (fd >= 0) { ::close(fd); } }
};

std::uint16_t temporary_port() {
    const Socket probe;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(address);
    if (probe.fd < 0 || ::bind(probe.fd, reinterpret_cast<const sockaddr*>(&address), length) != 0 ||
        ::getsockname(probe.fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) { return 0; }
    return ntohs(address.sin_port);
}

TEST(Iec104Listener, PublishesWhileActiveAndStopsWithAnOpenSession) {
    const auto port = temporary_port();
    ASSERT_NE(port, 0);
    const Socket peer;
    ASSERT_GE(peer.fd, 0);
    {
        Iec104ReadLab listener({"127.0.0.1", port, 1, iec104::EvnProfile::evn_2026_v1, 0, 100ms, 2});
        std::jthread publisher([&listener](std::stop_token stop) {
            while (!stop.stop_requested()) {
                northbound::EvnProjection capture{};
                capture.capture.captured_at = Iec104ReadLab::Clock::now();
                capture.capture.max_age = 1s;
                capture.fields.front() = {domain::PointQuality::good, 2.5F,
                    capture.capture.captured_at, capture.capture.captured_at};
                listener.publish(capture);
                std::this_thread::sleep_for(1ms);
            }
        });
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        ASSERT_EQ(::connect(peer.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
        constexpr std::array<std::uint8_t, 6> start{0x68, 4, 7, 0, 0, 0};
        ASSERT_EQ(::send(peer.fd, start.data(), start.size(), MSG_NOSIGNAL), static_cast<ssize_t>(start.size()));
        const auto deadline = Iec104ReadLab::Clock::now() + 3s;
        while (listener.report().periodic_batches == 0 && Iec104ReadLab::Clock::now() < deadline) {
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_EQ(listener.report().opened, 1U);
        EXPECT_EQ(listener.report().activated, 1U);
        EXPECT_GT(listener.report().periodic_batches, 0U);
    }
    pollfd closed{peer.fd, POLLIN, 0};
    ASSERT_GT(::poll(&closed, 1, 1000), 0);
    std::array<std::uint8_t, 1024> buffer;
    const auto drained = ::recv(peer.fd, buffer.data(), buffer.size(), MSG_DONTWAIT);
    ASSERT_GE(drained, 0);
    if (drained > 0) {
        ASSERT_GT(::poll(&closed, 1, 1000), 0);
        EXPECT_EQ(::recv(peer.fd, buffer.data(), buffer.size(), MSG_DONTWAIT), 0);
    }
}

TEST(Iec104Listener, SharedOwnerPublishesOutcomeAndRevokesByProtocolAndSession) {
    EvnControlLab owner(std::nullopt);
    constexpr EvnControlLab::Peer iec{control::CommandSource::iec104, 1};
    constexpr EvnControlLab::Peer modbus{control::CommandSource::modbus, 1};
    const control::GridLimitChange target{-12500, {}, true, {}};
    const auto accepted = std::make_shared<std::atomic<Outcome>>(Outcome::pending);
    owner.pause(true);
    ASSERT_FALSE(owner.submit(iec, target, true, 1, accepted));
    EXPECT_EQ(owner.submit(modbus, target, true), modbus::EvnException::busy);
    owner.close(modbus);
    EXPECT_EQ(accepted->load(), Outcome::pending);
    EXPECT_EQ(owner.state().grid.stored_import_w, -5000);
    std::jthread dispatcher([&owner](std::stop_token stop) {
        while (!stop.stop_requested()) {
            owner.tick(true);
            std::this_thread::sleep_for(1ms);
        }
    });
    owner.pause(false);
    const auto deadline = Iec104ReadLab::Clock::now() + 500ms;
    while (accepted->load() == Outcome::pending && Iec104ReadLab::Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(accepted->load(), Outcome::committed);
    const auto applied = owner.state().grid;
    EXPECT_EQ(applied.stored_import_w, -12500);
    EXPECT_EQ(applied.revision, 2U);
    EXPECT_EQ(owner.submit(iec, target, true, 1), modbus::EvnException::unavailable);

    owner.pause(true);
    const auto revoked = std::make_shared<std::atomic<Outcome>>(Outcome::pending);
    ASSERT_FALSE(owner.submit(iec, control::GridLimitChange{-9000, {}, true, {}}, true, applied.revision, revoked));
    owner.close(iec);
    EXPECT_EQ(revoked->load(), Outcome::retired);
    EXPECT_EQ(owner.state().grid, applied);
    EXPECT_EQ(owner.report().revoked, 1U);
    EXPECT_FALSE(owner.submit(modbus, target, true));
}

}  // namespace
}  // namespace sbk::edge::lab
