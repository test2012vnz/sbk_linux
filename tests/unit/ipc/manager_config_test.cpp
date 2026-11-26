#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/consumer.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/codec.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/runtime/runtime_core.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <semaphore>
#include <thread>
#include <sys/stat.h>

namespace {
using namespace sbk::edge;
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;
ipc::Uuid id(std::uint8_t n) { ipc::Uuid value{}; value.back() = n; return value; }
ipc::Header header(ipc::MessageKind channel) {
    ipc::Header h;
    h.kind = channel; h.request_id = id(1); h.client_instance = id(2); h.host_boot = id(3);
    h.clock = {ipc::ClockMode::time_namespace, 5, 6};
    h.sampled_ns = 100; h.deadline_ns = 1000;
    if (channel == ipc::MessageKind::reply) { h.server_instance = id(4); }
    return h;
}
std::string encoded(const mc::Message& message) {
    const auto size = mc::encoded_size(message, message.header.kind);
    if (!size.value) { return {}; }
    std::string output(*size.value, '\0');
    if (!mc::encode_into(message, message.header.kind, output).successful()) { return {}; }
    return output;
}
TEST(ManagerConfigCodec, GoldenHelloDoesNotDispatchOnRuntimeRead) {
    mc::HelloRequest hello;
    hello.supported = {std::string(mc::features[0])}; hello.required = hello.supported;
    const mc::Message message{header(ipc::MessageKind::request), hello};
    const auto bytes = encoded(message); ASSERT_FALSE(bytes.empty());
    std::string hex;
    constexpr char digits[] = "0123456789abcdef";
    for (char c : bytes) {
        const auto b = static_cast<unsigned char>(c);
        hex.push_back(digits[b >> 4U]); hex.push_back(digits[b & 15U]);
    }
    const auto fixtures = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/ipc/manager_config/v1";
    EXPECT_EQ(hex + '\n', file_test::get(fixtures / "hello.hex"));
    EXPECT_FALSE(ipc::decode(bytes, ipc::Channel::rpc_request).successful());
    EXPECT_TRUE(mc::decode(bytes, ipc::MessageKind::request).successful());
    EXPECT_FALSE(mc::decode(bytes + "\x12\x01" "x", ipc::MessageKind::request).successful());
    EXPECT_FALSE(mc::decode(bytes + std::string("\x92\x03\x00", 3), ipc::MessageKind::request).successful());
    EXPECT_FALSE(mc::decode(bytes, ipc::MessageKind::request, {10, mc::reply_cap}).successful());
    const auto runtime = ipc::encode({header(ipc::MessageKind::request), ipc::HelloRequest{}}, ipc::Channel::rpc_request);
    ASSERT_TRUE(runtime.value);
    EXPECT_FALSE(mc::decode(*runtime.value, ipc::MessageKind::request).successful());
}
TEST(ManagerConfigCodec, ReceiptAndCloseRepliesMustMatchExactRequest) {
    auto request_header = header(ipc::MessageKind::request);
    auto reply_header = header(ipc::MessageKind::reply);
    request_header.expected_server = reply_header.server_instance;
    const mc::ParticipantSession session{id(5), id(6)};
    const mc::SubmitReceipt receipt{{session, id(7), {id(1), "local", id(2), 1, id(3)}, {9}, 2000}, 1, mc::Outcome::accepted};
    auto altered = receipt;
    altered.outcome = mc::Outcome::applied;
    EXPECT_TRUE(mc::correlates({request_header, receipt}, {reply_header, mc::ReceiptAck{receipt}}));
    EXPECT_FALSE(mc::correlates({request_header, receipt}, {reply_header, mc::ReceiptAck{altered}}));
    EXPECT_TRUE(mc::correlates({request_header, mc::CloseParticipant{session}}, {reply_header, mc::CloseAck{session}}));
    EXPECT_FALSE(mc::correlates({request_header, mc::CloseParticipant{session}}, {reply_header, mc::CloseAck{{id(5), id(7)}}}));
}
TEST(ManagerConfigCodec, DeliveryPayloadRequiresApplyingOwnerPhase) {
    const mc::Version version{id(1), "local", id(2), 1, id(3)};
    const mc::ParticipantSession session{id(4), id(5)};
    mc::Projection projection{{9}, {}, mc::Network{}};
    const auto digest = mc::projection_digest(projection);
    ASSERT_TRUE(digest.value);
    projection.digest = *digest.value;
    const auto reply = header(ipc::MessageKind::reply);
    mc::OwnerStatus owner{session.owner, 2, mc::Lifecycle::running, mc::Readiness::ready, version,
        mc::ApplyPhase::applying, mc::ResetPhase::idle};
    const mc::Delivery delivery{{session, id(6), version, *digest.value, 2000}, projection};
    auto bytes = encoded({reply, mc::ApplyDelivery{owner, delivery}});
    ASSERT_TRUE(mc::decode(bytes, reply.kind).successful());
    // OwnerStatus tags 6 and 7 are the adjacent apply and reset phase varints.
    const std::string phases{'\x30', static_cast<char>(owner.apply), '\x38', static_cast<char>(owner.reset)};
    const auto apply_at = bytes.find(phases);
    ASSERT_NE(apply_at, std::string::npos);
    ASSERT_EQ(bytes.find(phases, apply_at + phases.size()), std::string::npos);
    owner.apply = mc::ApplyPhase::failed;
    bytes[apply_at + 1] = static_cast<char>(owner.apply);
    EXPECT_FALSE(mc::decode(bytes, reply.kind).successful());
    EXPECT_FALSE(mc::encoded_size({reply, mc::ApplyDelivery{owner, delivery}}, reply.kind).successful());
    EXPECT_TRUE(mc::decode(encoded({reply, mc::ApplyDelivery{owner, {}}}), reply.kind).successful());
}
TEST(ManagerConfigCodec, RequiredFutureFeatureAndMinorCannotDowngrade) {
    auto hello = mc::HelloRequest{};
    hello.supported = {"manager.vpn.required.v1"};
    ASSERT_TRUE(mc::negotiate(hello, "test"));
    hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test"));
    hello.min_minor = hello.max_minor = 1; hello.required.clear();
    EXPECT_FALSE(mc::negotiate(hello, "test"));
}
TEST(ManagerConfigCodec, ProjectionCanonicalAcrossOrderAndInventoryBound) {
    for (const unsigned count : {0U, 1U, 2U, 4U, 64U}) {
        mc::Network network;
        std::vector<std::string> ports;
        for (unsigned i = 0; i < count; ++i) {
            ports.push_back("eth_" + std::to_string(i));
            network.ports.push_back({ports.back(), mc::EthernetRole::disabled, {}});
        }
        mc::Projection p{{9}, {}, network};
        const auto digest = mc::projection_digest(p); ASSERT_TRUE(digest.successful());
        p.digest = *digest.value;
        EXPECT_TRUE(mc::matches_inventory(p, p.hardware, ports));
        auto& reordered = std::get<mc::Network>(p.payload).ports;
        std::reverse(reordered.begin(), reordered.end());
        EXPECT_EQ(mc::projection_digest(p).value, digest.value);
        mc::Version current{id(1), "local", id(2), 1, id(3)};
        mc::OwnerStatus stamp{id(4), 2, mc::Lifecycle::running, mc::Readiness::ready, current, mc::ApplyPhase::pending, mc::ResetPhase::idle};
        auto bytes = encoded({header(ipc::MessageKind::reply), mc::Desired{stamp, p}});
        ASSERT_FALSE(bytes.empty());
        EXPECT_TRUE(mc::decode(bytes, ipc::MessageKind::reply).successful());
        if (count) {
            ports[0] = "wrong";
            EXPECT_FALSE(mc::matches_inventory(p, p.hardware, ports));
        }
    }
}
TEST(ManagerConfigCodec, CanonicalPresenceAndInvalidStaticGateway) {
    mc::Projection p{{9}, {}, mc::Site{{}, "X", {}}};
    const auto absent = mc::projection_digest(p);
    ASSERT_TRUE(absent.successful());
    std::get<mc::Site>(p.payload).description = "";
    EXPECT_NE(mc::projection_digest(p).value, absent.value);
    p.payload = mc::Network{{{"wan", mc::EthernetRole::wan, mc::StaticIpv4{"192.168.1.10", 24, "192.168.2.1", {}}}}};
    EXPECT_FALSE(mc::projection_digest(p).successful());
}
class StatusHandler final : public mc::Handler {
public:
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload&) override {
        return mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
};
class SiteHandler final : public mc::Handler {
public:
    SiteHandler() {
        const mc::Version version{id(1), "local", id(2), 1, id(3)};
        mc::OwnerStatus stamp{id(4), 2, mc::Lifecycle::running, mc::Readiness::ready, version, mc::ApplyPhase::pending, mc::ResetPhase::idle};
        mc::Projection projection{{9}, {}, mc::Site{{}, "Lab site", {}}};
        projection.digest = mc::projection_digest(projection).value.value();
        desired = {stamp, std::move(projection)};
    }
    std::atomic<std::uint64_t> revision{1};
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload& request) override {
        auto owner = desired.owner;
        owner.current->revision = revision.load();
        owner.revision = owner.current->revision + 1;
        if (std::holds_alternative<mc::GetOwnerStatus>(request)) { return owner; }
        if (std::holds_alternative<mc::GetDesired>(request)) { return mc::Desired{owner, desired.projection}; }
        return mc::Error{ipc::ErrorCode::unsupported_operation};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
private:
    mc::Desired desired;
};
class GetterClock final : public platform::linux::HostClockSource {
public:
    inline static thread_local bool pause_next{};
    mutable std::binary_semaphore captured{0};
    mutable std::binary_semaphore resume{0};
    std::atomic<bool> unavailable{};
    std::optional<platform::linux::HostClockSample> sample() const noexcept override {
        if (unavailable.load()) { return {}; }
        auto result = native_.sample();
        if (pause_next) {
            pause_next = false;
            captured.release();
            if (!resume.try_acquire_for(5s)) { return {}; }
        }
        return result;
    }
private:
    platform::linux::LinuxHostClock native_;
};
TEST(ManagerConfigTransport, GetterRetriesClockSampleOlderThanPublishedView) {
    file_test::TempRoot manager, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server");
    ipc::create_lab_keypair(keys.path, "observer");
    const auto roles = static_cast<unsigned>(mc::Role::status_reader) | static_cast<unsigned>(mc::Role::site_reader);
    const auto handler = std::make_shared<SiteHandler>();
    mc::Server server({manager.path, keys.path / "server.secret", {{keys.path / "observer.public", "observer", roles}}, handler, {}, "test"});
    server.start();
    auto clock = std::make_shared<GetterClock>();
    mc::ConfigConsumer consumer({{manager.path, keys.path / "observer.secret", keys.path / "observer.public",
        keys.path / "server.public", clock, {}}, mc::ProjectionKind::site, {9}, {}, {}});
    const auto wait_for = [&](std::uint64_t revision) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        do {
            auto value = consumer.view();
            if (value.lease && value.lease.view().owner.current->revision == revision) { return true; }
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    ASSERT_TRUE(wait_for(1));
    mc::ConsumerView result{mc::ConsumerState::disconnected, {}};
    std::jthread getter([&] {
        GetterClock::pause_next = true;
        result = consumer.view();
    });
    const bool captured = clock->captured.try_acquire_for(1s);
    handler->revision.store(2);
    const bool published = wait_for(2);
    clock->resume.release();
    getter.join();
    ASSERT_TRUE(captured && published);
    EXPECT_EQ(result.state, mc::ConsumerState::observing);
    ASSERT_TRUE(result.lease);
    EXPECT_EQ(result.lease.view().owner.current->revision, 2U);
    clock->unavailable.store(true);
    const auto failed = consumer.view();
    EXPECT_EQ(failed.state, mc::ConsumerState::desynced);
    EXPECT_FALSE(failed.lease);
    // The poller observes the latched fault on its next 750 ms cycle.
    std::this_thread::sleep_for(850ms);
    consumer.stop();
    consumer.stop();
    const auto stopped = consumer.view();
    EXPECT_EQ(stopped.state, mc::ConsumerState::stopped);
    EXPECT_FALSE(stopped.lease);
    EXPECT_EQ(result.lease.view().owner.current->revision, 2U);
}
TEST(ManagerConfigTransport, LeaseLimitSurvivesConsumerRecreationAndStop) {
    file_test::TempRoot manager, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server");
    ipc::create_lab_keypair(keys.path, "observer");
    const auto roles = static_cast<unsigned>(mc::Role::status_reader) | static_cast<unsigned>(mc::Role::site_reader);
    mc::Server server({manager.path, keys.path / "server.secret", {{keys.path / "observer.public", "observer", roles}},
        std::make_shared<SiteHandler>(), {}, "test"});
    server.start();
    mc::ConsumerOptions options{{manager.path, keys.path / "observer.secret", keys.path / "observer.public", keys.path / "server.public", {}, {}},
        mc::ProjectionKind::site, {9}, {}, std::make_shared<mc::ConsumerResources>()};
    const auto wait = [](mc::ConfigConsumer& consumer) {
        const auto stop = std::chrono::steady_clock::now() + 3s;
        auto view = consumer.view();
        while (view.state != mc::ConsumerState::observing && std::chrono::steady_clock::now() < stop) {
            std::this_thread::sleep_for(10ms);
            view = consumer.view();
        }
        return view;
    };
    std::array<mc::ConfigViewLease, 4> retained;
    {
        mc::ConfigConsumer consumer(options);
        retained.front() = std::move(wait(consumer).lease);
        ASSERT_TRUE(retained.front());
        for (auto& lease : std::span(retained).subspan(1)) { lease = std::move(consumer.view().lease); ASSERT_TRUE(lease); }
        EXPECT_FALSE(consumer.view().lease);
    }
    mc::ConfigConsumer replacement(options);
    const auto exhausted = wait(replacement);
    ASSERT_EQ(exhausted.state, mc::ConsumerState::observing);
    EXPECT_FALSE(exhausted.lease);
    retained.back() = {};
    EXPECT_TRUE(replacement.view().lease);
    replacement.stop();
    EXPECT_FALSE(replacement.view().lease);
    EXPECT_EQ(std::get<mc::Site>(retained.front().view().projection.payload).display_name, "Lab site");
}
TEST(ManagerConfigTransport, RuntimeAndManagerShareZapAndKeepDomainPermissionsThroughClose) {
    file_test::TempRoot manager, runtime_root, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server");
    ipc::create_lab_keypair(keys.path, "client");
    ipc::QueryServerOptions read;
    read.endpoint_directory = runtime_root.path; read.secret_key_file = keys.path / "server.secret";
    read.peers = {{keys.path / "client.public", "reader", true}};
    read.runtime = {[] { return std::shared_ptr<const platform::HardwareViewEnvelope>{}; }, [] { return runtime::RuntimeDiagnostics{}; }};
    ipc::QueryServer runtime_server(read);
    runtime_server.start();
    mc::Server server({manager.path, keys.path / "server.secret",
        {{keys.path / "client.public", "reader", static_cast<unsigned>(mc::Role::status_reader)}}, std::make_shared<StatusHandler>(), {}, "test"});
    server.start();
    const mc::ClientOptions manager_options{manager.path, keys.path / "client.secret", keys.path / "client.public", keys.path / "server.public", {}, {}};
    mc::Client client(manager_options);
    const auto denied = client.call(mc::GetDesired{mc::ProjectionKind::network, {}}, std::chrono::steady_clock::now() + 500ms);
    ASSERT_TRUE(denied.value); ASSERT_TRUE(std::holds_alternative<mc::Error>(denied.value->payload));
    EXPECT_EQ(std::get<mc::Error>(denied.value->payload).code, ipc::ErrorCode::forbidden);
    runtime_server.stop();
    mc::Client fresh(manager_options); // New authentication after the other domain has closed.
    const auto status = fresh.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 500ms);
    ASSERT_TRUE(status.value);
    EXPECT_TRUE(std::holds_alternative<mc::Unavailable>(status.value->payload));
}
}
