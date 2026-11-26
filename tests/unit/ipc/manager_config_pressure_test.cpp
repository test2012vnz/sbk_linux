#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/runtime/runtime_core.hpp>
#include "common.hpp"
#include "listeners.hpp"
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <iostream>
#include <set>
#include <sys/resource.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace mc = ipc::manager_config;
namespace transport = ipc::transport;
ipc::Uuid test_id(std::uint8_t value) {
    ipc::Uuid id{};
    id.front() = value;
    return id;
}
ipc::Header reply_header() {
    ipc::Header h;
    h.kind = ipc::MessageKind::reply;
    h.request_id = test_id(1); h.client_instance = test_id(2); h.server_instance = test_id(3); h.host_boot = test_id(4);
    h.clock = {ipc::ClockMode::time_namespace, 0, 1};
    h.deadline_ns = 100;
    return h;
}

class ManagerConfigPressure : public ::testing::Test {
protected:
    file_test::TempRoot manager_, runtime_, keys_;
    ipc::QueryClientOptions keys(std::string name, const std::filesystem::path& endpoint) const {
        return {endpoint, keys_.path / (name + ".secret"), keys_.path / (name + ".public"), keys_.path / "server.public", {}, false};
    }
    void SetUp() override {
        old_mask_ = ::umask(0177);
        for (const auto name : {"server", "slow", "live"}) { ipc::create_lab_keypair(keys_.path, name); }
    }
    void TearDown() override { ::umask(old_mask_); }
    zmq::socket_t dealer(zmq::context_t& context, const std::filesystem::path& endpoint,
                         std::size_t reply_bytes, std::string name) const {
        zmq::socket_t socket(context, zmq::socket_type::dealer);
        transport::configure(socket, static_cast<std::int64_t>(reply_bytes));
        socket.set(zmq::sockopt::immediate, 1);
        transport::client_keys(socket, keys(std::move(name), endpoint));
        socket.connect(platform::linux::query_endpoint_uri(endpoint));
        return socket;
    }
    template<class Predicate> static bool until(Predicate ready, Clock::duration timeout = 1500ms) {
        const auto end = Clock::now() + timeout;
        do {
            if (ready()) { return true; }
            std::this_thread::sleep_for(1ms);
        } while (Clock::now() < end);
        return false;
    }
private:
    mode_t old_mask_{};
};

std::string_view bytes(const zmq::message_t& message) {
    return {static_cast<const char*>(message.data()), message.size()};
}
std::size_t fds() {
    return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
                                                  std::filesystem::directory_iterator{}));
}
void pad_metadata(std::span<char> frame, std::size_t used) {
    // Tag 100 is optional metadata in both envelopes. The two frame sizes
    // here have three-byte length prefixes, plus two bytes for the tag.
    constexpr std::size_t prefix_size = 5;
    if (used > frame.size() || frame.size() - used < prefix_size) { throw std::runtime_error("pressure frame has no padding room"); }
    const auto append_varint = [](std::string& target, std::size_t value) {
        while (value > 127U) {
            target.push_back(static_cast<char>((value & 127U) | 128U));
            value >>= 7U;
        }
        target.push_back(static_cast<char>(value));
    };
    std::string prefix;
    append_varint(prefix, (100U << 3U) | 2U);
    append_varint(prefix, frame.size() - used - prefix_size);
    if (prefix.size() != prefix_size) { throw std::runtime_error("unexpected pressure frame prefix"); }
    auto tail = std::copy(prefix.begin(), prefix.end(), frame.begin() + static_cast<std::ptrdiff_t>(used));
    std::fill(tail, frame.end(), 'x');
}
struct CapLane {
    zmq::socket_t& router;
    std::span<char> frame;
    std::set<std::string> slow_routes;
    std::size_t sent{}, blocked{};
    void pump() {
        for (int i = 0; i < 8; ++i) {
            zmq::message_t route, request;
            if (!router.recv(route, zmq::recv_flags::dontwait)) { break; }
            if (!route.more() || !router.recv(request, zmq::recv_flags::dontwait) || request.more()) {
                throw std::runtime_error("pressure request framing");
            }
            const char* principal = ::zmq_msg_gets(request.handle(), "User-Id");
            const bool live = principal && std::string_view(principal) == "live" && bytes(request) == "live";
            if (!live && !(principal && std::string_view(principal) == "slow" && bytes(request) == "load")) {
                throw std::runtime_error("unexpected pressure principal");
            }
            if (!live) { slow_routes.emplace(bytes(route)); }
            if (!router.send(zmq::buffer(route.data(), route.size()), zmq::send_flags::dontwait | zmq::send_flags::sndmore)) {
                if (!live) { ++blocked; }
                continue;
            }
            const auto reply = live ? zmq::buffer("live", 4) : zmq::const_buffer(frame.data(), frame.size());
            if (!router.send(reply, zmq::send_flags::dontwait)) { throw std::runtime_error("pressure partial reply"); }
            if (!live) { ++sent; }
        }
    }
};

TEST_F(ManagerConfigPressure, BothFamiliesAtFrameCapWithSlowReadersAndSharedBudget) {
    auto& budget = transport::process_budget();
    ASSERT_EQ(budget.used(), 0U);
    const auto baseline = fds();
    std::size_t peak_fds = baseline, manager_blocked{}, runtime_blocked{};
    std::size_t manager_sent{}, runtime_sent{}, socket_workload_peak{};
    {
        auto context = transport::shared_context();
        platform::linux::IpcEndpoint manager_endpoint(manager_.path), runtime_endpoint(runtime_.path);
        const auto allowed = transport::permissions({{keys_.path / "slow.public", "slow", true}, {keys_.path / "live.public", "live", true}});
        transport::Zap runtime_auth(*context, allowed);
        transport::Zap manager_auth(*context, allowed, std::string_view(transport::manager_domain));
        ipc::QueryServerOptions runtime_options;
        runtime_options.secret_key_file = keys_.path / "server.secret";
        runtime_options.status_enabled = false;
        transport::ReadListeners runtime_listener(*context, runtime_endpoint, runtime_options);
        transport::ReadListeners manager_listener(*context, manager_endpoint, runtime_options.secret_key_file, transport::manager_domain);

        transport::Credit manager_frame(budget, mc::reply_cap), runtime_frame(budget, ipc::limits::reply_bytes);
        ASSERT_TRUE(manager_frame && runtime_frame);
        std::vector<char> manager_bytes(mc::reply_cap), runtime_bytes(ipc::limits::reply_bytes);
        const auto manager_size = mc::encode_into({reply_header(), mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}}},
                                                  ipc::MessageKind::reply, manager_bytes);
        const auto runtime_size = ipc::encode_into({reply_header(), ipc::ServiceStatus{}}, ipc::Channel::rpc_reply, runtime_bytes);
        ASSERT_TRUE(manager_size.successful() && runtime_size.successful());
        pad_metadata(manager_bytes, *manager_size.value);
        pad_metadata(runtime_bytes, *runtime_size.value);
        CapLane manager{manager_listener.query(), manager_bytes, {}}, runtime{runtime_listener.query(), runtime_bytes, {}};
        std::vector<zmq::socket_t> slow_manager, slow_runtime;
        for (unsigned i = 0; i < 4; ++i) {
            slow_manager.push_back(dealer(*context, manager_.path, mc::reply_cap, "slow"));
            slow_runtime.push_back(dealer(*context, runtime_.path, ipc::limits::reply_bytes, "slow"));
        }
        auto live_manager = dealer(*context, manager_.path, mc::reply_cap, "live");
        auto live_runtime = dealer(*context, runtime_.path, ipc::limits::reply_bytes, "live");
        const auto pump = [&] {
            for (auto& socket : slow_manager) { (void)socket.send(zmq::buffer("load", 4), zmq::send_flags::dontwait); }
            for (auto& socket : slow_runtime) { (void)socket.send(zmq::buffer("load", 4), zmq::send_flags::dontwait); }
            manager.pump(); runtime.pump();
            peak_fds = std::max(peak_fds, fds());
        };
        ASSERT_TRUE(until([&] {
            pump();
            return manager.slow_routes.size() == slow_manager.size() && runtime.slow_routes.size() == slow_runtime.size() &&
                manager.blocked && runtime.blocked;
        }, 3s));
        bool manager_alive{}, runtime_alive{};
        ASSERT_TRUE(until([&] {
            if (!manager_alive) { (void)live_manager.send(zmq::buffer("live", 4), zmq::send_flags::dontwait); }
            if (!runtime_alive) { (void)live_runtime.send(zmq::buffer("live", 4), zmq::send_flags::dontwait); }
            pump();
            zmq::message_t reply;
            if (live_manager.recv(reply, zmq::recv_flags::dontwait)) { manager_alive = bytes(reply) == "live"; }
            if (live_runtime.recv(reply, zmq::recv_flags::dontwait)) { runtime_alive = bytes(reply) == "live"; }
            return manager_alive && runtime_alive;
        }));
        {
            transport::Credit receive(budget, mc::reply_cap + ipc::limits::reply_bytes);
            ASSERT_TRUE(receive);
            zmq::message_t manager_reply, runtime_reply;
            ASSERT_TRUE(until([&] { return slow_manager.front().recv(manager_reply, zmq::recv_flags::dontwait).has_value(); }));
            ASSERT_TRUE(until([&] { return slow_runtime.front().recv(runtime_reply, zmq::recv_flags::dontwait).has_value(); }));
            EXPECT_EQ(manager_reply.size(), mc::reply_cap);
            EXPECT_EQ(runtime_reply.size(), ipc::limits::reply_bytes);
            EXPECT_TRUE(mc::decode(bytes(manager_reply), ipc::MessageKind::reply).successful());
            EXPECT_TRUE(ipc::decode(bytes(runtime_reply), ipc::Channel::rpc_reply).successful());
        }
        socket_workload_peak = budget.peak();
        const auto room = ipc::encoded_budget_bytes - ipc::control_reserve_bytes - budget.used();
        transport::Credit fill(budget, room), refused(budget, 1), control(budget, ipc::control_reserve_bytes, true);
        ASSERT_TRUE(fill);
        EXPECT_FALSE(refused);
        EXPECT_TRUE(control);
        EXPECT_EQ(budget.used(), ipc::encoded_budget_bytes);
        EXPECT_FALSE(transport::Credit(budget, 1, true));
        manager_sent = manager.sent; runtime_sent = runtime.sent;
        manager_blocked = manager.blocked; runtime_blocked = runtime.blocked;
    }
    EXPECT_EQ(budget.used(), 0U);
    EXPECT_LE(budget.peak(), ipc::encoded_budget_bytes);
    EXPECT_TRUE(until([&] { return fds() <= baseline; }));
    rusage usage{};
    ASSERT_EQ(::getrusage(RUSAGE_SELF, &usage), 0);
    std::cout << "[D4_CAP_PRESSURE] manager_bytes=" << mc::reply_cap << " runtime_bytes=" << ipc::limits::reply_bytes
              << " manager_sent=" << manager_sent << " runtime_sent=" << runtime_sent
              << " manager_blocked=" << manager_blocked << " runtime_blocked=" << runtime_blocked
              << " encoded_workload_peak=" << socket_workload_peak << " encoded_ceiling=" << budget.peak()
              << " baseline_fds=" << baseline << " peak_fds=" << peak_fds << " final_fds=" << fds()
              << " peak_rss_kib=" << usage.ru_maxrss << '\n';
}

class HeldProjection final : public mc::Handler {
public:
    HeldProjection() {
        desired.owner = {test_id(4), 2, mc::Lifecycle::running, mc::Readiness::ready,
            mc::Version{test_id(1), "local", test_id(2), 1, test_id(3)}, mc::ApplyPhase::pending, mc::ResetPhase::idle};
        mc::Network network;
        for (unsigned i = 0; i < 64; ++i) {
            auto port = std::string(61, 'p') + std::to_string(100 + i);
            auto host = "192.168." + std::to_string(100 + i) + ".20";
            network.ports.push_back({std::move(port), mc::EthernetRole::lan,
                mc::StaticIpv4{std::move(host), 24, {}, std::vector<std::string>{"8.8.8.8", "8.8.4.4", "1.1.1.1", "9.9.9.9"}}});
        }
        desired.projection = {{9}, {}, std::move(network)};
        desired.projection.digest = mc::projection_digest(desired.projection).value.value();
    }
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx, const mc::Payload& request) override {
        if (std::holds_alternative<mc::GetOwnerStatus>(request)) { return desired.owner; }
        if (std::holds_alternative<mc::GetDesired>(request)) {
            requests_.insert(ctx.request_id);
            pending_seen.store(requests_.size());
            if (release.load()) { return desired; }
        }
        return {};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
    std::atomic<std::size_t> pending_seen{};
    std::atomic<bool> release{};
private:
    mc::Desired desired;
    std::set<ipc::Uuid> requests_;
};

TEST_F(ManagerConfigPressure, PendingLimitKeepsIndependentManagerAndRuntimeStatusResponsive) {
    auto context = transport::shared_context();
    auto handler = std::make_shared<HeldProjection>();
    constexpr auto read = static_cast<unsigned>(mc::Role::status_reader);
    mc::Server manager({manager_.path, keys_.path / "server.secret",
        {{keys_.path / "slow.public", "slow", read | static_cast<unsigned>(mc::Role::network_owner)},
         {keys_.path / "live.public", "live", read}}, handler, {}, "queue-test"});
    ipc::QueryServer runtime({runtime_.path, keys_.path / "server.secret", {{keys_.path / "live.public", "live", true}},
        {[] { return std::shared_ptr<const platform::HardwareViewEnvelope>{}; }, [] { return runtime::RuntimeDiagnostics{}; }}, {}, "queue-test"});
    runtime.start(); manager.start();
    const auto live_keys = keys("live", manager_.path);
    mc::Client live({manager_.path, live_keys.secret_key_file, live_keys.public_key_file, live_keys.server_key_file, {}, {}});
    ipc::QueryClient runtime_client(keys("live", runtime_.path));
    auto slow = dealer(*context, manager_.path, mc::reply_cap, "slow");
    transport::Clock clock({});
    std::optional<ipc::Uuid> server;
    const auto send = [&](std::uint8_t request_id, mc::Payload payload) {
        const auto now = clock.check();
        if (!now) { return false; }
        ipc::Header h;
        h.request_id = test_id(request_id); h.client_instance = test_id(102);
        h.expected_server = server; h.host_boot = clock.boot(); h.clock = clock.identity();
        h.sampled_ns = *now; h.deadline_ns = *now + 4'000'000'000LL;
        std::array<char, mc::request_cap> frame{};
        const auto size = mc::encode_into({h, std::move(payload)}, ipc::MessageKind::request, frame);
        return size.successful() && slow.send(zmq::buffer(frame.data(), *size.value), zmq::send_flags::dontwait).has_value();
    };
    zmq::message_t received;
    const auto next_reply = [&] { return until([&] { return slow.recv(received, zmq::recv_flags::dontwait).has_value(); }); };
    mc::HelloRequest hello;
    hello.supported = {std::string(mc::features[0]), std::string(mc::features[2])};
    ASSERT_TRUE(until([&] { return send(1, hello); }));
    ASSERT_TRUE(next_reply());
    const auto offer = mc::decode(bytes(received), ipc::MessageKind::reply);
    ASSERT_TRUE(offer.value && std::holds_alternative<mc::HelloReply>(offer.value->payload));
    server = offer.value->header.server_instance;
    ASSERT_TRUE(server);
    for (std::uint8_t i = 2; i <= 5; ++i) {
        ASSERT_TRUE(until([&] { return send(i, mc::GetDesired{mc::ProjectionKind::network, {}}); }));
    }
    ASSERT_TRUE(until([&] { return handler->pending_seen.load() == 4; }));
    ASSERT_TRUE(until([&] { return send(6, mc::GetDesired{mc::ProjectionKind::network, {}}); }));
    ASSERT_TRUE(next_reply());
    const auto busy = mc::decode(bytes(received), ipc::MessageKind::reply);
    ASSERT_TRUE(busy.value && std::holds_alternative<mc::Error>(busy.value->payload));
    EXPECT_EQ(busy.value->header.request_id, test_id(6));
    EXPECT_EQ(std::get<mc::Error>(busy.value->payload).code, ipc::ErrorCode::busy);
    EXPECT_EQ(handler->pending_seen.load(), 4U);

    const auto manager_status = live.call(mc::GetOwnerStatus{}, Clock::now() + 500ms, true);
    ASSERT_TRUE(manager_status.value && std::holds_alternative<mc::OwnerStatus>(manager_status.value->payload));
    const auto runtime_status = runtime_client.query(ipc::Query::service_status, Clock::now() + 1s);
    ASSERT_TRUE(runtime_status.message && std::holds_alternative<ipc::ServiceStatus>(runtime_status.message->payload));
    handler->release.store(true);
    std::set<ipc::Uuid> replies;
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(next_reply());
        const auto desired = mc::decode(bytes(received), ipc::MessageKind::reply);
        ASSERT_TRUE(desired.value && desired.value->header.request_id && std::holds_alternative<mc::Desired>(desired.value->payload));
        EXPECT_GT(received.size(), 4096U);
        const auto& projection = std::get<mc::Desired>(desired.value->payload).projection;
        EXPECT_EQ(std::get<mc::Network>(projection.payload).ports.size(), 64U);
        replies.insert(*desired.value->header.request_id);
    }
    EXPECT_EQ(replies, (std::set{test_id(2), test_id(3), test_id(4), test_id(5)}));
    live.stop(); runtime_client.stop(); manager.stop(); runtime.stop();
    EXPECT_FALSE(runtime.metrics().failed);
    EXPECT_EQ(transport::process_budget().used(), 0U);
}
}
