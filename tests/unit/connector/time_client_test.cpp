#include "time_client.hpp"
#include "support/durable_test_support.hpp"
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <gtest/gtest.h>
#include <atomic>
#include <thread>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
namespace mc = ipc::manager_config;
using Clock = std::chrono::steady_clock;
enum class Fault { none, missing, wide, identity, suspend, invalid };
class FaultClock final : public platform::linux::HostClockSource {
public:
    std::atomic<Fault> fault{Fault::none};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        const auto mode = fault.load();
        if (mode == Fault::missing) { return {}; }
        auto value = native_.sample();
        if (!value) { return value; }
        switch (mode) {
        case Fault::wide: value->monotonic_before_ns = value->monotonic_after_ns - 2'000'000; break;
        case Fault::identity: ++value->namespace_inode; break;
        case Fault::suspend: value->boottime_ns += 50'000'000; break;
        case Fault::invalid: value->monotonic_after_ns = value->monotonic_before_ns - 1; break;
        default: break;
        }
        return value;
    }
private:
    platform::linux::LinuxHostClock native_;
};
class TimeHandler final : public mc::Handler {
public:
    std::atomic<bool> freeze{};
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload& payload) override {
        if (std::holds_alternative<mc::GetTimeStatus>(payload)) {
            if (!freeze.load() || current_.sequence == 0) {
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
                current_ = {"123456789abcdef0123456789abcdef0", 1, current_.sequence + 1,
                    time::State::synchronized, now, now + 1500, 1'788'393'600'000LL, true, false, false, true};
            }
            return mc::TimeStatus{current_};
        }
        if (const auto* query = std::get_if<mc::ArchiveCatalogQuery>(&payload)) {
            if (const auto* data = std::get_if<mc::ArchiveCatalogData>(&query->action)) {
                return mc::ArchiveCatalogReply{mc::ArchiveCatalogAck{data->producer, data->sequence}};
            }
        }
        return mc::Error{ipc::ErrorCode::unsupported_feature};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
private:
    time::Snapshot current_{};
};
class ConnectorTime : public ::testing::Test {
protected:
    file_test::TempRoot endpoint_, keys_, archive_;
    // Same protected Unix-socket creation policy as the existing IPC fixtures.
    struct PrivateUmask {
        mode_t previous{::umask(0177)};
        ~PrivateUmask() { ::umask(previous); }
    } private_umask_;
    std::shared_ptr<FaultClock> clock_ = std::make_shared<FaultClock>();
    std::shared_ptr<FaultClock> server_clock_ = std::make_shared<FaultClock>();
    std::shared_ptr<TimeHandler> handler_ = std::make_shared<TimeHandler>();
    std::unique_ptr<mc::Server> server_;
    std::unique_ptr<connector::TimeClient> client_;
    void SetUp() override {
        ipc::create_lab_keypair(keys_.path, "server"); ipc::create_lab_keypair(keys_.path, "consumer");
        mc::ServerOptions options{endpoint_.path, keys_.path / "server.secret",
            {{keys_.path / "consumer.public", "consumer", static_cast<unsigned>(mc::Role::time_reader) |
                static_cast<unsigned>(mc::Role::archive_publisher)}}, handler_, server_clock_, "time-test"};
        options.enable_time = true; options.enable_archive_catalog = true;
        server_ = std::make_unique<mc::Server>(std::move(options)); server_->start();
        client_ = std::make_unique<connector::TimeClient>(nlohmann::json{
            {"endpoint_directory", endpoint_.path.string()}, {"secret_key_file", (keys_.path / "consumer.secret").string()},
            {"public_key_file", (keys_.path / "consumer.public").string()}, {"server_key_file", (keys_.path / "server.public").string()}}, true, clock_);
        ASSERT_TRUE(until([&] { return client_->utc().has_value(); }));
    }
    template<class Predicate> bool until(Predicate ready, Clock::duration timeout = 3s) {
        const auto end = Clock::now() + timeout;
        do { client_->poll(); if (ready()) { return true; } std::this_thread::sleep_for(5ms); } while (Clock::now() < end);
        return false;
    }
    bool pending(Fault fault) {
        clock_->fault.store(fault);
        return until([&] { return client_->status()["restart_pending"] == true; });
    }
};
TEST_F(ConnectorTime, MissingSampleStartsNewSessionAndRequiresNewSequence) {
    const auto sequence = client_->view()->sequence;
    handler_->freeze.store(true);
    ASSERT_TRUE(pending(Fault::missing)); EXPECT_FALSE(client_->view());
    EXPECT_EQ(client_->status()["last_clock_failure"], "sample_unavailable");
    clock_->fault.store(Fault::none);
    ASSERT_TRUE(until([&] { const auto s = client_->status(); return s["session_restarts"] == 1 && s["reply_received"] == true && s["last_codec_error"].is_null(); }));
    EXPECT_EQ(client_->status()["sequence"], sequence); EXPECT_FALSE(client_->view()); EXPECT_FALSE(client_->utc());
    EXPECT_EQ(client_->status()["consecutive_restarts"], 1);
    handler_->freeze.store(false);
    ASSERT_TRUE(until([&] { return client_->utc().has_value(); }));
    EXPECT_GT(client_->view()->sequence, sequence); EXPECT_EQ(client_->status()["consecutive_restarts"], 0);
    EXPECT_EQ(server_->clock_failure(), ipc::ClockFailure::none);
}
TEST_F(ConnectorTime, OverwideSampleRecoversWithoutWideningClockBracket) {
    ASSERT_TRUE(pending(Fault::wide)); EXPECT_FALSE(client_->view());
    EXPECT_EQ(client_->status()["last_clock_failure"], "bracket_too_wide");
    clock_->fault.store(Fault::none);
    ASSERT_TRUE(until([&] { return client_->utc().has_value(); }));
    EXPECT_EQ(client_->status()["session_restarts"], 1);
}
TEST_F(ConnectorTime, FatalFaultsDoNotRestartOrRestoreTrust) {
    clock_->fault.store(Fault::identity);
    ASSERT_TRUE(until([&] { return client_->status()["recovery_exhausted"] == true; }));
    EXPECT_EQ(client_->status()["last_clock_failure"], "identity");
    clock_->fault.store(Fault::none); client_->poll();
    EXPECT_EQ(client_->status()["session_restarts"], 0); EXPECT_FALSE(client_->utc()); EXPECT_FALSE(client_->view());
}
TEST_F(ConnectorTime, SuspendDuringTransientRecoveryCannotResetContinuityAnchor) {
    ASSERT_TRUE(pending(Fault::missing)); clock_->fault.store(Fault::suspend);
    ASSERT_TRUE(until([&] { return client_->status()["recovery_exhausted"] == true; }));
    EXPECT_EQ(client_->status()["last_clock_failure"], "discontinuity");
    EXPECT_FALSE(client_->utc()); EXPECT_FALSE(client_->view());
}
TEST_F(ConnectorTime, RetryBudgetAndBackoffAreBounded) {
    const auto begin = Clock::now(); clock_->fault.store(Fault::missing);
    ASSERT_TRUE(until([&] { return client_->status()["recovery_exhausted"] == true; }, 7s));
    EXPECT_EQ(client_->status()["session_restarts"], 4);
    EXPECT_GE(Clock::now() - begin, 3750ms);
    clock_->fault.store(Fault::none); client_->poll();
    EXPECT_FALSE(client_->utc()); EXPECT_FALSE(client_->status()["restart_pending"].get<bool>());
}
TEST_F(ConnectorTime, StopDuringBackoffDoesNotRecreateSession) {
    ASSERT_TRUE(pending(Fault::missing)); client_->stop(); client_->stop();
    clock_->fault.store(Fault::none); std::this_thread::sleep_for(300ms); client_->poll();
    EXPECT_EQ(client_->status()["session_restarts"], 0); EXPECT_FALSE(client_->view());
    EXPECT_EQ(client_->status()["restart_pending"], false);
}
TEST_F(ConnectorTime, ServerDiagnosticReportsOriginalLatchedCause) {
    EXPECT_EQ(server_->clock_failure(), ipc::ClockFailure::none);
    server_clock_->fault.store(Fault::missing);
    const auto end = Clock::now() + 2s;
    while (server_->clock_failure() == ipc::ClockFailure::none && Clock::now() < end) { std::this_thread::sleep_for(5ms); }
    EXPECT_EQ(server_->clock_failure(), ipc::ClockFailure::sample_unavailable);
    server_clock_->fault.store(Fault::none);
    EXPECT_EQ(server_->clock_failure(), ipc::ClockFailure::sample_unavailable);
}
TEST_F(ConnectorTime, AttachedPublisherUsesSameWorkerAcrossRecoveryThenDetaches) {
    iec104::EvnArchiveWorker::Config options{archive_.path / "archive.db", {{1, 2, 3}, 4660}, {32, 64},
        [] { return std::optional<std::uint64_t>{1'788'393'600'000ULL}; }, 864'000'000, 420};
    options.catalog_producer.back() = 4;
    iec104::EvnArchiveWorker worker(options);
    ASSERT_EQ(worker.report().faults, 0U);
    client_->attach_archive(worker, {9});
    struct Detach { connector::TimeClient& client; ~Detach() { client.detach_archive(); } } detach{*client_};
    ASSERT_TRUE(until([&] { return client_->archive_status()["published_sequence"].get<std::uint64_t>() > 0; }));
    ASSERT_TRUE(pending(Fault::missing)); clock_->fault.store(Fault::none);
    ASSERT_TRUE(until([&] { return client_->utc().has_value() && client_->archive_status()["published_sequence"].get<std::uint64_t>() > 0; }));
    EXPECT_EQ(client_->status()["session_restarts"], 1); EXPECT_EQ(worker.report().faults, 0U);
    client_->detach_archive(); EXPECT_FALSE(client_->archive_pending());
}
TEST(TimeClock, InvalidSampleAndIdentityRemainLatched) {
    for (const auto fault : {Fault::invalid, Fault::identity, Fault::suspend}) {
        auto source = std::make_shared<FaultClock>(); connector::TimeClock clock(source);
        ASSERT_TRUE(clock.sample()); source->fault.store(fault); EXPECT_FALSE(clock.sample());
        const auto failure = clock.failure(); EXPECT_NE(failure, ipc::ClockFailure::none);
        source->fault.store(Fault::none); EXPECT_FALSE(clock.sample()); EXPECT_EQ(clock.failure(), failure);
    }
}
}
