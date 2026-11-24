#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/runtime/lab_runtime.hpp>
#include "common.hpp"
#include "listeners.hpp"
#include "ipc/fixture.hpp"
#include "scripted_feed.hpp"
#include <gtest/gtest.h>
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <latch>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::ipc::test {
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;
class StatusClock final : public platform::linux::HostClockSource {
public:
    std::atomic<bool> fault{false};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        auto value = native.sample(); if (value && fault) { value->boottime_ns += 100'000'000; } return value;
    }
private: platform::linux::LinuxHostClock native;
};
class IpcStatusTransport : public ::testing::Test {
protected:
    std::filesystem::path root, endpoint, keys; runtime::LabRuntime runtime;
    void SetUp() override {
        ::umask(0177); char path[] = "/tmp/sbk-status-XXXXXX"; const auto made = ::mkdtemp(path); ASSERT_NE(made, nullptr);
        root = made; ASSERT_EQ(::chmod(root.c_str(), 0700), 0); endpoint = root / "rpc"; keys = root / "keys";
        std::filesystem::create_directory(endpoint); std::filesystem::create_directory(keys);
        ASSERT_EQ(::chmod(endpoint.c_str(), 0700), 0); ASSERT_EQ(::chmod(keys.c_str(), 0700), 0);
        for (auto name : {"server", "allowed", "denied", "unknown", "wrong-server"}) { create_lab_keypair(keys, name); }
    }
    void TearDown() override {
        EXPECT_TRUE(runtime.stop());
        if (root.parent_path() == "/tmp" && root.filename().string().starts_with("sbk-status-")) { std::filesystem::remove_all(root); }
    }
    QueryServerOptions server_options() {
        QueryServerOptions o; o.endpoint_directory = endpoint; o.secret_key_file = keys / "server.secret";
        o.peers = {{keys / "allowed.public", "reader", true}, {keys / "denied.public", "no-role", false}};
        o.runtime = {[this] { return runtime.view(); }, [this] { return runtime.diagnostics(); }}; return o;
    }
    QueryClientOptions client_options(std::string name = "allowed", std::string pin = "server") {
        return {endpoint, keys / (name + ".secret"), keys / (name + ".public"), keys / (pin + ".public"), {}, true};
    }
    void start_runtime() { ASSERT_TRUE(runtime.start(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-1rs485-1eth.hardware.json").successful()); }
    template<class Predicate> bool until(Predicate predicate, std::chrono::milliseconds timeout = 3000ms) {
        const auto end = Steady::now() + timeout;
        for (;;) { if (predicate()) { return true; } if (Steady::now() >= end) { return false; } std::this_thread::sleep_for(5ms); }
    }
    std::unique_ptr<zmq::socket_t> subscriber(zmq::context_t& context, std::string name = "allowed", std::string pin = "server", zmq::socket_t* monitor = nullptr) {
        auto sub = std::make_unique<zmq::socket_t>(context, zmq::socket_type::sub); transport::configure(*sub, limits::reply_bytes);
        sub->set(zmq::sockopt::rcvhwm, 2); transport::client_keys(*sub, client_options(std::move(name), std::move(pin)));
        sub->set(zmq::sockopt::subscribe, "");
        if (monitor) {
            static std::atomic<unsigned> serial{0}; const auto address = "inproc://test.status.auth." + std::to_string(++serial);
            transport::configure(*monitor, 4096);
            if (::zmq_socket_monitor(sub->handle(), address.c_str(), ZMQ_EVENT_HANDSHAKE_FAILED_AUTH | ZMQ_EVENT_HANDSHAKE_FAILED_PROTOCOL |
                ZMQ_EVENT_HANDSHAKE_FAILED_NO_DETAIL | ZMQ_EVENT_DISCONNECTED)) { throw std::runtime_error("fixture_monitor"); }
            monitor->connect(address);
        }
        sub->connect(platform::linux::ipc_endpoint_uri(endpoint, platform::linux::IpcChannel::status)); return sub;
    }
    std::size_t fds() { std::size_t count = 0; for ([[maybe_unused]] const auto& item : std::filesystem::directory_iterator("/proc/self/fd")) { ++count; } return count; }
};
TEST_F(IpcStatusTransport, NoViewThenBootstrapAndLiveProgress) {
    QueryServer server(server_options()); server.start(); QueryClient client(client_options());
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::no_view; })); EXPECT_FALSE(client.view().sample);
    start_runtime(); ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; }));
    const auto first = client.view(); ASSERT_NE(first.sample, nullptr); const auto& data = std::get<Snapshot>(first.sample->payload);
    EXPECT_TRUE(data.provenance.simulated); EXPECT_FALSE(data.provenance.ready_for_control); EXPECT_TRUE(first.usable(data.resources.front().key));
    const auto sequence = first.sample->header.sequence;
    ASSERT_TRUE(until([&] { auto v = client.view(); return v.sample && v.sample->header.sequence > sequence; }));
    EXPECT_LE(client.status_metrics().buffered_events, 1); EXPECT_LE(client.status_metrics().encoded_peak, encoded_budget_bytes);
    server.stop(); ASSERT_TRUE(until([&] { return !client.view().sample; }));
    EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running); EXPECT_TRUE(server.metrics().listener_closed); EXPECT_TRUE(server.metrics().zap_stopped);
}
TEST_F(IpcStatusTransport, ConsumerBeforeServerAndLateConsumer) {
    QueryClient early(client_options()); EXPECT_FALSE(early.view().sample); std::this_thread::sleep_for(100ms);
    QueryServer server(server_options()); server.start(); start_runtime();
    ASSERT_TRUE(until([&] { return early.view().state == ConsumerState::synced; }));
    QueryClient late(client_options()); ASSERT_TRUE(until([&] { return late.view().state == ConsumerState::synced; }));
    ASSERT_TRUE(until([&] { return late.status_metrics().received_events > 0; })); EXPECT_GT(server.metrics().published, 0);
}
TEST_F(IpcStatusTransport, QueryOnlyPeerDoesNotAdvertiseSubscription) {
    auto options = server_options(); options.status_enabled = false; QueryServer server(std::move(options)); server.start();
    QueryClient required(client_options()); ASSERT_TRUE(until([&] { return required.status_metrics().resync_failures > 0; })); EXPECT_FALSE(required.view().sample);
    auto legacy_options = client_options(); legacy_options.status_subscription = false; QueryClient legacy(std::move(legacy_options));
    const auto reply = legacy.query(Query::service_status, Steady::now() + 1s); ASSERT_TRUE(reply.successful()); EXPECT_TRUE(std::holds_alternative<ServiceStatus>(reply.message->payload));
}
TEST_F(IpcStatusTransport, SmallerFeedBudgetCannotNegotiateRequiredSubscription) {
    QueryServer server(server_options()); server.start(); auto context = transport::shared_context();
    zmq::socket_t raw(*context, zmq::socket_type::dealer); transport::configure(raw, limits::reply_bytes);
    transport::client_keys(raw, client_options()); raw.set(zmq::sockopt::immediate, 1); raw.connect(platform::linux::query_endpoint_uri(endpoint));
    transport::Clock clock({}); const auto now = clock.check(); ASSERT_TRUE(now);
    Header header; header.request_id = transport::uuid(); header.client_instance = transport::uuid(); header.host_boot = clock.boot();
    header.clock = clock.identity(); header.sampled_ns = *now; header.deadline_ns = *now + 1'000'000'000;
    auto required = transport::offer(true, true); --required.frame_limits.status_bytes;
    const auto request = encode({header, required}, Channel::rpc_request); ASSERT_TRUE(request.successful());
    ASSERT_TRUE(until([&] { return raw.send(zmq::buffer(*request.value), zmq::send_flags::dontwait).has_value(); }));
    zmq::message_t frame; ASSERT_TRUE(until([&] { return raw.recv(frame, zmq::recv_flags::dontwait).has_value(); }));
    const auto decoded = decode({static_cast<const char*>(frame.data()), frame.size()}, Channel::rpc_reply); ASSERT_TRUE(decoded.successful());
    ASSERT_TRUE(std::holds_alternative<ErrorPayload>(decoded.value->payload)); EXPECT_EQ(std::get<ErrorPayload>(decoded.value->payload).code, ErrorCode::unsupported_feature);
}
TEST_F(IpcStatusTransport, PubRejectsUnknownKeyMissingRoleAndWrongPinBeforeDelivery) {
    QueryServer server(server_options()); server.start(); start_runtime(); auto context = transport::shared_context();
    auto allowed = subscriber(*context); zmq::message_t first;
    ASSERT_TRUE(until([&] { return allowed->recv(first, zmq::recv_flags::dontwait).has_value(); }));
    ASSERT_TRUE(decode({static_cast<const char*>(first.data()), first.size()}, Channel::status_feed).successful());
    for (auto pair : {std::pair{"unknown", "server"}, std::pair{"denied", "server"}, std::pair{"allowed", "wrong-server"}}) {
        zmq::socket_t monitor(*context, zmq::socket_type::pair); auto denied = subscriber(*context, pair.first, pair.second, &monitor);
        bool delivered = false, auth_denied = false, handshake_failed = false;
        EXPECT_TRUE(until([&] {
            zmq::message_t frame, event, address; if (denied->recv(frame, zmq::recv_flags::dontwait)) { delivered = true; }
            if (monitor.recv(event, zmq::recv_flags::dontwait)) {
                if (event.size() != 6 || !event.more() || !monitor.recv(address, zmq::recv_flags::dontwait) || address.more()) { throw std::runtime_error("fixture_monitor_frame"); }
                std::uint16_t kind{}; std::uint32_t value{}; std::memcpy(&kind, event.data(), 2); std::memcpy(&value, static_cast<const char*>(event.data()) + 2, 4);
                handshake_failed = true; auth_denied = auth_denied || (kind == ZMQ_EVENT_HANDSHAKE_FAILED_AUTH && value == 400);
            }
            return std::string_view(pair.second) == "wrong-server" ? handshake_failed : auth_denied;
        }, 1500ms));
        EXPECT_FALSE(delivered); zmq::message_t extra; EXPECT_FALSE(denied->recv(extra, zmq::recv_flags::dontwait));
    }
}
TEST_F(IpcStatusTransport, ClockFaultInvalidatesAtGetterAndOwnerStops) {
    QueryServer server(server_options()); server.start(); start_runtime(); auto clock = std::make_shared<StatusClock>();
    auto options = client_options(); options.clock = clock; QueryClient client(std::move(options));
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; })); clock->fault = true;
    EXPECT_FALSE(client.view().sample); ASSERT_TRUE(until([&] { return client.status_metrics().stopped; })); EXPECT_TRUE(client.status_metrics().clock_failed);
    EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
}
TEST_F(IpcStatusTransport, StopDuringUnavailableBootstrapIsFinite) {
    QueryClient client(client_options()); std::this_thread::sleep_for(20ms); const auto before = Steady::now(); client.stop();
    EXPECT_LT(Steady::now() - before, 1s); EXPECT_EQ(client.view().state, ConsumerState::disconnected); EXPECT_FALSE(client.view().sample);
}
TEST_F(IpcStatusTransport, ResetBothListenersKeepsAuthAndRuntimeOwnership) {
    QueryServer server(server_options()); server.start(); start_runtime(); QueryClient client(client_options());
    ASSERT_TRUE(until([&] { return client.view().sample != nullptr; })); const auto previous = client.view().sample->header.server_instance;
    const auto epoch = runtime.view()->registry().version().epoch;
    auto context = transport::shared_context(); zmq::socket_t raw(*context, zmq::socket_type::dealer);
    transport::configure(raw, limits::reply_bytes); transport::client_keys(raw, client_options()); raw.set(zmq::sockopt::immediate, 1);
    raw.connect(platform::linux::query_endpoint_uri(endpoint));
    ASSERT_TRUE(until([&] { return raw.send(zmq::buffer("bad", 3), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value(); }));
    for (unsigned i = 0; i < 10; ++i) { ASSERT_TRUE(raw.send(zmq::buffer("bad", 3), zmq::send_flags::dontwait | (i == 9 ? zmq::send_flags::none : zmq::send_flags::sndmore))); }
    ASSERT_TRUE(until([&] { return server.metrics().resets > 0; }));
    ASSERT_TRUE(until([&] { auto view = client.view(); return view.sample && view.sample->header.server_instance != previous; }));
    EXPECT_EQ(runtime.view()->registry().version().epoch, epoch); EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
}
TEST_F(IpcStatusTransport, AuthHandlerFaultClosesBothListenersBeforeZapStops) {
    QueryServer server(server_options()); server.start(); start_runtime(); auto context = transport::shared_context();
    auto allowed = subscriber(*context); zmq::message_t first;
    ASSERT_TRUE(until([&] { return allowed->recv(first, zmq::recv_flags::dontwait).has_value(); }));
    zmq::socket_t inject(*context, zmq::socket_type::req); transport::configure(inject, 4096); inject.connect(transport::zap_endpoint);
    for (unsigned i = 0; i < 8; ++i) { ASSERT_TRUE(inject.send(zmq::buffer("malformed", 9), zmq::send_flags::dontwait | (i == 7 ? zmq::send_flags::none : zmq::send_flags::sndmore))); }
    ASSERT_TRUE(until([&] { return server.metrics().zap_stopped; })); EXPECT_TRUE(server.metrics().failed); EXPECT_TRUE(server.metrics().listener_closed);
    EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
}
TEST_F(IpcStatusTransport, SubscriberChurnReleasesConnectionsAndKeepsBoundedCache) {
    QueryServer server(server_options()); server.start(); start_runtime(); const auto baseline = fds();
    for (unsigned run = 0; run < 3; ++run) {
        QueryClient client(client_options()); ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; }));
        EXPECT_LE(client.status_metrics().buffered_events, 1); std::this_thread::sleep_for(220ms);
    }
    ASSERT_TRUE(until([&] { return fds() <= baseline + 1; })); EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
}
TEST_F(IpcStatusTransport, GapAndPubSilenceNeedResyncEvenWhenRpcIsAlive) {
    ScriptedFeed producer(server_options()); QueryClient client(client_options());
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced && client.status_metrics().received_events > 0; }));
    producer.snapshots = false; producer.skip = 5;
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::desynced; })); EXPECT_FALSE(client.view().sample);
    EXPECT_LE(client.status_metrics().buffered_events, 1); producer.snapshots = true;
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; }, 4000ms));
    const auto before = client.status_metrics().resync_attempts; producer.publishing = false; std::this_thread::sleep_for(2200ms);
    EXPECT_EQ(client.view().state, ConsumerState::desynced); EXPECT_FALSE(client.view().sample); EXPECT_GT(client.status_metrics().resync_attempts, before);
    const auto reply = client.query(Query::service_status, Steady::now() + 500ms); ASSERT_TRUE(reply.successful());
    EXPECT_TRUE(std::holds_alternative<ServiceStatus>(reply.message->payload)); EXPECT_FALSE(client.view().sample);
    producer.publishing = true; ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; }, 4000ms)); EXPECT_FALSE(producer.failed());
}
TEST_F(IpcStatusTransport, PublicRpcBindingLossInvalidatesCurrentBeforeReturning) {
    for (auto fault : {ScriptedFeed::RpcFault::server_changed, ScriptedFeed::RpcFault::server_mismatch, ScriptedFeed::RpcFault::bad_request}) {
        ScriptedFeed producer(server_options()); QueryClient client(client_options());
        ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; })); producer.publishing = false;
        producer.rpc_fault = fault; const auto answer = client.query(Query::service_status, Steady::now() + 400ms);
        if (fault == ScriptedFeed::RpcFault::server_mismatch) { EXPECT_EQ(answer.failure, QueryFailure::unavailable); }
        else { ASSERT_TRUE(answer.successful()); EXPECT_TRUE(std::holds_alternative<ErrorPayload>(answer.message->payload)); }
        EXPECT_FALSE(client.view().sample); EXPECT_NE(client.view().state, ConsumerState::synced); EXPECT_FALSE(producer.failed());
    }
}
TEST_F(IpcStatusTransport, PublicNoViewInvalidatesButRequestLocalViewConflictDoesNot) {
    ScriptedFeed producer(server_options()); QueryClient client(client_options());
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; })); producer.publishing = false;
    producer.rpc_fault = ScriptedFeed::RpcFault::view_changed;
    auto expected = std::get<Snapshot>(client.view().sample->payload).view; ++expected.generation;
    auto answer = client.query(Query::snapshot, Steady::now() + 400ms, expected); ASSERT_TRUE(answer.successful());
    ASSERT_TRUE(std::holds_alternative<ErrorPayload>(answer.message->payload)); EXPECT_EQ(std::get<ErrorPayload>(answer.message->payload).code, ErrorCode::view_changed);
    EXPECT_EQ(client.view().state, ConsumerState::synced); EXPECT_NE(client.view().sample, nullptr);
    producer.rpc_fault = ScriptedFeed::RpcFault::view_unavailable;
    answer = client.query(Query::snapshot, Steady::now() + 400ms); ASSERT_TRUE(answer.successful());
    EXPECT_EQ(client.view().state, ConsumerState::no_view); EXPECT_FALSE(client.view().sample);
}
TEST_F(IpcStatusTransport, FatalPublicRpcFramingReportsFailedAndCleanStopDoesNot) {
    ScriptedFeed producer(server_options()); QueryClient client(client_options());
    ASSERT_TRUE(until([&] { return client.view().state == ConsumerState::synced; })); producer.publishing = false;
    producer.rpc_fault = ScriptedFeed::RpcFault::multipart;
    EXPECT_EQ(client.query(Query::service_status, Steady::now() + 400ms).failure, QueryFailure::protocol_error);
    ASSERT_TRUE(until([&] { return client.status_metrics().stopped; })); EXPECT_TRUE(client.status_metrics().failed); EXPECT_FALSE(client.view().sample);
    QueryClient clean(client_options()); clean.stop(); EXPECT_TRUE(clean.status_metrics().stopped); EXPECT_FALSE(clean.status_metrics().failed);
}
TEST_F(IpcStatusTransport, FullSizePubPressureAcrossEightSlowConnections) {
    for (unsigned principals : {1U, 2U}) {
        ByteBudget ledger; ASSERT_TRUE(ledger.reserve(limits::reply_bytes)); auto frame = std::make_unique<char[]>(limits::reply_bytes);
        auto context = transport::shared_context(); platform::linux::IpcEndpoint path(endpoint); auto options = server_options();
        auto peers = transport::permissions({{keys / "allowed.public", "p-a", true}, {keys / "denied.public", "p-b", true}});
        transport::Zap zap(*context, peers, true); transport::ReadListeners listeners(*context, path, options); const auto baseline = fds();
        std::vector<std::unique_ptr<zmq::socket_t>> clients;
        for (unsigned i = 0; i < 8; ++i) { clients.push_back(subscriber(*context, principals == 2 && i % 2 ? "denied" : "allowed")); }
        std::this_thread::sleep_for(150ms); std::size_t peak_fds = baseline; std::uint64_t sequence = 0;
        const auto end = Steady::now() + 1200ms;
        while (Steady::now() < end) {
            auto event = status_event(); event.header.sequence = ++sequence;
            const auto count = encode_into(event, Channel::status_feed, {frame.get(), limits::reply_bytes}); ASSERT_TRUE(count.successful());
            const auto padding = limits::reply_bytes - *count.value - 5;
            const auto prefix = varint((100U << 3U) | 2U) + varint(padding); ASSERT_EQ(prefix.size(), 5);
            std::memcpy(frame.get() + *count.value, prefix.data(), prefix.size()); std::memset(frame.get() + *count.value + prefix.size(), 'x', padding);
            ASSERT_TRUE(listeners.status()->send(zmq::buffer(frame.get(), limits::reply_bytes), zmq::send_flags::dontwait));
            peak_fds = std::max(peak_fds, fds()); std::this_thread::sleep_for(1ms);
        }
        {
            transport::Credit receive_credit(ledger, limits::reply_bytes, true); ASSERT_TRUE(receive_credit); zmq::message_t received;
            ASSERT_TRUE(until([&] { return clients.front()->recv(received, zmq::recv_flags::dontwait).has_value(); })); EXPECT_EQ(received.size(), limits::reply_bytes);
            EXPECT_TRUE(decode({static_cast<const char*>(received.data()), received.size()}, Channel::status_feed).successful());
        }
        clients.clear(); ASSERT_TRUE(until([&] { return fds() <= baseline + 1; }));
        rusage usage{}; ASSERT_EQ(::getrusage(RUSAGE_SELF, &usage), 0);
        std::cout << "[PUB_PRESSURE] {\"principals\":" << principals << ",\"connections\":8,\"frames_attempted\":" << sequence
            << ",\"frame_bytes\":" << limits::reply_bytes << ",\"encoded_peak\":" << ledger.peak() << ",\"baseline_fds\":" << baseline
            << ",\"peak_fds\":" << peak_fds << ",\"final_fds\":" << fds() << ",\"peak_rss_kib\":" << usage.ru_maxrss << "}\n";
        frame.reset(); ledger.release(limits::reply_bytes); EXPECT_EQ(ledger.used(), 0);
    }
}
TEST(IpcStatusBudget, ProcessQuotaIsSharedAcrossConcurrentOwners) {
    auto& budget = transport::process_budget(); ASSERT_EQ(budget.used(), 0);
    std::latch ready(4), release(1); std::atomic<unsigned> admitted{0}; std::vector<std::jthread> owners;
    constexpr std::size_t chunk = 512 * 1024;
    for (unsigned i = 0; i < 4; ++i) {
        owners.emplace_back([&] {
            const bool held = budget.reserve(chunk); if (held) { ++admitted; } ready.count_down(); release.wait();
            if (held) { budget.release(chunk); }
        });
    }
    ready.wait(); EXPECT_EQ(admitted, 3); EXPECT_EQ(budget.used(), 3 * chunk);
    const auto extra = chunk - control_reserve_bytes; const bool tail = budget.reserve(extra); EXPECT_TRUE(tail);
    EXPECT_FALSE(budget.reserve(1)); const bool control = budget.reserve(control_reserve_bytes, true); EXPECT_TRUE(control);
    EXPECT_FALSE(budget.reserve(1, true)); EXPECT_LE(budget.peak(), encoded_budget_bytes);
    if (control) { budget.release(control_reserve_bytes); } if (tail) { budget.release(extra); }
    release.count_down(); owners.clear(); EXPECT_EQ(budget.used(), 0);
}
}  // namespace sbk::edge::ipc::test
