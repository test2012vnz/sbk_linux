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
#include <future>
#include <semaphore>
#include <thread>
#include <openssl/crypto.h>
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
struct TestCredentialStorage {
    std::vector<std::byte> bytes{
        std::byte{'S'}, std::byte{'B'}, std::byte{'K'}, std::byte{'C'}, std::byte{0}, std::byte{1}, std::byte{0}, std::byte{3},
        std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xA1},
        std::byte{2}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xB2},
        std::byte{4}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xC3}};
    ~TestCredentialStorage() { OPENSSL_cleanse(bytes.data(), bytes.size()); }
};
class TestCredentialSource final : public mc::CredentialBundleSource {
public:
    explicit TestCredentialSource(bool full_bundle = false) {
        if (full_bundle) {
            const auto old_size = storage->bytes.size();
            const auto length_offset = old_size - 5; // u32 length immediately before the final one-byte entry
            const auto new_length = mc::credential_bundle_max_bytes - old_size + 1;
            for (unsigned i = 0; i < 4; ++i) {
                storage->bytes[length_offset + i] = static_cast<std::byte>((new_length >> ((3U - i) * 8U)) & 0xffU);
            }
            storage->bytes.resize(mc::credential_bundle_max_bytes, std::byte{0xC3});
        }
    }
    std::optional<mc::CredentialBundleMaterial> read(const mc::RequestContext&,
        const mc::CredentialBundleRequest& request) override {
        ++reads;
        if (request.generation != 7 || request.credential_ref != "local_key" || request.trust_ref != "remote_ca") { return {}; }
        return mc::CredentialBundleMaterial{request.generation, request.credential_ref, request.trust_ref,
            storage->bytes, storage};
    }
    std::atomic<unsigned> reads{};
private:
    std::shared_ptr<TestCredentialStorage> storage = std::make_shared<TestCredentialStorage>();
};
std::string encoded(const mc::Message& message) {
    const auto size = mc::encoded_size(message, message.header.kind);
    if (!size.value) { return {}; }
    std::string output(*size.value, '\0');
    if (!mc::encode_into(message, message.header.kind, output).successful()) { return {}; }
    return output;
}
TEST(ManagerConfigCodec, NetworkObservationIsOptInAndKeepsOnlyTypedBoundedData) {
    const mc::Version version{id(4), "local", id(5), 7, id(6)};
    ipc::ProfileHash hardware{};
    hardware.back() = 1;
    mc::NetworkObservation sample{version, hardware, 1, 95,
        {{"wan", mc::ObservedIpv4Address{192, 0, 2, 2}, 24, mc::ObservedIpv4Address{192, 0, 2, 1}, 900}},
        mc::ObservedNetworkDns{"wan", {{192, 0, 2, 53}}, 96}};
    auto request = header(ipc::MessageKind::request);
    request.expected_server = id(4);
    const auto reply = header(ipc::MessageKind::reply);
    const mc::ParticipantSession session{id(4), id(8)};
    const auto upload = encoded({request, mc::PublishNetworkObservation{session, sample}});
    ASSERT_FALSE(upload.empty());
    const auto decoded = mc::decode(upload, request.kind);
    ASSERT_TRUE(decoded.successful());
    EXPECT_EQ(std::get<mc::PublishNetworkObservation>(decoded.value->payload).snapshot, sample);
    EXPECT_FALSE(mc::decode(upload, reply.kind).successful());
    EXPECT_FALSE(encoded({request, mc::GetNetworkObservation{version}}).empty());
    EXPECT_FALSE(encoded({reply, mc::NetworkObservationAck{1}}).empty());
    EXPECT_TRUE(mc::correlates({request, mc::PublishNetworkObservation{session, sample}}, {reply, mc::NetworkObservationAck{1}}));
    EXPECT_FALSE(mc::correlates({request, mc::PublishNetworkObservation{session, sample}}, {reply, mc::NetworkObservationAck{2}}));
    EXPECT_TRUE(encoded({reply, mc::NetworkObservationView{sample, 94}}).empty());
    EXPECT_FALSE(encoded({reply, mc::NetworkObservationView{{}, 94}}).empty());
    EXPECT_FALSE(encoded({reply, mc::NetworkObservationView{sample, {}}}).empty());
    auto expired = sample;
    mc::expire_network_leases(expired);
    EXPECT_TRUE(expired.ports.empty());
    EXPECT_FALSE(expired.dns);
    sample.ports.push_back(sample.ports.front());
    EXPECT_TRUE(encoded({request, mc::PublishNetworkObservation{session, sample}}).empty());
    sample.ports.pop_back();
    sample.dns->source_port_id = "foreign";
    EXPECT_TRUE(encoded({request, mc::PublishNetworkObservation{session, sample}}).empty());
    sample.dns.reset();
    sample.ports.front().prefix = 33;
    EXPECT_TRUE(encoded({request, mc::PublishNetworkObservation{session, sample}}).empty());
    sample.ports.clear();
    for (std::size_t index = 0; index < config::site_config_max_ethernet_ports; ++index) {
        sample.ports.push_back({std::string(60, 'p') + std::to_string(index),
            mc::ObservedIpv4Address{192, 0, 2, 2}, 24, mc::ObservedIpv4Address{192, 0, 2, 1}, {}});
    }
    const mc::Message large_request{request, mc::PublishNetworkObservation{session, sample}};
    EXPECT_EQ(mc::encoded_size(large_request, request.kind).error, ipc::CodecError::resource_limit);
    const mc::Limits observation_limits{mc::network_observation_message_cap, mc::reply_cap};
    const auto request_size = mc::encoded_size(large_request, request.kind, observation_limits);
    ASSERT_TRUE(request_size.successful());
    std::string request_bytes(*request_size.value, '\0');
    ASSERT_TRUE(mc::encode_into(large_request, request.kind, request_bytes, observation_limits).successful());
    EXPECT_TRUE(mc::decode(request_bytes, request.kind, observation_limits).successful());
    const auto maximum_view = encoded({reply, mc::NetworkObservationView{sample, {}}});
    EXPECT_GT(maximum_view.size(), mc::request_cap);
    EXPECT_TRUE(mc::decode(maximum_view, reply.kind).successful());

    mc::HelloRequest hello;
    hello.supported.emplace_back(mc::network_observed_v1);
    hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test"));
    EXPECT_EQ(mc::required_reply_feature(mc::Payload{mc::NetworkObservationAck{1}}), mc::network_observed_v1);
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
TEST(ManagerConfigCodec, WanOperationRequiresAnExplicitFeatureAndFullVersion) {
    mc::Version version{id(4), "local", id(5), 7, id(6)};
    ipc::ProfileHash hardware{};
    hardware.back() = 1;
    const auto etag = mc::wan_etag(version, hardware);
    ASSERT_TRUE(etag.successful());
    version.generation = id(9);
    const auto another = mc::wan_etag(version, hardware);
    ASSERT_TRUE(another.successful());
    EXPECT_NE(etag.value, another.value);
    hardware.back() = 2;
    const auto different_hardware = mc::wan_etag(version, hardware);
    ASSERT_TRUE(different_hardware.successful());
    EXPECT_NE(another.value, different_hardware.value);

    auto request = header(ipc::MessageKind::request);
    request.expected_server = id(4);
    mc::WanOperationRequest body{id(15), "admin", etag.value, mc::Ethernet{"wan", mc::EthernetRole::wan, mc::Dhcp{}}};
    const mc::Message valid{request, body};
    const auto bytes = encoded(valid);
    ASSERT_FALSE(bytes.empty());
    const auto parsed = mc::decode(bytes, request.kind);
    ASSERT_TRUE(parsed.successful());
    EXPECT_EQ(std::get<mc::WanOperationRequest>(parsed.value->payload).expected_etag, etag.value);
    EXPECT_FALSE(mc::decode(bytes, ipc::MessageKind::reply).successful());
    body.expected_etag.reset();
    EXPECT_TRUE(encoded({request, body}).empty());
    body.change.reset();
    EXPECT_FALSE(encoded({request, body}).empty());
    body.operation = {};
    EXPECT_TRUE(encoded({request, body}).empty());

    using enum mc::WanOperationState;
    const auto reply = header(ipc::MessageKind::reply);
    EXPECT_TRUE(encoded({reply, mc::WanOperationReply{id(15), rolled_back, 8, {}}}).empty());
    EXPECT_TRUE(mc::correlates(valid, {reply, mc::WanOperationReply{id(15), rolled_back, 8, 9}}));
    EXPECT_FALSE(mc::correlates(valid, {reply, mc::WanOperationReply{id(16), rolled_back, 8, 9}}));
    EXPECT_EQ(mc::required_reply_feature(mc::Payload{mc::WanOperationReply{id(15), pending, {}, {}}}), mc::wan_operation_v1);
    mc::HelloRequest hello;
    hello.supported.emplace_back(mc::wan_operation_v1);
    hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "old-manager"));
}
TEST(ManagerConfigCodec, NetworkPolicyProofRequiresV2AndBindsItsAcknowledgement) {
    mc::HelloRequest hello;
    hello.supported = {std::string(mc::apply_network_v2), std::string(mc::network_observed_v1),
        std::string(mc::network_policy_proof_v1)};
    hello.required = {std::string(mc::network_policy_proof_v1)};
    EXPECT_FALSE(mc::negotiate(hello, "old-manager"));
    const auto select = [&] {
        return mc::negotiate(hello, "v2-manager", {}, false, false, false, false, false, false, false,
            false, false, false, false, true, false, true);
    };
    ASSERT_TRUE(select());
    hello.supported.erase(hello.supported.begin());
    EXPECT_FALSE(select());

    auto request = header(ipc::MessageKind::request);
    request.expected_server = id(4);
    const auto reply = header(ipc::MessageKind::reply);
    ipc::ProfileHash hardware{};
    hardware.back() = 1;
    mc::NetworkObservation sample{{id(4), "local", id(5), 7, id(6)}, hardware, 2, 95, {}, {}};
    const mc::ParticipantSession session{id(4), id(8)};
    EXPECT_TRUE(encoded({request, mc::PublishNetworkPolicyProof{session, sample}}).empty());
    sample.policy = mc::NetworkPolicyProof{id(12), false};
    const mc::Message proof{request, mc::PublishNetworkPolicyProof{session, sample}};
    const auto wire = encoded(proof);
    ASSERT_FALSE(wire.empty());
    const auto decoded = mc::decode(wire, request.kind);
    ASSERT_TRUE(decoded.successful());
    EXPECT_EQ(std::get<mc::PublishNetworkPolicyProof>(decoded.value->payload).snapshot, sample);
    EXPECT_TRUE(mc::correlates(proof, {reply, mc::NetworkPolicyProofAck{2}}));
    EXPECT_FALSE(mc::correlates(proof, {reply, mc::NetworkPolicyProofAck{3}}));
    EXPECT_FALSE(mc::correlates(proof, {reply, mc::NetworkObservationAck{2}}));
    EXPECT_TRUE(encoded({request, mc::PublishNetworkObservation{session, sample}}).empty());
    EXPECT_TRUE(encoded({reply, mc::NetworkObservationView{sample, {}}}).empty());
}
TEST(ManagerConfigCodec, TimeFeatureIsAdditiveAndRequiresOptIn) {
    mc::HelloRequest hello;
    hello.supported = {std::string(mc::time_read_v1)}; hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test", {}));
    ASSERT_TRUE(mc::negotiate(hello, "test", {}, false, false, true));
    auto request = header(ipc::MessageKind::request); request.expected_server = id(4);
    const mc::Message query{request, mc::GetTimeStatus{}};
    ASSERT_TRUE(mc::decode(encoded(query), ipc::MessageKind::request).successful());
    time::Snapshot snapshot{"123456789abcdef0123456789abcdef0", 2, 3, time::State::synchronized, 10000, 11500, 1788393600000LL, true, false, false, true};
    const mc::Message reply{header(ipc::MessageKind::reply), mc::TimeStatus{snapshot}};
    ASSERT_TRUE(mc::decode(encoded(reply), ipc::MessageKind::reply).successful());
    EXPECT_TRUE(mc::correlates(query, reply));
    snapshot.valid_until_ms = 20000;
    EXPECT_TRUE(encoded({header(ipc::MessageKind::reply), mc::TimeStatus{snapshot}}).empty());
}
class TimeHandler final : public mc::Handler {
public:
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload&) override {
        ++reads;
        return mc::TimeStatus{{"123456789abcdef0123456789abcdef0", 2, 3, time::State::unsynchronized, 10000, 10000, {}, false, false, false, false}};
    }
    std::atomic<unsigned> reads{};
};
TEST(ManagerConfigTransport, TimeReaderRoleCannotReadSiteAndOtherRolesCannotReadTime) {
    file_test::TempRoot manager, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    for (const auto* key : {"server", "time", "other"}) { ipc::create_lab_keypair(keys.path, key); }
    auto handler = std::make_shared<TimeHandler>();
    mc::ServerOptions settings{manager.path, keys.path / "server.secret",
        {{keys.path / "time.public", "time", static_cast<unsigned>(mc::Role::time_reader)},
         {keys.path / "other.public", "other", static_cast<unsigned>(mc::Role::status_reader)}}, handler, {}, "test"};
    settings.enable_time = true;
    mc::Server server(settings); server.start();
    mc::ClientOptions options{manager.path, keys.path / "time.secret", keys.path / "time.public", keys.path / "server.public", {}, {}};
    options.offer_time = true;
    mc::Client client(options);
    auto reply = client.call(mc::GetTimeStatus{}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(reply.value); EXPECT_TRUE(std::holds_alternative<mc::TimeStatus>(reply.value->payload));
    reply = client.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(reply.value); EXPECT_TRUE(std::holds_alternative<mc::Error>(reply.value->payload));
    options.secret_key = keys.path / "other.secret"; options.public_key = keys.path / "other.public";
    mc::Client other(options);
    reply = other.call(mc::GetTimeStatus{}, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(reply.value); EXPECT_TRUE(std::holds_alternative<mc::Error>(reply.value->payload));
    EXPECT_EQ(handler->reads.load(), 1U);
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
TEST(ManagerConfigCodec, PollingIsOptInAndDocumentDigestAndCorrelationAreChecked) {
    mc::HelloRequest hello;
    hello.supported.emplace_back(mc::polling_v1); hello.required.emplace_back(mc::polling_v1);
    EXPECT_FALSE(mc::negotiate(hello, "test"));
    EXPECT_TRUE(mc::negotiate(hello, "test", {}, false, true));
    auto request_header = header(ipc::MessageKind::request);
    auto reply_header = header(ipc::MessageKind::reply);
    request_header.expected_server = reply_header.server_instance;
    const std::string document = "{}";
    const auto digest = mc::polling_document_digest(document); ASSERT_TRUE(digest.value);
    const mc::DeliveryKey key{{id(5), id(6)}, id(7), {id(1), "polling-v1", id(2), 1, id(3)}, *digest.value, 2000};
    mc::PollingConfig config{key, {9}, document, mc::ApplyPhase::pending, false};
    const mc::Message request{request_header, mc::GetPollingConfig{id(6), false}};
    EXPECT_TRUE(mc::correlates(request, {reply_header, config}));
    EXPECT_TRUE(mc::decode(encoded({reply_header, config}), ipc::MessageKind::reply).successful());
    config.confirmed = true;
    EXPECT_FALSE(mc::correlates(request, {reply_header, config}));
    config.confirmed = false; config.key.session.epoch = id(8);
    EXPECT_FALSE(mc::correlates(request, {reply_header, config}));
    config.key = key; config.document = "{\"modified\":true}";
    EXPECT_TRUE(encoded({reply_header, config}).empty());
    config.document.assign(16385, 'x');
    EXPECT_TRUE(encoded({reply_header, config}).empty());
    const mc::SubmitReceipt receipt{key, 1, mc::Outcome::accepted};
    EXPECT_TRUE(mc::correlates({request_header, mc::SubmitPollingReceipt{receipt}}, {reply_header, mc::PollingReceiptAck{receipt}}));
    auto stale = receipt; ++stale.sequence;
    EXPECT_FALSE(mc::correlates({request_header, mc::SubmitPollingReceipt{receipt}}, {reply_header, mc::PollingReceiptAck{stale}}));
}
TEST(ManagerConfigCodec, PollingV2RequiresBothOffersAndExplicitServerPolicy) {
    mc::HelloRequest hello;
    hello.supported = {std::string(mc::polling_v1), std::string(mc::polling_v2)};
    hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test", {}, false, true));
    const auto accepted = mc::negotiate(hello, "test", {}, false, true, false, false, false, false, false, false, false, true);
    ASSERT_TRUE(accepted);
    for (auto feature : hello.required) {
        EXPECT_NE(std::ranges::find(accepted->features, feature), accepted->features.end());
    }
    hello.supported.erase(hello.supported.begin());
    hello.required = hello.supported;
    EXPECT_FALSE(mc::negotiate(hello, "test", {}, false, true, false, false, false, false, false, false, false, true));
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
TEST(ManagerConfigCodec, CredentialFeatureNeedsExplicitRoleAndDedicatedReplyCap) {
    mc::HelloRequest offer;
    offer.supported = {std::string(mc::credential_delivery_v1)};
    offer.required = offer.supported;
    offer.limits.reply = mc::credential_reply_cap;

    EXPECT_FALSE(mc::negotiate(offer, "test"));
    offer.required.clear();
    const auto legacy = mc::negotiate(offer, "test");
    ASSERT_TRUE(legacy);
    EXPECT_TRUE(legacy->features.empty());
    EXPECT_EQ(legacy->limits.reply, mc::legacy_reply_cap);

    const auto credential = mc::negotiate(offer, "test", {}, true);
    ASSERT_TRUE(credential);
    ASSERT_EQ(credential->features.size(), 1U);
    EXPECT_EQ(credential->features.front(), mc::credential_delivery_v1);
    EXPECT_EQ(credential->limits.reply, mc::credential_reply_cap);

    offer.limits.reply = mc::legacy_reply_cap;
    const auto too_small = mc::negotiate(offer, "test", {}, true);
    ASSERT_TRUE(too_small);
    EXPECT_TRUE(too_small->features.empty());
    EXPECT_EQ(too_small->limits.reply, mc::legacy_reply_cap);
    offer.required = {std::string(mc::credential_delivery_v1)};
    EXPECT_FALSE(mc::negotiate(offer, "test", {}, true));
}
TEST(ManagerConfigCodec, CredentialBundleDescriptorIsBoundedAndReplyOnly) {
    const std::array<std::byte, 29> golden{};
    const auto descriptor = mc::describe_credential_bundle(golden);
    ASSERT_TRUE(descriptor);
    mc::CredentialBundleReply payload{7, "local_key", "remote_ca", *descriptor};
    const auto reply_header = header(ipc::MessageKind::reply);
    const auto encoded_reply = encoded({reply_header, payload});
    ASSERT_FALSE(encoded_reply.empty());
    const auto decoded = mc::decode(encoded_reply, ipc::MessageKind::reply);
    ASSERT_TRUE(decoded.successful());
    const auto* decoded_payload = std::get_if<mc::CredentialBundleReply>(&decoded.value->payload);
    ASSERT_NE(decoded_payload, nullptr);
    EXPECT_EQ(decoded_payload->descriptor, payload.descriptor);
    EXPECT_EQ(mc::required_reply_feature(decoded.value->payload), mc::credential_delivery_v1);

    payload.descriptor.version = 2;
    EXPECT_FALSE(mc::encoded_size({reply_header, payload}, ipc::MessageKind::reply).successful());
    payload.descriptor = *descriptor;
    payload.descriptor.total_bytes = static_cast<std::uint32_t>(mc::credential_bundle_max_bytes + 1U);
    EXPECT_FALSE(mc::encoded_size({reply_header, payload}, ipc::MessageKind::reply).successful());
    EXPECT_FALSE(mc::encoded_size({header(ipc::MessageKind::request), *decoded_payload}, ipc::MessageKind::request).successful());
}
TEST(ManagerConfigCodec, CredentialRequestAndAckAreBoundToGenerationAndDelivery) {
    const mc::CredentialBundleRequest request{7, "local_key", "remote_ca"};
    const mc::CredentialBundleAckRequest ack{id(9), 7};
    auto request_header = header(ipc::MessageKind::request);
    request_header.expected_server = id(4);
    auto reply_header = header(ipc::MessageKind::reply);
    const std::array<std::byte, 29> bundle{
        std::byte{'S'}, std::byte{'B'}, std::byte{'K'}, std::byte{'C'}, std::byte{0}, std::byte{1}, std::byte{0}, std::byte{3},
        std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xA1},
        std::byte{2}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xB2},
        std::byte{4}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xC3}};
    const auto descriptor = mc::describe_credential_bundle(bundle);
    ASSERT_TRUE(descriptor);
    auto reply = mc::CredentialBundleReply{7, "local_key", "remote_ca", *descriptor};
    const auto request_bytes = encoded({request_header, request});
    ASSERT_FALSE(request_bytes.empty());
    EXPECT_TRUE(mc::decode(request_bytes, ipc::MessageKind::request).successful());
    const auto reply_bytes = encoded({reply_header, reply});
    ASSERT_FALSE(reply_bytes.empty());
    EXPECT_TRUE(mc::decode(reply_bytes, ipc::MessageKind::reply).successful());
    EXPECT_TRUE(mc::correlates({request_header, request}, {reply_header, reply}));
    reply.generation = 8;
    EXPECT_FALSE(mc::correlates({request_header, request}, {reply_header, reply}));
    EXPECT_TRUE(mc::correlates({request_header, ack}, {reply_header, mc::CredentialBundleAckReply{id(9), 7}}));
    EXPECT_FALSE(mc::correlates({request_header, ack}, {reply_header, mc::CredentialBundleAckReply{id(8), 7}}));
    const auto ack_bytes = encoded({request_header, ack});
    ASSERT_FALSE(ack_bytes.empty());
    EXPECT_TRUE(mc::decode(ack_bytes, ipc::MessageKind::request).successful());
    EXPECT_FALSE(mc::encoded_size({request_header, mc::CredentialBundleRequest{0, "local_key", "remote_ca"}},
        ipc::MessageKind::request).successful());
    EXPECT_FALSE(mc::encoded_size({request_header, mc::CredentialBundleRequest{7, "../key", "remote_ca"}},
        ipc::MessageKind::request).successful());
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
TEST(ManagerConfigCodec, LowMemoryProfileFitsFullNetworkV2ProjectionAndApply) {
    const auto wan = std::string(64, 'w');
    const auto lan = std::string(64, 'l');
    const std::vector<std::string> dns{"8.8.8.8", "8.8.4.4", "1.1.1.1", "9.9.9.9"};
    mc::NetworkV2 network;
    network.ethernet.ports.push_back({wan, mc::EthernetRole::wan,
        mc::StaticIpv4{"192.0.2.2", 24, "192.0.2.1", dns}});
    network.ethernet.ports.push_back({lan, mc::EthernetRole::lan,
        mc::StaticIpv4{"198.51.100.2", 24, {}, dns}});
    for (unsigned i = 0; i < 62; ++i) {
        network.ethernet.ports.push_back({std::string(61, 'p') + std::to_string(100 + i), mc::EthernetRole::lan,
            mc::StaticIpv4{"192.168." + std::to_string(100 + i) + ".20", 24, {}, dns}});
    }
    const config::Ipv4Cidr local_subnet{0xc6336400U, 24};
    const config::Ipv4Cidr remote_subnet{0xcb007180U, 25};
    network.policy.protected_destinations.push_back(remote_subnet);
    for (std::uint32_t i = 0; i < 15; ++i) {
        network.policy.protected_destinations.push_back({0xc6120000U + (i << 8U), 24});
    }
    for (std::uint16_t i = 0; i < 32; ++i) {
        const auto port = static_cast<std::uint16_t>(40000U + i);
        network.policy.local.push_back({wan, config::LocalFirewallDirection::output,
            {0xc0000235U, 32}, config::NetworkProtocol::tcp, port});
        network.policy.forwarding.push_back({lan, wan, local_subnet,
            {0xcb00710aU, 32}, config::NetworkProtocol::tcp, port, true});
        network.policy.vpn_acl.push_back({config::VpnDirection::lan_to_peer, local_subnet,
            remote_subnet, config::NetworkProtocol::tcp, port});
    }
    const auto long_identity = [](char tail) {
        const std::string label(63, 'a');
        return label + "." + label + "." + label + "." + std::string(61, tail);
    };
    network.policy.ipsec = config::IpsecConfig{true, std::string(64, 't'), wan, lan, "192.0.2.1",
        long_identity('g'), long_identity('h'), std::string(64, 'k'), std::string(64, 'c'),
        config::IpsecProposalProfile::ikev2_aes256gcm_sha256_ecp256};
    mc::Projection projection{{9}, {}, std::move(network)};
    const auto digest = mc::projection_digest(projection);
    ASSERT_TRUE(digest.successful());
    projection.digest = *digest.value;

    const mc::Version version{id(1), "local", id(2), 1, id(3)};
    const mc::OwnerStatus owner{id(4), 2, mc::Lifecycle::running, mc::Readiness::ready,
        version, mc::ApplyPhase::applying, mc::ResetPhase::idle};
    const mc::DeliveryKey key{{owner.instance, id(5)}, id(6), version, projection.digest, 1'000};
    const mc::Limits frame_limits{mc::request_cap, ipc::low_memory::regular_reply_bytes};
    const auto check = [&](std::string_view label, mc::Payload payload) {
        const mc::Message message{header(ipc::MessageKind::reply), std::move(payload)};
        auto bytes = encoded(message);
        ASSERT_FALSE(bytes.empty());
        EXPECT_LE(bytes.size(), frame_limits.reply);
        EXPECT_TRUE(mc::decode(bytes, ipc::MessageKind::reply, frame_limits).successful());
        RecordProperty(std::string(label), static_cast<int>(bytes.size()));
    };
    check("desired_wire_bytes", mc::Desired{owner, projection});
    check("apply_wire_bytes", mc::ApplyDelivery{owner, mc::Delivery{key, std::move(projection)}});
}
class StatusHandler final : public mc::Handler {
public:
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload&) override {
        return mc::Unavailable{mc::UnavailableReason::owner_bootstrapping, {}};
    }
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
};
class DescriptorOnlyHandler final : public mc::Handler {
public:
    std::optional<mc::Payload> handle(const mc::RequestContext&, const mc::Payload&) override {
        const std::array<std::byte, 29> frame{};
        const auto descriptor = mc::describe_credential_bundle(frame);
        if (!descriptor) { return mc::Error{ipc::ErrorCode::resource_limit}; }
        return mc::CredentialBundleReply{7, "local_key", "remote_ca", *descriptor};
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
TEST(ManagerConfigTransport, CredentialFeatureRequiresDedicatedPeerRole) {
    file_test::TempRoot manager, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server");
    ipc::create_lab_keypair(keys.path, "client");

    auto options = mc::ClientOptions{manager.path, keys.path / "client.secret", keys.path / "client.public",
        keys.path / "server.public", {}, {std::string(mc::credential_delivery_v1)}};
    options.offer_credential_delivery = true;
    const auto probe = [&](unsigned roles) {
        auto source = std::make_shared<TestCredentialSource>();
        mc::ServerOptions server_options{manager.path, keys.path / "server.secret",
            {{keys.path / "client.public", "client", roles}}, std::make_shared<StatusHandler>(), {}, "test"};
        server_options.credential_source = source;
        mc::Server server(std::move(server_options));
        server.start();
        mc::Client client(options);
        auto result = client.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 1s);
        client.stop();
        server.stop();
        return result;
    };
    const auto network_only = probe(static_cast<unsigned>(mc::Role::status_reader) |
                                    static_cast<unsigned>(mc::Role::network_owner));
    ASSERT_TRUE(network_only.value);
    ASSERT_TRUE(std::holds_alternative<mc::Error>(network_only.value->payload));
    EXPECT_EQ(std::get<mc::Error>(network_only.value->payload).code, ipc::ErrorCode::unsupported_feature);

    const auto credential_consumer = probe(static_cast<unsigned>(mc::Role::status_reader) |
                                           static_cast<unsigned>(mc::Role::credential_consumer));
    ASSERT_TRUE(credential_consumer.value);
    EXPECT_TRUE(std::holds_alternative<mc::Unavailable>(credential_consumer.value->payload));
}
TEST(ManagerConfigTransport, PollingFeatureRequiresRuntimeRoleAndServerOptIn) {
    file_test::TempRoot directory, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server"); ipc::create_lab_keypair(keys.path, "client");
    const auto probe = [&](unsigned roles, bool enabled) {
        mc::ServerOptions options{directory.path, keys.path / "server.secret",
            {{keys.path / "client.public", "runtime", roles}}, std::make_shared<StatusHandler>(), {}, "test"};
        options.enable_polling = enabled;
        mc::Server server(std::move(options)); server.start();
        mc::ClientOptions connection{directory.path, keys.path / "client.secret", keys.path / "client.public", keys.path / "server.public", {}, {std::string(mc::polling_v1)}};
        connection.offer_polling = true;
        mc::Client client(std::move(connection));
        return client.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 1s);
    };
    const auto reader = static_cast<unsigned>(mc::Role::status_reader);
    const auto runtime = reader | static_cast<unsigned>(mc::Role::runtime_owner);
    for (const auto& result : {probe(reader, true), probe(runtime, false)}) {
        ASSERT_TRUE(result.value); ASSERT_TRUE(std::holds_alternative<mc::Error>(result.value->payload));
        EXPECT_EQ(std::get<mc::Error>(result.value->payload).code, ipc::ErrorCode::unsupported_feature);
    }
    const auto admitted = probe(runtime, true);
    ASSERT_TRUE(admitted.value); EXPECT_TRUE(std::holds_alternative<mc::Unavailable>(admitted.value->payload));
}
void check_global_credential_slot(ipc::ResourceProfile profile) {
    file_test::TempRoot manager, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server");
    const auto role = static_cast<unsigned>(mc::Role::credential_consumer);
    const bool full_bundle = profile == ipc::ResourceProfile::low_memory_256_mib;
    auto source = std::make_shared<TestCredentialSource>(full_bundle);
    std::vector<mc::Peer> peers;
    for (unsigned i = 0; i < 8; ++i) {
        const auto name = "client-" + std::to_string(i);
        ipc::create_lab_keypair(keys.path, name);
        peers.push_back({keys.path / (name + ".public"), "client_" + std::to_string(i), role});
    }
    mc::ServerOptions server_options{manager.path, keys.path / "server.secret", std::move(peers),
        std::make_shared<StatusHandler>(), {}, "test"};
    server_options.credential_source = source;
    server_options.resource_profile = profile;
    mc::Server server(std::move(server_options));
    server.start();
    const auto client_options = [&](std::string_view name) {
        mc::ClientOptions options{manager.path, keys.path / (std::string(name) + ".secret"),
            keys.path / (std::string(name) + ".public"), keys.path / "server.public", {},
            {std::string(mc::credential_delivery_v1)}};
        options.offer_credential_delivery = true;
        return options;
    };
    std::vector<std::unique_ptr<mc::Client>> clients;
    for (unsigned i = 0; i < 8; ++i) { clients.push_back(std::make_unique<mc::Client>(client_options("client-" + std::to_string(i)))); }
    const mc::CredentialBundleRequest request{7, "local_key", "remote_ca"};
    auto delivery = clients.front()->get_credential_bundle(request, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(delivery.successful()) << (delivery.codec_error ? static_cast<int>(*delivery.codec_error) : -1);
    ASSERT_TRUE(delivery.delivery->bundle);
    EXPECT_EQ(delivery.delivery->bundle->bytes().size(), full_bundle ? mc::credential_bundle_max_bytes : 29U);
    EXPECT_TRUE(delivery.delivery->bundle->parse().successful());

    std::vector<std::future<mc::CredentialBundleCall>> busy_calls;
    for (auto& peer : std::span(clients).subspan(1)) {
        auto* client = peer.get();
        busy_calls.push_back(std::async(std::launch::async, [client, request] {
            return client->get_credential_bundle(request, std::chrono::steady_clock::now() + 1s);
        }));
    }
    for (auto& call : busy_calls) {
        const auto busy = call.get();
        ASSERT_TRUE(busy.response_error);
        EXPECT_EQ(busy.response_error->code, ipc::ErrorCode::busy);
    }
    EXPECT_EQ(source->reads.load(), 1U);

    auto acknowledged = clients.front()->acknowledge_credential_bundle(*delivery.delivery,
        std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(acknowledged.value);
    ASSERT_TRUE(std::holds_alternative<mc::CredentialBundleAckReply>(acknowledged.value->payload));
    EXPECT_EQ(std::get<mc::CredentialBundleAckReply>(acknowledged.value->payload).generation, 7U);
    auto repeated_ack = clients.front()->acknowledge_credential_bundle(*delivery.delivery,
        std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(repeated_ack.value);
    EXPECT_TRUE(std::holds_alternative<mc::CredentialBundleAckReply>(repeated_ack.value->payload));

    auto next = clients[1]->get_credential_bundle(request, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(next.successful());
    EXPECT_EQ(source->reads.load(), 2U);
    auto final_ack = clients[1]->acknowledge_credential_bundle(*next.delivery,
        std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(final_ack.value);
    for (auto& peer : clients) { peer->stop(); }
    server.stop();
}
TEST(ManagerConfigTransport, CredentialDeliveryHasOneGlobalOutstandingBundleAcrossPeers) {
    check_global_credential_slot(ipc::ResourceProfile::standard);
}
TEST(ManagerConfigTransport, LowMemoryProfilePreservesGlobalCredentialSlotAndAck) {
    check_global_credential_slot(ipc::ResourceProfile::low_memory_256_mib);
}
TEST(ManagerConfigTransport, ServerNeverSendsDescriptorWithoutSecretMultipartFrame) {
    file_test::TempRoot manager, keys;
    const auto previous = ::umask(0177);
    struct Restore { mode_t old; ~Restore() { ::umask(old); } } restore{previous};
    ipc::create_lab_keypair(keys.path, "server");
    ipc::create_lab_keypair(keys.path, "client");
    const auto roles = static_cast<unsigned>(mc::Role::status_reader) |
                       static_cast<unsigned>(mc::Role::credential_consumer);
    mc::ServerOptions server_options{manager.path, keys.path / "server.secret",
        {{keys.path / "client.public", "client", roles}}, std::make_shared<DescriptorOnlyHandler>(), {}, "test"};
    server_options.credential_source = std::make_shared<TestCredentialSource>();
    mc::Server server(std::move(server_options));
    server.start();
    auto options = mc::ClientOptions{manager.path, keys.path / "client.secret", keys.path / "client.public",
        keys.path / "server.public", {}, {}};
    options.offer_credential_delivery = true;
    mc::Client client(options);
    const auto result = client.call(mc::GetOwnerStatus{}, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(result.value);
    ASSERT_TRUE(std::holds_alternative<mc::Error>(result.value->payload));
    EXPECT_EQ(std::get<mc::Error>(result.value->payload).code, ipc::ErrorCode::unsupported_feature);
    client.stop();
    server.stop();
}
}
