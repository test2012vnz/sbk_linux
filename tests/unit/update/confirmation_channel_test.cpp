#include <sbk_edge/update/development/confirmation_channel.hpp>
#include <sbk_edge/platform/linux/confirmation_backend.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <poll.h>
#include <semaphore>
#include <stop_token>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;
TrialBinding binding() { return {{1}, {2}, {3}, {4}, {5}, {6}, 1, "B"}; }
ConfirmationRequest request() { return {{7}, {2}, 1, ConfirmationMethod::inspect, {100, 200}, 600, 5, {}, {}}; }
BackendObservation observation() { return {binding(), {}, {100, 200}, {2}, {}, 101, 3, BackendPhase::trial, true, false}; }
ConfirmationResponse response() { return {{7}, 1, ConfirmationMethod::inspect, observation(), {}}; }
TEST(ConfirmationCodecTest, UnchangedOutcomeRequiresItsOwnResponseVersionAndExactShape) {
    auto r = response(); r.observation->phase = BackendPhase::not_applied; r.observation->operation = {8};
    const auto raw = encode_confirmation_response(r); auto object = Json::parse(raw); EXPECT_EQ(object.at("version"), 2);
    const auto parsed = decode_confirmation_response(raw); ASSERT_TRUE(parsed); EXPECT_EQ(parsed->observation->phase, BackendPhase::not_applied);
    EXPECT_EQ(parsed->observation->operation, r.observation->operation); EXPECT_EQ(encode_confirmation_response(*parsed), raw);
    object["version"] = 1; EXPECT_FALSE(decode_confirmation_response(object.dump()));
    object["version"] = 3; EXPECT_FALSE(decode_confirmation_response(object.dump()));
    object["version"] = 2; object["observation"]["phase"] = 3; EXPECT_FALSE(decode_confirmation_response(object.dump()));
    object["observation"]["phase"] = 6; object["observation"]["operation"] = std::string(32, '0'); EXPECT_FALSE(decode_confirmation_response(object.dump()));
    object = Json::parse(encode_confirmation_request(request())); object["version"] = 2; EXPECT_FALSE(decode_confirmation_request(object.dump()));
    EXPECT_EQ(Json::parse(encode_confirmation_response(response())).at("version"), 1);
}
TEST(ConfirmationCodecTest, RoundTripsInspectConfirmAndDurableReceipt) {
    auto q = request(); const auto inspect = decode_confirmation_request(encode_confirmation_request(q)); ASSERT_TRUE(inspect);
    EXPECT_EQ(inspect->issued, q.issued); EXPECT_EQ(inspect->session, q.session); EXPECT_FALSE(inspect->binding);
    q.method = ConfirmationMethod::confirm; q.binding = binding(); q.operation = {8};
    const auto confirm = decode_confirmation_request(encode_confirmation_request(q)); ASSERT_TRUE(confirm); EXPECT_EQ(confirm->binding, q.binding);
    auto r = response(); r.observation->phase = BackendPhase::confirmed; r.observation->operation = {8};
    const auto receipt = decode_confirmation_response(encode_confirmation_response(r)); ASSERT_TRUE(receipt);
    EXPECT_EQ(receipt->observation->operation, q.operation); EXPECT_EQ(receipt->observation->phase, BackendPhase::confirmed);
    r.method = ConfirmationMethod::confirm; r.observation.reset(); r.action = BackendAction::accepted;
    const auto ack = decode_confirmation_response(encode_confirmation_response(r)); ASSERT_TRUE(ack); EXPECT_FALSE(ack->observation);
}
TEST(ConfirmationCodecTest, RejectsUnboundedUnknownDuplicateAndIncorrectTypes) {
    const auto good = encode_confirmation_request(request());
    EXPECT_FALSE(decode_confirmation_request(std::string(4097, ' ')));
    EXPECT_FALSE(decode_confirmation_request(std::string(12, '[') + "0" + std::string(12, ']')));
    EXPECT_FALSE(decode_confirmation_request("{\"version\":1," + good.substr(1)));
    const auto mutate = [&](const char* key, Json value) { auto x = Json::parse(good); x[key] = value; return decode_confirmation_request(x.dump()); };
    EXPECT_FALSE(mutate("version", true)); EXPECT_FALSE(mutate("sequence", 0)); EXPECT_FALSE(mutate("sequence", UINT64_MAX));
    EXPECT_FALSE(mutate("extra", true)); EXPECT_FALSE(mutate("method", "install")); EXPECT_FALSE(mutate("deadline_ms", 1101));
    EXPECT_FALSE(mutate("issued", {{"monotonic_ms", 100}, {"boottime_ms", 97}}));
    EXPECT_FALSE(mutate("session", std::string(32, '0'))); EXPECT_FALSE(mutate("operation", std::string(32, '1')));
}
TEST(ConfirmationCodecTest, RejectsUnsupportedReceiptAndBindingSemantics) {
    const auto good = Json::parse(encode_confirmation_response(response()));
    const auto mutate = [&](const char* key, Json value) { auto x = good; x["observation"][key] = value; return decode_confirmation_response(x.dump()); };
    EXPECT_FALSE(mutate("admitted", false)); EXPECT_FALSE(mutate("rollback_permitted", true));
    EXPECT_FALSE(mutate("phase", 0)); EXPECT_FALSE(mutate("phase", 4)); EXPECT_FALSE(mutate("phase", 3));
    EXPECT_FALSE(mutate("current_boot", std::string(32, '4'))); EXPECT_FALSE(mutate("max_attempts", 0));
    EXPECT_FALSE(mutate("sampled_ms", 99));
    auto x = good; x["observation"]["binding"]["slot"] = "../B"; EXPECT_FALSE(decode_confirmation_response(x.dump()));
    x = good; x["observation"]["policy"]["max_gap_ms"] = 2001; EXPECT_FALSE(decode_confirmation_response(x.dump()));
}
class NativeClock final : public UpdateClock {
public:
    std::optional<ClockPair> now() const noexcept override {
        if (fault == 1) { return {}; }
        const auto host = platform::linux::LinuxHostClock{}.sample(); if (!host) { return {}; }
        const auto offset = fault == 2 ? -10000 : 0;
        return ClockPair{host->monotonic_before_ns / 1000000 + offset,
            host->boottime_ns / 1000000 + offset + (fault == 3 ? 100 : 0)};
    }
    int fault{};
};
class ChannelFixture {
public:
    using Handler = std::function<void(int, const ConfirmationRequest&)>;
    explicit ChannelFixture(Handler handler) {
        if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets.data())) { throw std::runtime_error("socketpair"); }
        worker = std::jthread([this, handler](std::stop_token stop) {
            while (!stop.stop_requested()) {
                pollfd descriptor{sockets[0], POLLIN, 0};
                if (::poll(&descriptor, 1, 10) <= 0) { continue; }
                std::array<char, 4097> buffer{}; const auto count = ::recv(sockets[0], buffer.data(), buffer.size(), 0);
                if (count <= 0) { break; }
                const auto q = decode_confirmation_request({buffer.data(), static_cast<std::size_t>(count)});
                if (!q) { break; } handler(sockets[0], *q);
            }
        });
    }
    ~ChannelFixture() {
        worker.request_stop(); (void)::shutdown(sockets[0], SHUT_RDWR); (void)::shutdown(sockets[1], SHUT_RDWR);
        worker.join(); ::close(sockets[0]); ::close(sockets[1]);
    }
    static BackendObservation observed(const ConfirmationRequest& q) {
        auto out = observation(); out.binding.boot = q.boot; out.current_boot = q.boot;
        out.begin = q.issued; out.sampled_ms = q.issued.monotonic_ms; return out;
    }
    static void send(int fd, const ConfirmationResponse& r) {
        const auto body = encode_confirmation_response(r); (void)::send(fd, body.data(), body.size(), MSG_NOSIGNAL);
    }
    std::array<int, 2> sockets{};
    std::jthread worker;
};
UpdateWindow budget(const NativeClock& clock, std::int64_t duration = 500, std::stop_token stop = {}) {
    const auto now = clock.now().value(); return {clock, now, now.monotonic_ms + duration, 5, stop};
}
#define REQUIRE_ROOT() if (::geteuid() != 0 || ::getegid() != 0) { GTEST_SKIP() << "Root authority fixture required"; }
TEST(ConfirmationChannelTest, BindsContextAndDoesNotCreateReceiptFromAcceptedAck) {
    REQUIRE_ROOT(); NativeClock clock; std::optional<BackendObservation> admitted;
    ChannelFixture server([&](int fd, const ConfirmationRequest& q) {
        if (!admitted) { admitted = ChannelFixture::observed(q); }
        auto current = *admitted; current.sampled_ms = q.issued.monotonic_ms;
        ChannelFixture::send(fd, {q.session, q.sequence, q.method,
            q.method == ConfirmationMethod::inspect ? std::optional(current) : std::nullopt,
            q.method == ConfirmationMethod::confirm ? std::optional(BackendAction::accepted) : std::nullopt});
    });
    platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
    const auto initial = backend.inspect(budget(clock)); ASSERT_TRUE(initial.admitted);
    EXPECT_EQ(backend.confirm(initial.binding, {9}, budget(clock)), BackendAction::accepted);
    EXPECT_EQ(backend.inspect(budget(clock)).phase, BackendPhase::trial);
    EXPECT_EQ(backend.request_rollback(initial.binding, {9}, budget(clock)), BackendAction::rejected);
    EXPECT_TRUE(backend.available());
}
TEST(ConfirmationChannelTest, LateConfirmAckRequiresFreshInspectAndNeverRepeatsDispatch) {
    REQUIRE_ROOT(); NativeClock clock; std::optional<BackendObservation> admitted;
    std::binary_semaphore reply{0}; std::atomic<unsigned> confirms{};
    ChannelFixture server([&](int fd, const ConfirmationRequest& q) {
        if (!admitted) { admitted = ChannelFixture::observed(q); }
        if (q.method == ConfirmationMethod::confirm) {
            ++confirms; reply.acquire();
            ChannelFixture::send(fd, {q.session, q.sequence, q.method, {}, BackendAction::accepted});
        } else {
            auto current = *admitted; current.sampled_ms = q.issued.monotonic_ms;
            ChannelFixture::send(fd, {q.session, q.sequence, q.method, current, {}});
        }
    });
    platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
    const auto initial = backend.inspect(budget(clock)); ASSERT_TRUE(initial.admitted);
    const auto original = budget(clock, 50);
    EXPECT_EQ(backend.confirm(initial.binding, {9}, original), BackendAction::indeterminate);
    EXPECT_TRUE(backend.available());
    EXPECT_EQ(backend.confirm(initial.binding, {9}, budget(clock)), BackendAction::indeterminate);
    reply.release();
    const auto read = budget(clock);
    const auto fresh = backend.inspect(read);
    EXPECT_TRUE(fresh.admitted); EXPECT_EQ(fresh.phase, BackendPhase::trial);
    EXPECT_GE(fresh.sampled_ms, read.issued.monotonic_ms);
    EXPECT_TRUE(backend.available()); EXPECT_EQ(confirms.load(), 1U);
}
TEST(ConfirmationChannelTest, ReconciliationKeepsOnlyOneOutstandingFrameAndDiscardsOldObservations) {
    REQUIRE_ROOT(); NativeClock clock; std::optional<BackendObservation> admitted;
    std::binary_semaphore confirm_reply{0}, inspect_reply{0};
    std::atomic<unsigned> confirms{}, inspects{};
    ChannelFixture server([&](int fd, const ConfirmationRequest& q) {
        if (!admitted) { admitted = ChannelFixture::observed(q); }
        if (q.method == ConfirmationMethod::confirm) {
            ++confirms; confirm_reply.acquire();
            ChannelFixture::send(fd, {q.session, q.sequence, q.method, {}, BackendAction::accepted});
        } else {
            const auto count = ++inspects;
            auto current = *admitted; current.sampled_ms = q.issued.monotonic_ms;
            if (count > 1) { current.phase = BackendPhase::confirmed; current.operation = {9}; }
            if (count == 2) { inspect_reply.acquire(); }
            ChannelFixture::send(fd, {q.session, q.sequence, q.method, current, {}});
        }
    });
    platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
    const auto initial = backend.inspect(budget(clock)); ASSERT_TRUE(initial.admitted);
    EXPECT_EQ(backend.confirm(initial.binding, {9}, budget(clock, 50)), BackendAction::indeterminate);
    for (int i = 0; i < 2; ++i) {
        EXPECT_FALSE(backend.inspect(budget(clock, 30)).admitted); EXPECT_TRUE(backend.available());
    }
    EXPECT_EQ(inspects.load(), 1U); confirm_reply.release();
    EXPECT_FALSE(backend.inspect(budget(clock, 100)).admitted); EXPECT_TRUE(backend.available());
    EXPECT_EQ(inspects.load(), 2U);
    EXPECT_FALSE(backend.inspect(budget(clock, 30)).admitted); EXPECT_TRUE(backend.available());
    EXPECT_EQ(inspects.load(), 2U); inspect_reply.release();
    const auto read = budget(clock); const auto fresh = backend.inspect(read);
    EXPECT_EQ(fresh.phase, BackendPhase::confirmed); EXPECT_EQ(fresh.operation, Identity{9});
    EXPECT_GE(fresh.sampled_ms, read.issued.monotonic_ms);
    EXPECT_EQ(inspects.load(), 3U); EXPECT_EQ(confirms.load(), 1U); EXPECT_TRUE(backend.available());
}
TEST(ConfirmationChannelTest, LateFramesStillFenceWrongScopeAndDifferentRootSender) {
    REQUIRE_ROOT(); NativeClock clock;
    for (int fault = 0; fault < 4; ++fault) {
        std::optional<BackendObservation> admitted; std::binary_semaphore reply{0};
        ChannelFixture server([&](int fd, const ConfirmationRequest& q) {
            if (!admitted) { admitted = ChannelFixture::observed(q); }
            if (q.method == ConfirmationMethod::inspect) {
                auto current = *admitted; current.sampled_ms = q.issued.monotonic_ms;
                ChannelFixture::send(fd, {q.session, q.sequence, q.method, current, {}}); return;
            }
            reply.acquire();
            auto r = ConfirmationResponse{q.session, q.sequence, q.method, {}, BackendAction::accepted};
            if (fault == 0) { ++r.sequence; }
            if (fault == 1) { r.session[0] ^= 1; }
            if (fault == 2) { const auto body = std::string(5000, ' '); (void)::send(fd, body.data(), body.size(), MSG_NOSIGNAL); return; }
            if (fault == 3) {
                const auto body = encode_confirmation_response(r);
                const auto child = ::fork();
                if (!child) { (void)::send(fd, body.data(), body.size(), MSG_NOSIGNAL); ::_exit(0); }
                if (child > 0) { int status{}; (void)::waitpid(child, &status, 0); }
            } else { ChannelFixture::send(fd, r); }
        });
        platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
        const auto initial = backend.inspect(budget(clock)); ASSERT_TRUE(initial.admitted);
        EXPECT_EQ(backend.confirm(initial.binding, {9}, budget(clock, 50)), BackendAction::indeterminate);
        reply.release();
        EXPECT_FALSE(backend.inspect(budget(clock)).admitted) << fault; EXPECT_FALSE(backend.available()) << fault;
    }
}
TEST(ConfirmationChannelTest, ReconciliationDoesNotTreatCancellationOrBadClocksAsTimeout) {
    REQUIRE_ROOT();
    for (int fault = 0; fault < 4; ++fault) {
        NativeClock clock; std::optional<BackendObservation> admitted; std::binary_semaphore reply{0};
        ChannelFixture server([&](int fd, const ConfirmationRequest& q) {
            if (!admitted) { admitted = ChannelFixture::observed(q); }
            if (q.method == ConfirmationMethod::confirm) {
                reply.acquire(); ChannelFixture::send(fd, {q.session, q.sequence, q.method, {}, BackendAction::accepted});
            } else {
                auto current = *admitted; current.sampled_ms = q.issued.monotonic_ms;
                ChannelFixture::send(fd, {q.session, q.sequence, q.method, current, {}});
            }
        });
        platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
        const auto initial = backend.inspect(budget(clock)); ASSERT_TRUE(initial.admitted);
        EXPECT_EQ(backend.confirm(initial.binding, {9}, budget(clock, 50)), BackendAction::indeterminate);
        std::stop_source source; const auto read = budget(clock, 500, source.get_token());
        if (fault == 0) { source.request_stop(); } else { clock.fault = fault; }
        reply.release();
        EXPECT_FALSE(backend.inspect(read).admitted) << fault; EXPECT_FALSE(backend.available()) << fault;
    }
}
TEST(ConfirmationChannelTest, FencesBadScopeFramesAndChangedAdmission) {
    REQUIRE_ROOT(); NativeClock clock;
    for (int fault = 0; fault < 5; ++fault) {
        std::optional<BackendObservation> admitted; unsigned calls{};
        ChannelFixture server([&](int fd, const ConfirmationRequest& q) {
            if (!admitted) { admitted = ChannelFixture::observed(q); }
            auto current = *admitted; current.sampled_ms = q.issued.monotonic_ms;
            auto r = ConfirmationResponse{q.session, q.sequence, q.method, current, {}};
            if (++calls > 1) {
                if (fault == 0) { ++r.sequence; }
                if (fault == 1) { r.session[0] ^= 1; }
                if (fault == 2) { r.observation->binding.config[0] ^= 1; }
                if (fault == 3) { r.observation->sampled_ms = q.deadline_ms + 1; }
                if (fault == 4) { const auto body = std::string(5000, ' '); (void)::send(fd, body.data(), body.size(), MSG_NOSIGNAL); return; }
            }
            ChannelFixture::send(fd, r);
        });
        platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
        ASSERT_TRUE(backend.inspect(budget(clock)).admitted);
        EXPECT_FALSE(backend.inspect(budget(clock)).admitted) << fault; EXPECT_FALSE(backend.available());
    }
}
TEST(ConfirmationChannelTest, RejectsAndClosesInjectedDescriptors) {
    REQUIRE_ROOT(); NativeClock clock;
    ChannelFixture server([](int fd, const ConfirmationRequest& q) {
        const auto body = encode_confirmation_response({q.session, q.sequence, q.method, ChannelFixture::observed(q), {}});
        iovec bytes{const_cast<char*>(body.data()), body.size()};
        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> controls{};
        msghdr message{}; message.msg_iov = &bytes; message.msg_iovlen = 1; message.msg_control = controls.data(); message.msg_controllen = controls.size();
        auto* right = CMSG_FIRSTHDR(&message); right->cmsg_level = SOL_SOCKET; right->cmsg_type = SCM_RIGHTS; right->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(right), &fd, sizeof(fd)); (void)::sendmsg(fd, &message, MSG_NOSIGNAL);
    });
    platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
    const auto count = [] { return std::distance(std::filesystem::directory_iterator("/proc/self/fd"), std::filesystem::directory_iterator{}); };
    const auto before = count(); EXPECT_FALSE(backend.inspect(budget(clock)).admitted); EXPECT_FALSE(backend.available());
    EXPECT_LE(count(), before);
}
TEST(ConfirmationChannelTest, RejectsDifferentRootSenderSharingTheEndpoint) {
    REQUIRE_ROOT(); NativeClock clock;
    ChannelFixture server([](int fd, const ConfirmationRequest& q) {
        const auto body = encode_confirmation_response({q.session, q.sequence, q.method, ChannelFixture::observed(q), {}});
        const auto child = ::fork();
        if (!child) { (void)::send(fd, body.data(), body.size(), MSG_NOSIGNAL); ::_exit(0); }
        if (child > 0) { int status{}; (void)::waitpid(child, &status, 0); }
    });
    platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
    EXPECT_FALSE(backend.inspect(budget(clock)).admitted); EXPECT_FALSE(backend.available());
}
TEST(ConfirmationChannelTest, DeadlineAndCancellationFenceRatherThanReconnect) {
    REQUIRE_ROOT(); NativeClock clock;
    for (bool cancel : {false, true}) {
        ChannelFixture server([](int, const ConfirmationRequest&) {});
        platform::linux::ConfirmationChannelBackend backend(server.sockets[1], budget(clock));
        std::stop_source source;
        std::jthread canceller([&](std::stop_token) { if (cancel) { std::this_thread::sleep_for(20ms); source.request_stop(); } });
        const auto before = std::chrono::steady_clock::now();
        EXPECT_FALSE(backend.inspect(budget(clock, cancel ? 500 : 50, source.get_token())).admitted);
        EXPECT_LT(std::chrono::steady_clock::now() - before, 400ms); EXPECT_FALSE(backend.available());
        EXPECT_FALSE(backend.inspect(budget(clock)).admitted);
    }
}
TEST(ConfirmationChannelTest, RejectsNonSocketAndStreamEndpoints) {
    REQUIRE_ROOT(); NativeClock clock;
    EXPECT_THROW(platform::linux::ConfirmationChannelBackend(-1, budget(clock)), std::runtime_error);
    int pair[2]{}; ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair), 0);
    EXPECT_THROW(platform::linux::ConfirmationChannelBackend(pair[1], budget(clock)), std::runtime_error);
    ::close(pair[0]); ::close(pair[1]);
}
TEST(ConfirmationChannelTest, RejectsDeadRootCreatorAndLiveUnprivilegedCreator) {
    REQUIRE_ROOT(); NativeClock clock;
    for (bool unprivileged : {false, true}) {
        int control[2]{}; ASSERT_EQ(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, control), 0);
        const auto child = ::fork();
        if (!child) {
            ::close(control[0]);
            if (unprivileged && (::setgid(21005) || ::setuid(21005))) { ::_exit(2); }
            int channel[2]{}; if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel)) { ::_exit(3); }
            char byte = 'x'; iovec bytes{&byte, 1};
            alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> rights{};
            msghdr message{}; message.msg_iov = &bytes; message.msg_iovlen = 1;
            message.msg_control = rights.data(); message.msg_controllen = rights.size();
            auto* item = CMSG_FIRSTHDR(&message); item->cmsg_level = SOL_SOCKET; item->cmsg_type = SCM_RIGHTS; item->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(item), &channel[1], sizeof(int));
            if (::sendmsg(control[1], &message, MSG_NOSIGNAL) != 1) { ::_exit(4); }
            if (unprivileged) { (void)::recv(control[1], &byte, 1, 0); }
            ::_exit(0);
        }
        ::close(control[1]);
        if (child < 0) { ::close(control[0]); FAIL() << "fork failed"; }
        char byte{}; iovec bytes{&byte, 1};
        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> rights{};
        msghdr message{}; message.msg_iov = &bytes; message.msg_iovlen = 1;
        message.msg_control = rights.data(); message.msg_controllen = rights.size();
        const auto received = ::recvmsg(control[0], &message, MSG_CMSG_CLOEXEC);
        int fd{-1}, status{}; auto* item = CMSG_FIRSTHDR(&message);
        if (received == 1 && item && item->cmsg_level == SOL_SOCKET && item->cmsg_type == SCM_RIGHTS && item->cmsg_len == CMSG_LEN(sizeof(int))) { std::memcpy(&fd, CMSG_DATA(item), sizeof(fd)); }
        if (!unprivileged) { (void)::waitpid(child, &status, 0); }
        EXPECT_GE(fd, 0);
        if (fd >= 0) { EXPECT_THROW(platform::linux::ConfirmationChannelBackend(fd, budget(clock)), std::runtime_error); ::close(fd); }
        if (unprivileged) { (void)::send(control[0], &byte, 1, MSG_NOSIGNAL); (void)::waitpid(child, &status, 0); }
        ::close(control[0]); EXPECT_TRUE(WIFEXITED(status)); EXPECT_EQ(WEXITSTATUS(status), 0);
    }
}
}
}
