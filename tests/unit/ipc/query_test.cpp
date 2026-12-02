#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/runtime/lab_runtime.hpp>
#include "internal.hpp"
#include "common.hpp"
#include "ipc/fixture.hpp"
#include <gtest/gtest.h>
#include <atomic>
#include <fstream>
#include <future>
#include <cstring>
#include <iostream>
#include <set>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace sbk::edge::ipc::test {
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;
class MutableClock final : public platform::linux::HostClockSource {
public:
    std::atomic<int> fault{0};
    std::atomic<std::int64_t> advance_ns{0};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        auto value = linux_clock.sample(); if (!value) { return {}; }
        const auto advance = advance_ns.load();
        value->monotonic_before_ns += advance;
        value->monotonic_after_ns += advance;
        value->boottime_ns += advance;
        switch (fault.load()) {
            case 1: value->boottime_ns += 100'000'000; break;
            case 2: ++value->namespace_inode; break;
            case 3: value->boot[0] ^= 1; break;
            case 4: return {};
            default: break;
        }
        return value;
    }
private: platform::linux::LinuxHostClock linux_clock;
};
class IpcQuery : public ::testing::Test {
protected:
    std::filesystem::path root, endpoint, keys;
    runtime::LabRuntime runtime;
    void SetUp() override {
        ::umask(0177); char path[] = "/tmp/sbk-query-XXXXXX"; const char* made = ::mkdtemp(path); ASSERT_NE(made, nullptr);
        root = made; endpoint = root / "rpc"; keys = root / "keys";
        ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
        ASSERT_TRUE(std::filesystem::create_directory(endpoint)); ASSERT_TRUE(std::filesystem::create_directory(keys));
        ASSERT_EQ(::chmod(endpoint.c_str(), 0700), 0); ASSERT_EQ(::chmod(keys.c_str(), 0700), 0);
        for (auto name : {"server", "allowed", "denied", "unknown", "wrong-server"}) { create_lab_keypair(keys, name); }
    }
    void TearDown() override {
        EXPECT_TRUE(runtime.stop());
        if (root.parent_path() == "/tmp" && root.filename().string().starts_with("sbk-query-")) { std::filesystem::remove_all(root); }
    }
    QueryServerOptions server_options() {
        QueryServerOptions options; options.endpoint_directory = endpoint; options.secret_key_file = keys / "server.secret";
        options.peers = {{keys / "allowed.public", "reader", true}, {keys / "denied.public", "denied", false}};
        options.runtime = {[this] { return runtime.view(); }, [this] { return runtime.diagnostics(); }}; return options;
    }
    QueryClientOptions client_options(std::string name = "allowed", std::string pin = "server") {
        return {endpoint, keys / (name + ".secret"), keys / (name + ".public"), keys / (pin + ".public"), {}};
    }
    void start_runtime() { ASSERT_TRUE(runtime.start(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-1rs485-1eth.hardware.json").successful()); }
    QueryResult query(QueryClient& client, Query operation = Query::service_status) { return client.query(operation, Steady::now() + 2s); }
    template<class Predicate> bool until(Predicate predicate, std::chrono::milliseconds timeout = 1500ms) {
        const auto end = Steady::now() + timeout;
        for (;;) {
            if (predicate()) { return true; }
            if (Steady::now() >= end) { return false; }
            std::this_thread::sleep_for(5ms);
        }
    }
};

TEST_F(IpcQuery, TelemetryReadsRequireDedicatedRoleAndFreshProjection) {
    create_lab_keypair(keys, "connector");
    auto options = server_options();
    options.peers.push_back({keys / "connector.public", "connector", false, true});
    options.resource_profile = ResourceProfile::low_memory_256_mib;
    std::atomic<std::shared_ptr<const TelemetrySnapshot>> current;
    options.runtime.telemetry = [&] { return current.load(); };
    QueryServer server(std::move(options));
    server.start();
    start_runtime();
    auto consumer = client_options("connector");
    consumer.require_telemetry = true;
    consumer.resource_profile = ResourceProfile::low_memory_256_mib;
    QueryClient connector(std::move(consumer));
    const auto expect_error = [](const QueryResult& outcome, ErrorCode code) {
        ASSERT_TRUE(outcome.successful());
        const auto* failure = std::get_if<ErrorPayload>(&outcome.message->payload);
        ASSERT_NE(failure, nullptr);
        EXPECT_EQ(failure->code, code);
    };
    expect_error(query(connector, Query::telemetry_snapshot), ErrorCode::view_unavailable);
    expect_error(query(connector, Query::service_status), ErrorCode::forbidden);

    auto status_reader = client_options();
    status_reader.require_telemetry = true;
    QueryClient unauthorized(std::move(status_reader));
    expect_error(query(unauthorized, Query::telemetry_snapshot), ErrorCode::unsupported_feature);

    TelemetrySnapshot sample{};
    const auto stamp = Steady::now();
    sample.capture = {{runtime.view()->registry().version().epoch, 1}, 1, stamp, 2s, 500ms};
    sample.fields[0] = {domain::PointQuality::good, 2.5F, stamp, stamp};
    current.store(std::make_shared<const TelemetrySnapshot>(sample));
    const auto response = query(connector, Query::telemetry_snapshot);
    ASSERT_TRUE(response.successful());
    ASSERT_TRUE(std::holds_alternative<TelemetrySnapshot>(response.message->payload));
    EXPECT_EQ(std::get<TelemetrySnapshot>(response.message->payload), sample);

    sample.capture.captured_at -= 3s;
    sample.fields[0].oldest_sample_at = sample.capture.captured_at;
    sample.fields[0].newest_sample_at = sample.capture.captured_at;
    current.store(std::make_shared<const TelemetrySnapshot>(sample));
    expect_error(query(connector, Query::telemetry_snapshot), ErrorCode::view_unavailable);
}
TEST_F(IpcQuery, TelemetryRequiresRunningRuntimeAndMatchingEpoch) {
    create_lab_keypair(keys, "connector");
    auto options = server_options();
    options.peers.push_back({keys / "connector.public", "connector", false, true});
    TelemetrySnapshot sample{};
    sample.capture = {{{uuid(7)}, 1}, 1, Steady::now(), 2s, 500ms};
    std::atomic<std::shared_ptr<const TelemetrySnapshot>> current;
    current.store(std::make_shared<const TelemetrySnapshot>(sample));
    options.runtime.telemetry = [&] { return current.load(); };
    QueryServer server(std::move(options));
    server.start();
    auto consumer = client_options("connector");
    consumer.require_telemetry = true;
    QueryClient connector(std::move(consumer));
    const auto unavailable = [&] {
        const auto response = query(connector, Query::telemetry_snapshot);
        ASSERT_TRUE(response.successful());
        const auto* error = std::get_if<ErrorPayload>(&response.message->payload);
        ASSERT_NE(error, nullptr);
        EXPECT_EQ(error->code, ErrorCode::view_unavailable);
    };
    unavailable();
    ASSERT_TRUE(runtime.start(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) /
        "configs/lab/lab-2rs485-2eth.hardware.json").successful());
    ASSERT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::degraded);
    unavailable();
    sample.capture.scope.runtime_epoch = runtime.view()->registry().version().epoch;
    current.store(std::make_shared<const TelemetrySnapshot>(sample));
    const auto response = query(connector, Query::telemetry_snapshot);
    ASSERT_TRUE(response.successful());
    ASSERT_TRUE(std::holds_alternative<TelemetrySnapshot>(response.message->payload));
    ASSERT_TRUE(runtime.stop());
    unavailable();
}
TEST(IpcByteBudget, CapacityAndControlReserveBeforeAllocation) {
    ByteBudget b; ASSERT_TRUE(b.reserve(limits::reply_bytes));
    for (unsigned i = 0; i < 6; ++i) { EXPECT_TRUE(b.reserve(limits::reply_bytes)); }
    EXPECT_FALSE(b.reserve(limits::reply_bytes)); EXPECT_TRUE(b.reserve(control_reserve_bytes, true));
    EXPECT_LE(b.peak(), encoded_budget_bytes); EXPECT_FALSE(b.reserve(encoded_budget_bytes));
    b.release(7 * limits::reply_bytes + control_reserve_bytes); EXPECT_EQ(b.used(), 0);
}
TEST(IpcByteBudget, SentMessageKeepsByteCreditUntilLastLibzmqReferenceCloses) {
    zmq::context_t context(1);
    zmq::socket_t sender(context, zmq::socket_type::push), receiver(context, zmq::socket_type::pull);
    sender.set(zmq::sockopt::linger, 0); receiver.set(zmq::sockopt::linger, 0);
    sender.set(zmq::sockopt::sndhwm, 16); receiver.set(zmq::sockopt::rcvhwm, 16);
    sender.bind("inproc://sbk-budgeted-message-lifetime");
    receiver.connect("inproc://sbk-budgeted-message-lifetime");

    ByteBudget budget;
    const std::vector<char> frame(limits::reply_bytes, 'q');
    std::size_t sent{};
    while (auto message = transport::make_budgeted_message_copy(budget, {frame.data(), frame.size()})) {
        ASSERT_TRUE(sender.send(std::move(*message), zmq::send_flags::dontwait));
        ++sent;
    }
    ASSERT_EQ(sent, 7U);
    EXPECT_EQ(budget.used(), sent * frame.size());
    EXPECT_LE(budget.peak(), encoded_budget_bytes - control_reserve_bytes);

    for (std::size_t i = 0; i < sent; ++i) {
        {
            zmq::message_t received;
            ASSERT_TRUE(receiver.recv(received, zmq::recv_flags::dontwait));
            EXPECT_EQ(received.size(), frame.size());
            EXPECT_EQ(budget.used(), (sent - i) * frame.size());
        }
        EXPECT_EQ(budget.used(), (sent - i - 1) * frame.size());
    }
    EXPECT_EQ(budget.used(), 0U);
}
TEST(IpcByteBudget, EncodeIntoAgreesAndDoesNotWriteShortOutput) {
    auto message = snapshot_reply(); const auto bytes = encode(message, Channel::rpc_reply); ASSERT_TRUE(bytes.successful());
    const auto count = encoded_size(message, Channel::rpc_reply); ASSERT_TRUE(count.successful()); EXPECT_EQ(*count.value, bytes.value->size());
    std::string out(*count.value, 'x'); ASSERT_TRUE(encode_into(message, Channel::rpc_reply, out).successful()); EXPECT_EQ(out, *bytes.value);
    std::string short_buffer(*count.value - 1, 'x'); EXPECT_FALSE(encode_into(message, Channel::rpc_reply, short_buffer).successful());
    EXPECT_EQ(short_buffer, std::string(*count.value - 1, 'x'));
}
TEST(IpcByteBudget, BorrowedSnapshotEncodingKeepsPerReplyHeaderAndReleasesCredit) {
    const auto cached = snapshot_reply();
    auto header = cached.header;
    header.request_id = uuid(12);
    ByteBudget ledger;
    FrameLimits frame_limits;
    frame_limits.reply_bytes = low_memory::regular_reply_bytes;
    {
        transport::Buffer frame(ledger, header, cached.payload, Channel::rpc_reply, frame_limits);
        ASSERT_TRUE(frame.data);
        EXPECT_EQ(ledger.used(), frame.size);
        const auto reply = decode({frame.data.get(), frame.size}, Channel::rpc_reply, frame_limits);
        ASSERT_TRUE(reply.successful());
        EXPECT_EQ(reply.value->header, header);
        EXPECT_EQ(reply.value->payload, cached.payload);
        EXPECT_NE(reply.value->header.request_id, cached.header.request_id);
    }
    EXPECT_EQ(ledger.used(), 0U);
    frame_limits.reply_bytes = 1;
    transport::Buffer too_small(ledger, header, cached.payload, Channel::rpc_reply, frame_limits);
    EXPECT_FALSE(too_small.data);
    EXPECT_EQ(ledger.used(), 0U);
}
TEST(IpcClockAdapter, TrustedClockAndLatchedFaults) {
    using Failure = transport::ClockFailure;
    const std::array reasons{Failure::discontinuity, Failure::identity, Failure::identity, Failure::sample_unavailable};
    for (int fault = 1; fault <= 4; ++fault) {
        auto source = std::make_shared<MutableClock>(); transport::Clock clock(source); ASSERT_TRUE(clock.check());
        source->fault = fault; EXPECT_FALSE(clock.check()); source->fault = 0; EXPECT_FALSE(clock.check()); EXPECT_TRUE(clock.failed());
        EXPECT_EQ(clock.failure(), reasons.at(static_cast<std::size_t>(fault - 1)));
    }
}
TEST(IpcClockAdapter, RetriesOnlyMissingOrOverwideSamplesWithinThreeAttempts) {
    using Failure = transport::ClockFailure;
    struct ScriptedClock final : platform::linux::HostClockSource {
        std::optional<platform::linux::HostClockSample> sample() const noexcept override {
            ++calls;
            if (calls <= missing) { return {}; }
            auto value = good;
            if (calls <= overwide) { value.monotonic_after_ns += limits::bracket_ns + 1; }
            return value;
        }
        platform::linux::HostClockSample good{{1}, 5, 6, 1'000'000, 1'000'001, 1'000'002};
        mutable unsigned calls{};
        unsigned missing{}, overwide{};
    };
    const auto source = std::make_shared<ScriptedClock>();
    transport::Clock clock(source);
    ASSERT_EQ(clock.check(), source->good.monotonic_after_ns);
    source->missing = 2;
    source->overwide = 3;
    EXPECT_EQ(clock.check(), source->good.monotonic_after_ns);
    EXPECT_EQ(source->calls, 4U);
    EXPECT_EQ(clock.failure(), Failure::none);
    source->overwide = 7;
    EXPECT_FALSE(clock.check());
    EXPECT_EQ(clock.failure(), Failure::bracket_too_wide);
    EXPECT_FALSE(clock.check());
    EXPECT_EQ(source->calls, 7U);

    const auto changed = std::make_shared<ScriptedClock>();
    transport::Clock fenced(changed);
    ASSERT_TRUE(fenced.check());
    ++changed->good.namespace_inode;
    changed->overwide = 2;
    EXPECT_FALSE(fenced.check());
    EXPECT_EQ(fenced.failure(), Failure::identity);
    EXPECT_EQ(changed->calls, 2U);
}
TEST_F(IpcQuery, NoViewThenImmutableSnapshotAndIndependentStop) {
    QueryServer server(server_options()); server.start(); QueryClient client(client_options());
    auto no_view = query(client, Query::snapshot); ASSERT_TRUE(no_view.successful());
    ASSERT_TRUE(std::holds_alternative<ErrorPayload>(no_view.message->payload)); EXPECT_EQ(std::get<ErrorPayload>(no_view.message->payload).code, ErrorCode::view_unavailable);
    start_runtime(); std::this_thread::sleep_for(210ms);
    auto first = query(client, Query::snapshot); ASSERT_TRUE(first.successful()); ASSERT_TRUE(std::holds_alternative<Snapshot>(first.message->payload));
    const auto& snapshot = std::get<Snapshot>(first.message->payload); EXPECT_TRUE(snapshot.provenance.simulated); EXPECT_FALSE(snapshot.provenance.ready_for_control);
    EXPECT_EQ(snapshot.resources.size(), runtime.view()->registry().entries().size());
    auto second = query(client, Query::snapshot); ASSERT_TRUE(second.successful()); ASSERT_TRUE(std::holds_alternative<Snapshot>(second.message->payload));
    EXPECT_EQ(second.message->header.sequence, first.message->header.sequence);
    server.stop(); EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
    const auto m = server.metrics(); EXPECT_TRUE(m.listener_closed); EXPECT_TRUE(m.zap_stopped); EXPECT_FALSE(m.failed);
    EXPECT_EQ(m.encoded_live, 0); EXPECT_LE(m.encoded_peak, encoded_budget_bytes);
}
TEST_F(IpcQuery, ClientBeforeServerWithinAbsoluteDeadline) {
    QueryClient client(client_options()); auto answer = std::async(std::launch::async, [&] { return query(client); });
    std::this_thread::sleep_for(120ms); QueryServer server(server_options()); server.start();
    const auto result = answer.get(); ASSERT_TRUE(result.successful()); EXPECT_TRUE(std::holds_alternative<ServiceStatus>(result.message->payload));
}
TEST_F(IpcQuery, SlowSnapshotCaptureRetriesAtNextCadence) {
    std::atomic<bool> capture_enabled{false};
    unsigned calls = 0;
    auto options = server_options();
    options.status_enabled = false;
    options.runtime.view = [&] {
        if (capture_enabled.load() && ++calls == 1) { std::this_thread::sleep_for(8ms); }
        return runtime.view();
    };
    QueryServer server(std::move(options)); server.start(); start_runtime(); QueryClient client(client_options());
    capture_enabled.store(true);
    const auto result = query(client, Query::snapshot);
    ASSERT_TRUE(result.successful());
    EXPECT_TRUE(std::holds_alternative<Snapshot>(result.message->payload));
    EXPECT_EQ(result.message->header.sequence, 2U);
    server.stop();
    EXPECT_EQ(calls, 2U);
    EXPECT_FALSE(server.metrics().clock_failed);
}
TEST_F(IpcQuery, SlowSnapshotCaptureWithShortDeadlineReturnsBusy) {
    auto options = server_options();
    options.status_enabled = false;
    options.runtime.view = [&] {
        std::this_thread::sleep_for(8ms);
        return runtime.view();
    };
    QueryServer server(std::move(options)); server.start(); start_runtime(); QueryClient client(client_options());
    ASSERT_TRUE(query(client).successful());
    const auto result = client.query(Query::snapshot, Steady::now() + 120ms);
    ASSERT_TRUE(result.successful());
    const auto* error = std::get_if<ErrorPayload>(&result.message->payload);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->code, ErrorCode::busy);
    server.stop();
    EXPECT_FALSE(server.metrics().clock_failed);
}
TEST_F(IpcQuery, UnknownKeyAndWrongPinCannotReceiveData) {
    QueryServer server(server_options()); server.start();
    for (const auto& options : {client_options("unknown"), client_options("allowed", "wrong-server")}) {
        QueryClient client(options); const auto result = client.query(Query::service_status, Steady::now() + 400ms); EXPECT_FALSE(result.successful());
    }
    EXPECT_EQ(server.metrics().received, 0);
    QueryClient allowed(client_options()); EXPECT_TRUE(query(allowed).successful());
}
TEST_F(IpcQuery, AuthenticatedKeyWithoutRoleIsForbidden) {
    QueryServer server(server_options()); server.start(); QueryClient client(client_options("denied"));
    const auto result = query(client); ASSERT_TRUE(result.successful()); ASSERT_TRUE(std::holds_alternative<ErrorPayload>(result.message->payload));
    EXPECT_EQ(std::get<ErrorPayload>(result.message->payload).code, ErrorCode::forbidden);
}
TEST_F(IpcQuery, ExclusiveLockCannotReplaceLiveEndpoint) {
    QueryServer first(server_options()); first.start(); QueryServer second(server_options()); EXPECT_THROW(second.start(), std::runtime_error);
    QueryClient client(client_options()); EXPECT_TRUE(query(client).successful());
}
TEST_F(IpcQuery, RefusesSymlinkAndRegularEndpointAndUnsafeKey) {
    { std::ofstream file(endpoint / "query.sock"); file << "do not unlink"; }
    { QueryServer server(server_options()); EXPECT_THROW(server.start(), std::runtime_error); }
    EXPECT_TRUE(std::filesystem::is_regular_file(endpoint / "query.sock")); std::filesystem::remove(endpoint / "query.sock");
    std::filesystem::create_symlink(keys / "allowed.public", endpoint / "query.sock");
    { QueryServer server(server_options()); EXPECT_THROW(server.start(), std::runtime_error); }
    EXPECT_THROW(QueryClient client(client_options()), std::runtime_error);
    EXPECT_TRUE(std::filesystem::is_symlink(endpoint / "query.sock")); std::filesystem::remove(endpoint / "query.sock");
    ASSERT_EQ(::chmod((keys / "server.secret").c_str(), 0644), 0);
    QueryServer server(server_options()); EXPECT_THROW(server.start(), std::runtime_error);
}
TEST_F(IpcQuery, RefusesLateBaselineAndUnsafeDirectory) {
    start_runtime(); QueryServer late(server_options()); EXPECT_THROW(late.start(), std::runtime_error);
    ASSERT_EQ(::chmod(endpoint.c_str(), 0755), 0); EXPECT_THROW(QueryClient client(client_options()), std::runtime_error);
}
TEST_F(IpcQuery, GroupEndpointKeepsPrivateKeysAndRejectsWritableDirectory) {
    ASSERT_EQ(::chmod(endpoint.c_str(), 0750), 0);
    QueryServer server(server_options()); server.start();
    struct stat state{};
    ASSERT_EQ(::stat((endpoint / "query.sock").c_str(), &state), 0);
    EXPECT_EQ(state.st_mode & 07777U, 0660U);
    QueryClient client(client_options()); EXPECT_TRUE(query(client).successful());
    ASSERT_EQ(::chmod(endpoint.c_str(), 0770), 0);
    EXPECT_THROW(QueryClient invalid(client_options()), std::runtime_error);
    ASSERT_EQ(::chmod(endpoint.c_str(), 0750), 0);
    ASSERT_EQ(::chmod((keys / "allowed.secret").c_str(), 0640), 0);
    EXPECT_THROW(QueryClient invalid(client_options()), std::runtime_error);
}
TEST_F(IpcQuery, StopBeforeStartIsTerminalAndInvalidQueryDoesNotEnqueue) {
    QueryServer server(server_options()); server.stop(); EXPECT_THROW(server.start(), std::runtime_error);
    QueryClient client(client_options());
    EXPECT_EQ(client.query(static_cast<Query>(99), Steady::now() + 1s).failure, QueryFailure::invalid_request);
    EXPECT_EQ(client.query(Query::hello, Steady::now() + 1s).failure, QueryFailure::invalid_request);
    EXPECT_EQ(client.query(Query::snapshot, Steady::now() + 6s).failure, QueryFailure::invalid_request);
}
TEST_F(IpcQuery, InvalidExpectedViewIsNotBackpressureOrMailboxWork) {
    QueryServer server(server_options()); server.start(); QueryClient client(client_options());
    ViewIdentity invalid; invalid.generation = 1;
    EXPECT_EQ(client.query(Query::snapshot, Steady::now() + 400ms, invalid).failure, QueryFailure::invalid_request);
    invalid.epoch = uuid(9); invalid.generation = 0;
    EXPECT_EQ(client.query(Query::snapshot, Steady::now() + 400ms, invalid).failure, QueryFailure::invalid_request);
    EXPECT_EQ(server.metrics().received, 0);
    start_runtime(); std::this_thread::sleep_for(210ms); invalid.generation = 1;
    auto mismatch = client.query(Query::snapshot, Steady::now() + 1s, invalid); ASSERT_TRUE(mismatch.successful());
    ASSERT_TRUE(std::holds_alternative<ErrorPayload>(mismatch.message->payload));
    EXPECT_EQ(std::get<ErrorPayload>(mismatch.message->payload).code, ErrorCode::view_changed);
}
TEST_F(IpcQuery, RejectsUnsupportedServerOptionsBeforeBinding) {
    for (auto age : {limits::min_resource_max_age_ns - 1, limits::max_ttl_ns + 1}) {
        auto options = server_options(); options.resource_max_age_ns = age; QueryServer server(std::move(options));
        EXPECT_THROW(server.start(), std::runtime_error); EXPECT_FALSE(std::filesystem::exists(endpoint / "query.sock"));
    }
    for (const auto& id : {std::string{}, std::string(65, 'a'), std::string("bad build"), std::string("bad/id"), std::string("bad\n")}) {
        auto options = server_options(); options.build_id = id; QueryServer server(std::move(options));
        EXPECT_THROW(server.start(), std::runtime_error); EXPECT_FALSE(std::filesystem::exists(endpoint / "query.sock"));
    }
    for (auto age : {limits::min_resource_max_age_ns, limits::max_ttl_ns}) {
        auto options = server_options(); options.resource_max_age_ns = age; options.build_id = std::string(64, 'A');
        QueryServer server(std::move(options)); server.start(); QueryClient client(client_options());
        auto answer = query(client); ASSERT_TRUE(answer.successful()); EXPECT_TRUE(std::holds_alternative<ServiceStatus>(answer.message->payload));
    }
}
TEST_F(IpcQuery, PublicBaselineFeaturesNegotiateWithNativeServer) {
    QueryServer server(server_options()); server.start(); auto context = transport::shared_context();
    zmq::socket_t raw(*context, zmq::socket_type::dealer); transport::configure(raw, limits::reply_bytes);
    transport::client_keys(raw, client_options()); raw.set(zmq::sockopt::immediate, 1);
    raw.connect(platform::linux::query_endpoint_uri(endpoint)); transport::Clock clock({}); ASSERT_TRUE(clock.check());
    const auto client = transport::uuid();
    auto exchange = [&](Payload body, std::optional<Uuid> expected) {
        Header h; h.request_id = transport::uuid(); h.client_instance = client; h.expected_server = expected;
        h.host_boot = clock.boot(); h.clock = clock.identity(); h.sampled_ns = *clock.check(); h.deadline_ns = h.sampled_ns + 1'000'000'000;
        auto bytes = encode({h, std::move(body)}, Channel::rpc_request);
        if (!bytes.successful() || !until([&] { return raw.send(zmq::buffer(*bytes.value), zmq::send_flags::dontwait).has_value(); })) { throw std::runtime_error("fixture_send"); }
        zmq::message_t frame;
        if (!until([&] { return raw.recv(frame, zmq::recv_flags::dontwait).has_value(); })) { throw std::runtime_error("fixture_receive"); }
        auto decoded = decode({static_cast<const char*>(frame.data()), frame.size()}, Channel::rpc_reply);
        if (!decoded.successful()) { throw std::runtime_error("fixture_decode"); } return *decoded.value;
    };
    HelloRequest hello;
    for (const auto& feature : baseline_features()) { hello.supported_features.emplace_back(feature.id); hello.required_features.emplace_back(feature.id); }
    const auto selected = exchange(hello, {}); ASSERT_TRUE(std::holds_alternative<HelloReply>(selected.payload));
    EXPECT_FALSE(validate_selection(hello, std::get<HelloReply>(selected.payload), baseline_features()));
    EXPECT_EQ(std::get<HelloReply>(selected.payload).frame_limits.reply_bytes, limits::reply_bytes);
    const auto status = exchange(GetServiceStatus{}, selected.header.server_instance); EXPECT_TRUE(std::holds_alternative<ServiceStatus>(status.payload));
}
TEST_F(IpcQuery, LowMemoryProfileNegotiatesSmallerReplyAndLimitsSessions) {
    auto options = server_options();
    options.resource_profile = ResourceProfile::low_memory_256_mib;
    auto host_clock = std::make_shared<MutableClock>();
    options.clock = host_clock;
    QueryServer server(std::move(options));
    server.start();

    auto context = transport::shared_context();
    zmq::socket_t raw(*context, zmq::socket_type::dealer);
    transport::configure(raw, limits::reply_bytes);
    transport::client_keys(raw, client_options());
    raw.set(zmq::sockopt::immediate, 1);
    raw.connect(platform::linux::query_endpoint_uri(endpoint));
    transport::Clock clock(host_clock);
    const auto now = clock.check();
    ASSERT_TRUE(now);
    Header h;
    h.request_id = transport::uuid(); h.client_instance = transport::uuid();
    h.host_boot = clock.boot(); h.clock = clock.identity();
    h.sampled_ns = *now; h.deadline_ns = *now + 2'000'000'000;
    auto request = encode({h, transport::offer()}, Channel::rpc_request);
    ASSERT_TRUE(request.successful());
    ASSERT_TRUE(until([&] { return raw.send(zmq::buffer(*request.value), zmq::send_flags::dontwait).has_value(); }));
    zmq::message_t reply;
    ASSERT_TRUE(until([&] { return raw.recv(reply, zmq::recv_flags::dontwait).has_value(); }));
    const auto selected = decode({static_cast<const char*>(reply.data()), reply.size()}, Channel::rpc_reply);
    ASSERT_TRUE(selected.successful());
    ASSERT_TRUE(std::holds_alternative<HelloReply>(selected.value->payload));
    EXPECT_EQ(std::get<HelloReply>(selected.value->payload).frame_limits.reply_bytes, low_memory::regular_reply_bytes);

    QueryClient contender(client_options());
    const auto denied = query(contender);
    ASSERT_TRUE(denied.successful());
    ASSERT_TRUE(std::holds_alternative<ErrorPayload>(denied.message->payload));
    EXPECT_EQ(std::get<ErrorPayload>(denied.message->payload).code, ErrorCode::busy);
    contender.stop();
    raw.close();

    // A fresh pipe with the same identity may reconnect after the idle window.
    host_clock->advance_ns = limits::max_ttl_ns;
    zmq::socket_t replacement(*context, zmq::socket_type::dealer);
    transport::configure(replacement, limits::reply_bytes);
    transport::client_keys(replacement, client_options());
    replacement.set(zmq::sockopt::immediate, 1);
    replacement.connect(platform::linux::query_endpoint_uri(endpoint));
    const auto later = clock.check();
    ASSERT_TRUE(later);
    h.request_id = transport::uuid(); h.client_instance = transport::uuid();
    h.sampled_ns = *later;
    h.deadline_ns = *later + 2'000'000'000;
    request = encode({h, transport::offer()}, Channel::rpc_request);
    ASSERT_TRUE(request.successful());
    ASSERT_TRUE(until([&] { return replacement.send(zmq::buffer(*request.value), zmq::send_flags::dontwait).has_value(); }));
    ASSERT_TRUE(until([&] { return replacement.recv(reply, zmq::recv_flags::dontwait).has_value(); }));
    const auto reconnected = decode({static_cast<const char*>(reply.data()), reply.size()}, Channel::rpc_reply);
    ASSERT_TRUE(reconnected.successful());
    EXPECT_TRUE(std::holds_alternative<HelloReply>(reconnected.value->payload));
}
TEST_F(IpcQuery, ProjectionExceptionUnwindsAuthAndReportsCleanup) {
    std::atomic<bool> fault{false}; auto options = server_options();
    options.runtime.diagnostics = [&] {
        if (fault) { throw std::runtime_error("injected_local_projection_failure"); }
        return runtime.diagnostics();
    };
    QueryServer server(std::move(options)); server.start(); start_runtime();
    QueryClient client(client_options()); ASSERT_TRUE(query(client).successful());
    // Fault the projection after a verified Hello/session, rather than letting
    // a short first-handshake timeout pass without invoking the fault at all.
    fault = true; EXPECT_FALSE(client.query(Query::service_status, Steady::now() + 200ms).successful());
    ASSERT_TRUE(until([&] { return server.metrics().failed; }));
    EXPECT_TRUE(server.metrics().listener_closed); EXPECT_TRUE(server.metrics().zap_stopped);
    // Reported process total may still include the client's in-flight request.
    // Join both owners before asserting that all encoded leases were released.
    client.stop(); server.stop(); EXPECT_EQ(transport::process_budget().used(), 0);
    EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
}
TEST_F(IpcQuery, ClockFaultClosesIpcWithoutStoppingRuntime) {
    auto clock = std::make_shared<MutableClock>(); auto options = server_options(); options.clock = clock;
    QueryServer server(std::move(options)); server.start(); start_runtime(); clock->fault = 1;
    ASSERT_TRUE(until([&] { return server.metrics().zap_stopped; })); EXPECT_TRUE(server.metrics().clock_failed);
    EXPECT_TRUE(server.metrics().listener_closed); EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running);
}
TEST_F(IpcQuery, MailboxBoundedAndStopCancelsUnavailablePeer) {
    QueryClient client(client_options()); std::vector<std::future<QueryResult>> jobs;
    for (unsigned i = 0; i < 4; ++i) { jobs.push_back(std::async(std::launch::async, [&] { return client.query(Query::snapshot, Steady::now() + 4s); })); }
    std::this_thread::sleep_for(80ms); const auto overflow = client.query(Query::snapshot, Steady::now() + 1s);
    ASSERT_EQ(overflow.failure, QueryFailure::busy); const auto before = Steady::now(); client.stop(); EXPECT_LT(Steady::now() - before, 500ms);
    for (auto& job : jobs) { EXPECT_FALSE(job.get().successful()); }
}
TEST_F(IpcQuery, RestartRequiresFreshHelloAndNewInstance) {
    QueryServer first(server_options()); first.start(); QueryClient client(client_options());
    auto old = query(client); ASSERT_TRUE(old.successful()); first.stop();
    QueryServer second(server_options()); second.start();
    auto stale = query(client); EXPECT_FALSE(stale.successful());
    auto fresh = query(client); ASSERT_TRUE(fresh.successful()); EXPECT_NE(fresh.message->header.server_instance, old.message->header.server_instance);
}
TEST_F(IpcQuery, RawRequestsEnforceClockSessionAndRequiredFeatures) {
    QueryServer server(server_options()); server.start(); QueryClient client(client_options());
    auto known = query(client); ASSERT_TRUE(known.successful());
    auto context = transport::shared_context(); zmq::socket_t raw(*context, zmq::socket_type::dealer);
    transport::configure(raw, limits::reply_bytes); transport::client_keys(raw, client_options()); raw.set(zmq::sockopt::immediate, 1);
    raw.connect("ipc://" + (endpoint / "query.sock").string()); transport::Clock clock({}); ASSERT_TRUE(clock.check());
    auto send = [&](Payload payload, bool mismatch, std::optional<Uuid> expected) {
        Header h; h.request_id = transport::uuid(); h.client_instance = transport::uuid(); h.host_boot = clock.boot(); h.clock = clock.identity();
        if (mismatch) { ++*h.clock.namespace_inode; } h.sampled_ns = *clock.check(); h.deadline_ns = h.sampled_ns + 1'000'000'000; h.expected_server = expected;
        auto encoded = encode({h, std::move(payload)}, Channel::rpc_request); if (!encoded.successful()) { throw std::runtime_error("fixture_encode"); }
        if (!until([&] { return raw.send(zmq::buffer(*encoded.value), zmq::send_flags::dontwait).has_value(); })) { throw std::runtime_error("fixture_send"); }
        zmq::message_t frame;
        if (!until([&] { return raw.recv(frame, zmq::recv_flags::dontwait).has_value(); })) { throw std::runtime_error("fixture_receive"); }
        auto decoded = decode({static_cast<const char*>(frame.data()), frame.size()}, Channel::rpc_reply);
        if (!decoded.successful() || !std::holds_alternative<ErrorPayload>(decoded.value->payload)) { throw std::runtime_error("fixture_error"); }
        return std::get<ErrorPayload>(decoded.value->payload).code;
    };
    EXPECT_EQ(send(GetServiceStatus{}, false, known.message->header.server_instance), ErrorCode::bad_request);
    EXPECT_EQ(send(GetServiceStatus{}, true, known.message->header.server_instance), ErrorCode::clock_domain_mismatch);
    EXPECT_EQ(send(GetServiceStatus{}, false, transport::uuid()), ErrorCode::server_changed);
    HelloRequest hello; hello.supported_features = {"future.required"}; hello.required_features = hello.supported_features;
    EXPECT_EQ(send(hello, false, {}), ErrorCode::unsupported_feature);
    Header full_header; full_header.request_id = transport::uuid(); full_header.client_instance = transport::uuid();
    full_header.host_boot = clock.boot(); full_header.clock = clock.identity(); full_header.sampled_ns = *clock.check();
    full_header.deadline_ns = full_header.sampled_ns + 1'000'000'000;
    auto full = encode({full_header, HelloRequest{}}, Channel::rpc_request); ASSERT_TRUE(full.successful());
    const auto padding = limits::request_bytes - full.value->size() - 4;
    *full.value += block(100, std::string(padding, 'x')); ASSERT_EQ(full.value->size(), limits::request_bytes);
    ASSERT_TRUE(until([&] { return raw.send(zmq::buffer(*full.value), zmq::send_flags::dontwait).has_value(); }));
    zmq::message_t response; ASSERT_TRUE(until([&] { return raw.recv(response, zmq::recv_flags::dontwait).has_value(); }));
    const auto decoded = decode({static_cast<const char*>(response.data()), response.size()}, Channel::rpc_reply);
    ASSERT_TRUE(decoded.successful()); EXPECT_TRUE(std::holds_alternative<HelloReply>(decoded.value->payload));
}
TEST_F(IpcQuery, ExpiredQueuedRequestIsDiscardedAndStopStaysFinite) {
    QueryServer server(server_options()); server.start();
    auto context = transport::shared_context(); zmq::socket_t raw(*context, zmq::socket_type::dealer);
    transport::configure(raw, limits::reply_bytes); transport::client_keys(raw, client_options()); raw.set(zmq::sockopt::immediate, 1);
    raw.connect("ipc://" + (endpoint / "query.sock").string()); transport::Clock clock({}); const auto tick = clock.check(); ASSERT_TRUE(tick);
    Header h; h.request_id = transport::uuid(); h.client_instance = transport::uuid(); h.host_boot = clock.boot(); h.clock = clock.identity();
    h.sampled_ns = *tick; h.deadline_ns = *tick + 1'000'000;
    const auto bytes = encode({h, HelloRequest{}}, Channel::rpc_request); ASSERT_TRUE(bytes.successful()); std::this_thread::sleep_for(5ms);
    ASSERT_TRUE(until([&] { return raw.send(zmq::buffer(*bytes.value), zmq::send_flags::dontwait).has_value(); }));
    ASSERT_TRUE(until([&] { return server.metrics().expired >= 1; })); zmq::message_t frame; EXPECT_FALSE(raw.recv(frame, zmq::recv_flags::dontwait));
    const auto before = Steady::now(); server.stop(); EXPECT_LT(Steady::now() - before, 2s);
}
TEST_F(IpcQuery, ThirtyTwoPendingContextsAndPrincipalAdmission) {
    auto options = server_options(); options.peers.resize(1);
    for (unsigned i = 1; i < 8; ++i) {
        const auto name = "peer-" + std::to_string(i); create_lab_keypair(keys, name);
        options.peers.push_back({keys / (name + ".public"), name, true});
    }
    QueryServer server(std::move(options)); server.start(); QueryClient client(client_options());
    auto known = query(client); ASSERT_TRUE(known.successful());
    auto context = transport::shared_context(); std::vector<std::unique_ptr<zmq::socket_t>> raw;
    for (unsigned i = 0; i < 8; ++i) {
        auto socket = std::make_unique<zmq::socket_t>(*context, zmq::socket_type::dealer);
        transport::configure(*socket, limits::reply_bytes); socket->set(zmq::sockopt::immediate, 1);
        socket->set(zmq::sockopt::rcvhwm, 1);
        socket->set(zmq::sockopt::rcvbuf, 4096);
        transport::client_keys(*socket, client_options(i == 0 ? "allowed" : "peer-" + std::to_string(i)));
        socket->connect("ipc://" + (endpoint / "query.sock").string()); raw.push_back(std::move(socket));
    }
    transport::Clock clock({}); ASSERT_TRUE(clock.check());
    const auto send_pressure = [&](std::size_t principal_count) {
        auto sample = clock.check(); ASSERT_TRUE(sample);
        Header h; h.expected_server = known.message->header.server_instance;
        h.host_boot = clock.boot(); h.clock = clock.identity(); h.sampled_ns = *sample;
        h.deadline_ns = h.sampled_ns + 2'000'000'000;
        for (std::size_t peer = 0; peer < principal_count; ++peer) {
            h.client_instance = transport::uuid();
            for (unsigned request = 0; request < 8; ++request) {
                h.request_id = transport::uuid();
                const auto bytes = encode({h, GetServiceStatus{}}, Channel::rpc_request);
                ASSERT_TRUE(bytes.successful());
                if (!raw[peer]->send(zmq::buffer(*bytes.value), zmq::send_flags::dontwait)) { break; }
            }
        }
    };
    const auto expect_pressure = [&](std::size_t principal_count, std::size_t expected_pending) {
        const auto busy_before = server.metrics().busy;
        // The peers never drain replies. Wait for the server to observe pressure
        // while continuing bounded nonblocking sends through the real transport.
        const auto reached = until([&] {
            const auto stats = server.metrics();
            if (stats.pending_peak >= expected_pending && stats.busy > busy_before) { return true; }
            send_pressure(principal_count);
            return false;
        }, 2s);
        const auto stats = server.metrics();
        EXPECT_TRUE(reached) << "received=" << stats.received << " busy=" << stats.busy;
        EXPECT_EQ(stats.pending_peak, expected_pending);
        EXPECT_LE(stats.encoded_peak, encoded_budget_bytes);
        EXPECT_FALSE(stats.clock_failed || stats.failed);
    };
    expect_pressure(1, 4);
    expect_pressure(raw.size(), 32);
    server.stop(); EXPECT_EQ(server.metrics().encoded_live, 0);
}
TEST_F(IpcQuery, MalformedMultipartResetsServerAndKeepsRuntime) {
    QueryServer server(server_options()); server.start(); start_runtime();
    auto context = transport::shared_context(); zmq::socket_t raw(*context, zmq::socket_type::dealer);
    transport::configure(raw, limits::reply_bytes); transport::client_keys(raw, client_options()); raw.set(zmq::sockopt::immediate, 1);
    raw.connect("ipc://" + (endpoint / "query.sock").string());
    ASSERT_TRUE(until([&] { return raw.send(zmq::buffer("bad", 3), zmq::send_flags::dontwait | zmq::send_flags::sndmore).has_value(); }));
    for (unsigned i = 0; i < 10; ++i) { ASSERT_TRUE(raw.send(zmq::buffer("bad", 3), zmq::send_flags::dontwait | (i == 9 ? zmq::send_flags::none : zmq::send_flags::sndmore))); }
    ASSERT_TRUE(until([&] { return server.metrics().resets == 1; })); raw.close();
    EXPECT_EQ(runtime.lifecycle(), domain::RuntimeLifecycle::running); QueryClient client(client_options()); EXPECT_TRUE(query(client).successful());
    server.stop(); EXPECT_TRUE(server.metrics().listener_closed); EXPECT_TRUE(server.metrics().zap_stopped);
}
TEST_F(IpcQuery, FullSizeQueuePressureOneAndTwoPrincipals) {
    // Dedicated transport fixture: valid v1 reply plus one unknown metadata
    // field, exactly 256 KiB. No synthetic oversized Runtime inventory/API.
    for (const unsigned principal_count : {1U, 2U}) {
        ByteBudget ledger; ASSERT_TRUE(ledger.reserve(limits::reply_bytes)); ASSERT_TRUE(ledger.reserve(4096));
        auto message = service_reply(); auto base = encode(message, Channel::rpc_reply); ASSERT_TRUE(base.successful()); ASSERT_LT(base.value->capacity(), 4096);
        const auto padding_size = limits::reply_bytes - base.value->size() - 5;
        const auto prefix = varint((100U << 3U) | 2U) + varint(padding_size); ASSERT_EQ(prefix.size(), 5);
        auto frame = std::make_unique<char[]>(limits::reply_bytes);
        std::memcpy(frame.get(), base.value->data(), base.value->size());
        std::memcpy(frame.get() + base.value->size(), prefix.data(), prefix.size());
        std::memset(frame.get() + base.value->size() + prefix.size(), 'x', padding_size);
        ASSERT_TRUE(decode({frame.get(), limits::reply_bytes}, Channel::rpc_reply).successful());
        base.value.reset(); ledger.release(4096);
        auto context = transport::shared_context();
        platform::linux::IpcEndpoint path(endpoint);
        auto peers = transport::permissions({{keys / "allowed.public", "pressure-a", true}, {keys / "denied.public", "pressure-b", true}});
        transport::Zap zap(*context, peers);
        zmq::socket_t router(*context, zmq::socket_type::router), monitor(*context, zmq::socket_type::pair);
        transport::configure(router, limits::request_bytes); router.set(zmq::sockopt::router_mandatory, 1);
        transport::server_key(router, keys / "server.secret"); transport::configure(monitor, 4096);
        ASSERT_EQ(::zmq_socket_monitor(router.handle(), "inproc://pressure-monitor", ZMQ_EVENT_CLOSED), 0);
        monitor.connect("inproc://pressure-monitor"); path.before_bind(); router.bind(path.uri()); path.bound();
        struct CloseListener {
            zmq::socket_t& router; zmq::socket_t& monitor;
            ~CloseListener() {
                router.close(); const auto end = Steady::now() + 1s;
                while (Steady::now() < end) {
                    zmq::message_t event, address;
                    if (monitor.recv(event, zmq::recv_flags::dontwait)) {
                        if (!monitor.recv(address, zmq::recv_flags::dontwait)) { std::terminate(); }
                        std::uint16_t kind{}; if (event.size() >= 2) { std::memcpy(&kind, event.data(), 2); }
                        if (kind == ZMQ_EVENT_CLOSED) { return; }
                    }
                    std::this_thread::sleep_for(1ms);
                }
                std::terminate();
            }
        } close_listener{router, monitor};
        const auto fd_count = [] { std::size_t count = 0; for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) { ++count; } return count; };
        const auto baseline_fds = fd_count(); std::size_t peak_fds = baseline_fds;
        std::vector<std::unique_ptr<zmq::socket_t>> clients;
        for (unsigned i = 0; i < 8; ++i) {
            auto client = std::make_unique<zmq::socket_t>(*context, zmq::socket_type::dealer);
            transport::configure(*client, limits::reply_bytes); client->set(zmq::sockopt::immediate, 1);
            transport::client_keys(*client, client_options(principal_count == 2 && i % 2 ? "denied" : "allowed")); client->connect(path.uri());
            clients.push_back(std::move(client));
        }
        std::uint64_t queued = 0, blocked = 0; std::set<std::string> routes;
        const auto end = Steady::now() + 1200ms;
        while (Steady::now() < end) {
            for (auto& client : clients) { (void)client->send(zmq::buffer("pressure", 8), zmq::send_flags::dontwait); }
            for (unsigned batch = 0; batch < 64; ++batch) {
                zmq::message_t route, request;
                if (!router.recv(route, zmq::recv_flags::dontwait)) { break; }
                ASSERT_TRUE(router.recv(request, zmq::recv_flags::dontwait)); ASSERT_FALSE(request.more());
                ASSERT_NE(::zmq_msg_gets(request.handle(), "User-Id"), nullptr);
                routes.emplace(static_cast<const char*>(route.data()), route.size());
                if (!router.send(zmq::buffer(route.data(), route.size()), zmq::send_flags::dontwait | zmq::send_flags::sndmore)) { ++blocked; continue; }
                ASSERT_TRUE(router.send(zmq::buffer(frame.get(), limits::reply_bytes), zmq::send_flags::dontwait)); ++queued;
            }
            peak_fds = std::max(peak_fds, fd_count()); std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(routes.size(), 8); EXPECT_GE(queued, 8); EXPECT_GT(blocked, 0);
        clients.clear(); std::this_thread::sleep_for(150ms);
        const auto final_fds = fd_count(); rusage usage{}; ASSERT_EQ(::getrusage(RUSAGE_SELF, &usage), 0);
        EXPECT_LE(final_fds, baseline_fds + 1); EXPECT_LE(ledger.peak(), encoded_budget_bytes);
        std::cout << "[PRESSURE] {\"principals\":" << principal_count << ",\"connections\":8,\"frame_bytes\":" << limits::reply_bytes
            << ",\"queued\":" << queued << ",\"blocked\":" << blocked << ",\"encoded_peak\":" << ledger.peak()
            << ",\"baseline_fds\":" << baseline_fds << ",\"peak_fds\":" << peak_fds << ",\"final_fds\":" << final_fds
            << ",\"peak_rss_kib\":" << usage.ru_maxrss << "}\n";
        frame.reset(); ledger.release(limits::reply_bytes); EXPECT_EQ(ledger.used(), 0);
        // Corrupt multipart from an authenticated producer must close the
        // consumer owner after bounded drain, rather than reuse lost framing.
        QueryClient consumer(client_options()); auto response = std::async(std::launch::async, [&] { return query(consumer); });
        bool injected = false;
        ASSERT_TRUE(until([&] {
            zmq::message_t route, request;
            if (!router.recv(route, zmq::recv_flags::dontwait)) { return false; }
            if (!router.recv(request, zmq::recv_flags::dontwait)) { throw std::runtime_error("fixture_parts"); }
            if (!decode({static_cast<const char*>(request.data()), request.size()}, Channel::rpc_request).successful()) { return false; }
            if (!router.send(zmq::buffer(route.data(), route.size()), zmq::send_flags::dontwait | zmq::send_flags::sndmore)) { return false; }
            for (unsigned i = 0; i < 11; ++i) {
                if (!router.send(zmq::buffer("bad", 3), zmq::send_flags::dontwait | (i == 10 ? zmq::send_flags::none : zmq::send_flags::sndmore))) { throw std::runtime_error("fixture_fault_send"); }
            }
            injected = true; return true;
        }));
        EXPECT_TRUE(injected); EXPECT_EQ(response.get().failure, QueryFailure::protocol_error);
        EXPECT_TRUE(until([&] { return consumer.status_metrics().stopped; }));
        EXPECT_TRUE(consumer.status_metrics().failed);
        EXPECT_EQ(consumer.query(Query::snapshot, Steady::now() + 100ms).failure, QueryFailure::unavailable);
    }
}
}  // namespace sbk::edge::ipc::test
