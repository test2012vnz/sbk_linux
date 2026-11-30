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
#include <fstream>
#include <future>
#include <iostream>
#include <latch>
#include <sstream>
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
        sub->set(zmq::sockopt::sndhwm, 2); sub->set(zmq::sockopt::rcvhwm, 2);
        transport::client_keys(*sub, client_options(std::move(name), std::move(pin)));
        sub->set(zmq::sockopt::subscribe, std::string_view(limits::status_prefix, sizeof(limits::status_prefix)));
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
    std::size_t rss_kib() {
        std::ifstream input("/proc/self/smaps_rollup");
        std::string line;
        while (std::getline(input, line)) {
            if (!line.starts_with("Rss:")) { continue; }
            std::istringstream fields(line);
            std::string label, unit;
            std::size_t value{};
            if (fields >> label >> value >> unit) { return value; }
        }
        throw std::runtime_error("status_pressure_rss_unavailable");
    }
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
TEST_F(IpcStatusTransport, LowMemoryProfileUsesQueryWithoutCreatingStatusEndpoint) {
    auto options = server_options();
    options.resource_profile = ResourceProfile::low_memory_256_mib;
    QueryServer server(std::move(options));
    server.start();
    start_runtime();
    EXPECT_FALSE(std::filesystem::exists(endpoint / "status.sock"));

    QueryClient required(client_options());
    ASSERT_TRUE(until([&] { return required.status_metrics().resync_failures > 0; }));
    EXPECT_FALSE(required.view().sample);
    required.stop();

    auto polling = client_options();
    polling.resource_profile = ResourceProfile::low_memory_256_mib;
    EXPECT_THROW(QueryClient{polling}, std::invalid_argument);
    polling.status_subscription = false;
    QueryClient client(std::move(polling));
    const auto snapshot = client.query(Query::snapshot, Steady::now() + 1s);
    ASSERT_TRUE(snapshot.successful());
    EXPECT_TRUE(std::holds_alternative<Snapshot>(snapshot.message->payload));
    EXPECT_EQ(server.metrics().published, 0U);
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
TEST_F(IpcStatusTransport, FullSizePubPressureAtEightAndThirtyTwoSubscribers) {
    for (unsigned principal = 0; principal < 8; ++principal) {
        const auto name = "p" + std::to_string(principal);
        try { create_lab_keypair(keys, name); }
        catch (const std::exception& error) { throw std::runtime_error("pressure_identity_" + name + ":" + error.what()); }
    }
    for (const auto& [connections, principal_count] : {std::pair{8U, 2U}, std::pair{32U, 8U}}) {
        ByteBudget ledger;
        ASSERT_TRUE(ledger.reserve(limits::reply_bytes));
        auto frame = std::make_unique<char[]>(limits::reply_bytes);
        auto context = transport::shared_context();
        platform::linux::IpcEndpoint path(endpoint);
        const auto options = server_options();
        std::vector<PeerPermission> allowed;
        allowed.reserve(principal_count);
        for (unsigned principal = 0; principal < principal_count; ++principal) {
            const auto name = "p" + std::to_string(principal);
            allowed.push_back({keys / (name + ".public"), name, true});
        }
        const auto peers = transport::permissions(allowed);
        transport::Zap zap(*context, peers, true);
        transport::ReadListeners listeners(*context, path, options);
        const auto baseline = fds();
        std::vector<std::unique_ptr<zmq::socket_t>> clients;
        clients.reserve(connections);
        const auto clients_per_principal = connections / principal_count;
        for (unsigned principal = 0; principal < principal_count; ++principal) {
            const auto name = "p" + std::to_string(principal);
            for (unsigned session = 0; session < clients_per_principal; ++session) {
                clients.push_back(subscriber(*context, name));
            }
        }
        ASSERT_EQ(clients.size(), connections);

        std::uint64_t sequence{};
        // PUB has no subscription acknowledgement. Send a bounded sequence while draining all
        // readers so the test only enters pressure after every authenticated SUB received data.
        std::vector<bool> warm_received(clients.size());
        ASSERT_TRUE(until([&] {
            auto event = status_event();
            event.header.sequence = ++sequence;
            const auto encoded = encode(event, Channel::status_feed);
            if (!encoded.successful()) { return false; }
            (void)listeners.status()->send(zmq::buffer(*encoded.value), zmq::send_flags::dontwait);
            for (std::size_t i = 0; i < clients.size(); ++i) {
                zmq::message_t received;
                while (clients[i]->recv(received, zmq::recv_flags::dontwait)) {
                    const auto decoded = decode({static_cast<const char*>(received.data()), received.size()}, Channel::status_feed);
                    if (decoded.successful()) { warm_received[i] = true; }
                }
            }
            std::this_thread::sleep_for(5ms);
            return std::all_of(warm_received.begin(), warm_received.end(), [](bool value) { return value; });
        }, 2s));

        constexpr std::size_t pressure_publications = 16;
        const auto pressure_sequence_start = sequence + 1;
        const auto slow_count = clients.size() - 1;
        std::size_t fast_received{}, publication_drops{}, publications_sent{};
        std::size_t peak_fds = fds();
        const auto rss_baseline_kib = rss_kib();
        auto rss_peak_kib = rss_baseline_kib;
        std::size_t slow_unread_messages{}, slow_min_messages = pressure_publications, slow_max_messages{};
        std::size_t unread_bytes{};
        for (std::size_t i = 0; i < pressure_publications; ++i) {
            auto event = status_event();
            event.header.sequence = ++sequence;
            const auto count = encode_into(event, Channel::status_feed, {frame.get(), limits::reply_bytes});
            ASSERT_TRUE(count.successful());
            const auto padding = limits::reply_bytes - *count.value - 5;
            const auto prefix = varint((100U << 3U) | 2U) + varint(padding);
            ASSERT_EQ(prefix.size(), 5U);
            std::memcpy(frame.get() + *count.value, prefix.data(), prefix.size());
            std::memset(frame.get() + *count.value + prefix.size(), 'x', padding);
            auto publication = transport::make_budgeted_message_copy(ledger, {frame.get(), limits::reply_bytes});
            if (!publication || !listeners.status()->send(std::move(*publication), zmq::send_flags::dontwait)) {
                ++publication_drops;
                continue;
            }
            ++publications_sent;
            ASSERT_TRUE(until([&] {
                zmq::message_t received;
                while (clients.front()->recv(received, zmq::recv_flags::dontwait)) {
                    const auto decoded = decode({static_cast<const char*>(received.data()), received.size()}, Channel::status_feed);
                    if (decoded.successful() && decoded.value->header.sequence &&
                        *decoded.value->header.sequence >= pressure_sequence_start) { ++fast_received; }
                }
                return fast_received >= publications_sent;
            }, 500ms));
            peak_fds = std::max(peak_fds, fds());
            rss_peak_kib = std::max(rss_peak_kib, rss_kib());
        }
        std::this_thread::sleep_for(20ms);
        for (std::size_t client = 1; client < clients.size(); ++client) {
            std::size_t pending{};
            zmq::message_t received;
            while (clients[client]->recv(received, zmq::recv_flags::dontwait)) { ++pending; }
            slow_unread_messages += pending;
            slow_min_messages = std::min(slow_min_messages, pending);
            slow_max_messages = std::max(slow_max_messages, pending);
        }
        unread_bytes = slow_unread_messages * limits::reply_bytes;
        EXPECT_EQ(fast_received, pressure_publications - publication_drops);
        EXPECT_GT(slow_min_messages, 0U);
        EXPECT_LE(slow_max_messages, pressure_publications);
        EXPECT_LE(ledger.peak(), encoded_budget_bytes);
        ASSERT_TRUE(until([&] { return ledger.used() == limits::reply_bytes; }, 2s));
        clients.clear();
        ASSERT_TRUE(until([&] { return fds() <= baseline + 1; }));
        std::cout << "[PUB_MAX_ROUTE_PRESSURE] {\"connections\":" << connections
            << ",\"principals\":" << principal_count << ",\"slow_subscribers\":" << slow_count
            << ",\"publications_attempted\":" << pressure_publications << ",\"publication_drops\":" << publication_drops
            << ",\"fast_received\":" << fast_received << ",\"slow_unread_messages\":" << slow_unread_messages
            << ",\"slow_unread_payload_bytes\":" << unread_bytes << ",\"slow_pending_min\":" << slow_min_messages
            << ",\"slow_pending_max\":" << slow_max_messages << ",\"encoded_peak_bytes\":" << ledger.peak()
            << ",\"fd_baseline\":" << baseline << ",\"fd_peak\":" << peak_fds
            << ",\"fd_final\":" << fds() << ",\"rss_baseline_kib\":" << rss_baseline_kib
            << ",\"rss_sampled_peak_kib\":" << rss_peak_kib
            << ",\"rss_sampled_delta_kib\":" << (rss_peak_kib - rss_baseline_kib) << "}\n";
        frame.reset();
        ledger.release(limits::reply_bytes);
        EXPECT_EQ(ledger.used(), 0U);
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
