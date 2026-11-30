#include <gtest/gtest.h>
#include "internal.hpp"
#include "credential_secret_frame.hpp"
#include "credential_multipart.hpp"
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <zmq.hpp>
#include <sodium.h>
#include <openssl/crypto.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace transport = sbk::edge::ipc::transport;
namespace mc = sbk::edge::ipc::manager_config;

struct ReleaseProbe {
    explicit ReleaseProbe(std::size_t frame_size) : size(frame_size) {}
    const std::size_t size;
    std::atomic<unsigned> calls{};
    std::atomic<unsigned> uncleansed_releases{};
};

void wipe_and_release(void* data, void* hint) noexcept {
    auto& probe = *static_cast<ReleaseProbe*>(hint);
    sodium_memzero(data, probe.size);
    const auto bytes = std::span{static_cast<const unsigned char*>(data), probe.size};
    if (!std::all_of(bytes.begin(), bytes.end(), [](unsigned char value) { return value == 0; })) {
        probe.uncleansed_releases.fetch_add(1);
    }
    probe.calls.fetch_add(1);
    delete[] static_cast<char*>(data);
}

zmq::message_t secret_message(std::size_t size, ReleaseProbe& probe) {
    auto allocation = std::make_unique<char[]>(size);
    std::fill_n(allocation.get(), size, static_cast<char>(0xA5));
    zmq::message_t message(allocation.get(), size, wipe_and_release, &probe);
    (void)allocation.release();
    return message;
}

bool all_bytes_equal(const zmq::message_t& message, unsigned char value) {
    const auto bytes = std::span{static_cast<const unsigned char*>(message.data()), message.size()};
    return std::all_of(bytes.begin(), bytes.end(), [value](unsigned char current) { return current == value; });
}

void wipe_received(zmq::message_t& message) {
    sodium_memzero(message.data(), message.size());
}

std::vector<std::byte> credential_golden() {
    return {std::byte{0x53}, std::byte{0x42}, std::byte{0x4b}, std::byte{0x43}, std::byte{0x00}, std::byte{0x01},
        std::byte{0x00}, std::byte{0x03}, std::byte{0x01}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
        std::byte{0x00}, std::byte{0x01}, std::byte{0x00}, std::byte{0x02}, std::byte{0x00}, std::byte{0x00},
        std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x00}, std::byte{0x04}, std::byte{0x00},
        std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x00}};
}

std::vector<std::byte> maximum_credential_bundle() {
    std::vector<std::byte> output{std::byte{'S'}, std::byte{'B'}, std::byte{'K'}, std::byte{'C'},
        std::byte{0x00}, std::byte{0x01}, std::byte{0x00}, std::byte{0x03}};
    const auto append_entry = [&](std::uint8_t type, std::size_t size, std::byte fill) {
        const auto length = static_cast<std::uint32_t>(size);
        output.push_back(static_cast<std::byte>(type));
        output.push_back(std::byte{0});
        output.push_back(static_cast<std::byte>(length >> 24U));
        output.push_back(static_cast<std::byte>(length >> 16U));
        output.push_back(static_cast<std::byte>(length >> 8U));
        output.push_back(static_cast<std::byte>(length));
        output.insert(output.end(), size, fill);
    };
    constexpr auto key_bytes = mc::credential_bundle_max_bytes - mc::credential_bundle_header_bytes -
        3U * mc::credential_bundle_entry_header_bytes - 2U;
    append_entry(1, key_bytes, std::byte{0xA5});
    append_entry(2, 1, std::byte{0x01});
    append_entry(4, 1, std::byte{0x02});
    return output;
}

std::string credential_reply_metadata(const sbk::edge::ipc::manager_config::CredentialBundleDescriptor& descriptor) {
    namespace mc = sbk::edge::ipc::manager_config;
    sbk::edge::ipc::Header header;
    header.kind = sbk::edge::ipc::MessageKind::reply;
    header.request_id = sbk::edge::ipc::Uuid{1};
    header.client_instance = sbk::edge::ipc::Uuid{2};
    header.server_instance = sbk::edge::ipc::Uuid{3};
    header.host_boot = sbk::edge::ipc::Uuid{4};
    header.clock = {sbk::edge::ipc::ClockMode::time_namespace, 5, 6};
    header.sampled_ns = 100;
    header.deadline_ns = 1000;
    const mc::Message message{header, mc::CredentialBundleReply{7, "local_key", "remote_ca", descriptor}};
    const auto size = mc::encoded_size(message, sbk::edge::ipc::MessageKind::reply);
    if (!size.value) { return {}; }
    std::string bytes(*size.value, '\0');
    if (!mc::encode_into(message, sbk::edge::ipc::MessageKind::reply, bytes).successful()) { return {}; }
    return bytes;
}

TEST(CredentialFrame, ProtobufDescriptorAndSecretBundleShareBoundedMultipartBudget) {
    namespace mc = sbk::edge::ipc::manager_config;
    auto bundle = credential_golden();
    const auto descriptor = mc::describe_credential_bundle(bundle);
    ASSERT_TRUE(descriptor);
    const auto metadata = credential_reply_metadata(*descriptor);
    ASSERT_FALSE(metadata.empty());

    sbk::edge::ipc::ByteBudget receive_budget;
    sbk::edge::ipc::ByteBudget send_budget;
    auto outgoing = mc::support::make_credential_secret_message(send_budget, bundle);
    ASSERT_TRUE(outgoing);
    EXPECT_EQ(send_budget.used(), bundle.size());
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        sender.set(zmq::sockopt::sndhwm, 1);
        receiver.set(zmq::sockopt::rcvhwm, 1);
        sender.set(zmq::sockopt::maxmsgsize, static_cast<std::int64_t>(mc::credential_reply_cap));
        receiver.set(zmq::sockopt::maxmsgsize, static_cast<std::int64_t>(mc::credential_reply_cap));
        receiver.bind("inproc://vp034-credential-multipart-budget");
        sender.connect("inproc://vp034-credential-multipart-budget");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        ASSERT_TRUE(sender.send(zmq::buffer(metadata), zmq::send_flags::sndmore | zmq::send_flags::dontwait));
        ASSERT_TRUE(sender.send(*outgoing, zmq::send_flags::dontwait));
        outgoing.reset();

        zmq::message_t received_metadata;
        ASSERT_TRUE(receiver.recv(received_metadata, zmq::recv_flags::dontwait));
        ASSERT_TRUE(received_metadata.more());
        const auto decoded = mc::decode(
            {static_cast<const char*>(received_metadata.data()), received_metadata.size()}, sbk::edge::ipc::MessageKind::reply);
        ASSERT_TRUE(decoded.successful());
        const auto* reply = std::get_if<mc::CredentialBundleReply>(&decoded.value->payload);
        ASSERT_NE(reply, nullptr);

        transport::Credit lease(receive_budget, mc::credential_reply_cap);
        ASSERT_TRUE(lease);
        {
            auto received = mc::support::receive_credential_frame(receiver, reply->descriptor, std::move(lease));
            ASSERT_TRUE(received.successful());
            ASSERT_TRUE(received.value->parse().successful());
            EXPECT_EQ(received.value->bytes().size(), bundle.size());
            EXPECT_EQ(receive_budget.used(), mc::credential_reply_cap);
        }
        EXPECT_EQ(receive_budget.used(), 0U);
    }
    EXPECT_EQ(send_budget.used(), 0U);
}

TEST(CredentialFrame, MultipartDigestFailureCleansesBodyAndReleasesBudget) {
    namespace mc = sbk::edge::ipc::manager_config;
    auto bundle = credential_golden();
    auto descriptor = mc::describe_credential_bundle(bundle);
    ASSERT_TRUE(descriptor);
    descriptor->sha256[0] ^= 1U;
    const auto metadata = credential_reply_metadata(*descriptor);
    ASSERT_FALSE(metadata.empty());
    sbk::edge::ipc::ByteBudget receive_budget;
    ReleaseProbe probe{bundle.size()};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        receiver.bind("inproc://vp034-credential-multipart-bad-digest");
        sender.connect("inproc://vp034-credential-multipart-bad-digest");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ASSERT_TRUE(sender.send(zmq::buffer(metadata), zmq::send_flags::sndmore | zmq::send_flags::dontwait));
        auto sent = secret_message(bundle.size(), probe);
        ASSERT_TRUE(sender.send(sent, zmq::send_flags::dontwait));

        zmq::message_t received_metadata;
        ASSERT_TRUE(receiver.recv(received_metadata, zmq::recv_flags::dontwait));
        ASSERT_TRUE(received_metadata.more());
        const auto decoded = mc::decode(
            {static_cast<const char*>(received_metadata.data()), received_metadata.size()}, sbk::edge::ipc::MessageKind::reply);
        ASSERT_TRUE(decoded.successful());
        const auto& reply = std::get<mc::CredentialBundleReply>(decoded.value->payload);
        transport::Credit lease(receive_budget, mc::credential_reply_cap);
        auto received = mc::support::receive_credential_frame(receiver, reply.descriptor, std::move(lease));
        EXPECT_FALSE(received.successful());
        EXPECT_EQ(received.error, sbk::edge::ipc::CodecError::malformed_wire);
        EXPECT_EQ(receive_budget.used(), 0U);
        EXPECT_FALSE(transport::readable(receiver));
    }
    EXPECT_EQ(receive_budget.used(), 0U);
    EXPECT_EQ(probe.calls.load(), 1U);
    EXPECT_EQ(probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, MultipartUnexpectedFrameIsDrainedAndWiped) {
    namespace mc = sbk::edge::ipc::manager_config;
    auto bundle = credential_golden();
    const auto descriptor = mc::describe_credential_bundle(bundle);
    ASSERT_TRUE(descriptor);
    const auto metadata = credential_reply_metadata(*descriptor);
    ASSERT_FALSE(metadata.empty());
    ReleaseProbe body_probe{bundle.size()};
    ReleaseProbe extra_probe{512};
    sbk::edge::ipc::ByteBudget receive_budget;
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        receiver.bind("inproc://vp034-credential-multipart-extra-frame");
        sender.connect("inproc://vp034-credential-multipart-extra-frame");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ASSERT_TRUE(sender.send(zmq::buffer(metadata), zmq::send_flags::sndmore | zmq::send_flags::dontwait));
        auto body = secret_message(bundle.size(), body_probe);
        ASSERT_TRUE(sender.send(body, zmq::send_flags::sndmore | zmq::send_flags::dontwait));
        auto extra = secret_message(512, extra_probe);
        ASSERT_TRUE(sender.send(extra, zmq::send_flags::dontwait));

        zmq::message_t received_metadata;
        ASSERT_TRUE(receiver.recv(received_metadata, zmq::recv_flags::dontwait));
        ASSERT_TRUE(received_metadata.more());
        const auto decoded = mc::decode(
            {static_cast<const char*>(received_metadata.data()), received_metadata.size()}, sbk::edge::ipc::MessageKind::reply);
        ASSERT_TRUE(decoded.successful());
        const auto& reply = std::get<mc::CredentialBundleReply>(decoded.value->payload);
        transport::Credit lease(receive_budget, mc::credential_reply_cap);
        auto received = mc::support::receive_credential_frame(receiver, reply.descriptor, std::move(lease));
        EXPECT_FALSE(received.successful());
        EXPECT_EQ(received.error, sbk::edge::ipc::CodecError::malformed_wire);
        EXPECT_EQ(receive_budget.used(), 0U);
        EXPECT_FALSE(transport::readable(receiver));
    }
    EXPECT_EQ(body_probe.calls.load(), 1U);
    EXPECT_EQ(body_probe.uncleansed_releases.load(), 0U);
    EXPECT_EQ(extra_probe.calls.load(), 1U);
    EXPECT_EQ(extra_probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, MultipartQueueHonorsHighWaterMarkAndProcessBudget) {
    namespace mc = sbk::edge::ipc::manager_config;
    std::vector<std::byte> bundle(mc::credential_bundle_max_bytes, std::byte{0xA5});
    const auto descriptor = mc::describe_credential_bundle(bundle);
    ASSERT_TRUE(descriptor);
    const auto metadata = credential_reply_metadata(*descriptor);
    ASSERT_FALSE(metadata.empty());
    sbk::edge::ipc::ByteBudget budget;
    std::size_t queued{};
    bool saw_backpressure{};
    bool reset_after_partial{};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::push};
        zmq::socket_t receiver{context, zmq::socket_type::pull};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        sender.set(zmq::sockopt::sndhwm, 1);
        receiver.set(zmq::sockopt::rcvhwm, 1);
        sender.set(zmq::sockopt::maxmsgsize, static_cast<std::int64_t>(mc::credential_reply_cap));
        receiver.set(zmq::sockopt::maxmsgsize, static_cast<std::int64_t>(mc::credential_reply_cap));
        receiver.bind("inproc://vp034-credential-multipart-hwm");
        sender.connect("inproc://vp034-credential-multipart-hwm");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            auto secret = mc::support::make_credential_secret_message(budget, bundle);
            if (!secret) { break; }
            if (!sender.send(zmq::buffer(metadata), zmq::send_flags::sndmore | zmq::send_flags::dontwait)) {
                saw_backpressure = true;
                break;
            }
            if (!sender.send(*secret, zmq::send_flags::dontwait)) {
                saw_backpressure = true;
                reset_after_partial = true;
                sender.close();
                break;
            }
            secret.reset();
            ++queued;
        }
        EXPECT_GT(queued, 0U);
        EXPECT_TRUE(saw_backpressure);
        EXPECT_LE(budget.peak(), sbk::edge::ipc::encoded_budget_bytes - sbk::edge::ipc::control_reserve_bytes);
        if (!reset_after_partial) {
            for (std::size_t index = 0; index < queued; ++index) {
                zmq::message_t received_metadata;
                ASSERT_TRUE(receiver.recv(received_metadata, zmq::recv_flags::dontwait));
                ASSERT_TRUE(received_metadata.more());
                zmq::message_t received_bundle;
                ASSERT_TRUE(receiver.recv(received_bundle, zmq::recv_flags::dontwait));
                EXPECT_FALSE(received_bundle.more());
                EXPECT_EQ(received_bundle.size(), mc::credential_bundle_max_bytes);
                mc::support::wipe_secret_frame(received_bundle);
            }
        }
    }
    EXPECT_EQ(budget.used(), 0U);
}

void multipart_roundtrip(std::size_t size) {
    ReleaseProbe probe{size};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        const auto endpoint = "inproc://vp034-credential-frame-" + std::to_string(size);
        receiver.bind(endpoint);
        sender.connect(endpoint);

        constexpr std::string_view descriptor = "public-credential-descriptor";
        ASSERT_TRUE(sender.send(zmq::buffer(descriptor), zmq::send_flags::sndmore | zmq::send_flags::dontwait));
        auto outgoing = secret_message(size, probe);
        ASSERT_TRUE(sender.send(outgoing, zmq::send_flags::dontwait));

        zmq::message_t metadata;
        ASSERT_TRUE(receiver.recv(metadata, zmq::recv_flags::dontwait));
        EXPECT_TRUE(metadata.more());
        EXPECT_EQ(std::string_view(static_cast<const char*>(metadata.data()), metadata.size()), descriptor);

        zmq::message_t body;
        ASSERT_TRUE(receiver.recv(body, zmq::recv_flags::dontwait));
        EXPECT_FALSE(body.more());
        EXPECT_EQ(body.size(), size);
        EXPECT_TRUE(all_bytes_equal(body, 0xA5));
        wipe_received(body);
        EXPECT_TRUE(all_bytes_equal(body, 0));
    }
    EXPECT_EQ(probe.calls.load(), 1U);
    EXPECT_EQ(probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, CleanupCallbackCoversSmallAndMaximumBundleFrames) {
    multipart_roundtrip(1);
    multipart_roundtrip(128 * 1024);
}
TEST(CredentialFrame, ProcessBudgetTracksSecretUntilFinalZeroMqReference) {
    sbk::edge::ipc::ByteBudget budget;
    std::vector<std::byte> secret(128 * 1024, std::byte{0xA5});
    auto outgoing = sbk::edge::ipc::manager_config::support::make_credential_secret_message(budget, secret);
    ASSERT_TRUE(outgoing);
    EXPECT_EQ(budget.used(), secret.size());
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        receiver.bind("inproc://vp034-credential-frame-budget");
        sender.connect("inproc://vp034-credential-frame-budget");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ASSERT_TRUE(sender.send(*outgoing, zmq::send_flags::dontwait));
        outgoing.reset();
        EXPECT_EQ(budget.used(), secret.size());
        zmq::message_t incoming;
        ASSERT_TRUE(receiver.recv(incoming, zmq::recv_flags::dontwait));
        ASSERT_EQ(incoming.size(), secret.size());
        EXPECT_TRUE(all_bytes_equal(incoming, 0xA5));
        EXPECT_EQ(budget.used(), secret.size());
        OPENSSL_cleanse(incoming.data(), incoming.size());
    }
    EXPECT_EQ(budget.used(), 0U);
}
TEST(CredentialFrame, SecretMessageRefusesUnavailableProcessBudget) {
    sbk::edge::ipc::ByteBudget budget;
    ASSERT_TRUE(budget.reserve(sbk::edge::ipc::encoded_budget_bytes, true));
    const std::array<std::byte, 1> secret{std::byte{0xA5}};
    EXPECT_FALSE(sbk::edge::ipc::manager_config::support::make_credential_secret_message(budget, secret));
    budget.release(sbk::edge::ipc::encoded_budget_bytes);
    EXPECT_FALSE(sbk::edge::ipc::manager_config::support::make_credential_secret_message(budget, {}));
    EXPECT_EQ(budget.used(), 0U);
}

TEST(CredentialFrame, EagainAndReceiverReleaseCleanEveryOwnedFrame) {
    ReleaseProbe probe{4096};
    std::size_t accepted{};
    bool saw_eagain{};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::push};
        zmq::socket_t receiver{context, zmq::socket_type::pull};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        sender.set(zmq::sockopt::sndhwm, 1);
        receiver.set(zmq::sockopt::rcvhwm, 1);
        receiver.bind("inproc://vp034-credential-frame-eagain");
        sender.connect("inproc://vp034-credential-frame-eagain");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        for (unsigned i = 0; i < 256; ++i) {
            auto outgoing = secret_message(4096, probe);
            if (sender.send(outgoing, zmq::send_flags::dontwait)) {
                ++accepted;
            } else {
                saw_eagain = true;
                break;
            }
        }
        EXPECT_GT(accepted, 0U);
        EXPECT_TRUE(saw_eagain);

        for (std::size_t i = 0; i < accepted; ++i) {
            zmq::message_t incoming;
            ASSERT_TRUE(receiver.recv(incoming, zmq::recv_flags::dontwait));
            EXPECT_EQ(incoming.size(), 4096U);
            wipe_received(incoming);
        }
    }
    EXPECT_EQ(probe.calls.load(), accepted + 1U);
    EXPECT_EQ(probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, ContextShutdownReleasesQueuedSecretFrame) {
    ReleaseProbe probe{1024};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        receiver.bind("inproc://vp034-credential-frame-shutdown");
        sender.connect("inproc://vp034-credential-frame-shutdown");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        auto outgoing = secret_message(1024, probe);
        ASSERT_TRUE(sender.send(outgoing, zmq::send_flags::dontwait));
        context.shutdown();
    }
    EXPECT_EQ(probe.calls.load(), 1U);
    EXPECT_EQ(probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, PeerDisconnectReleasesQueuedSecretFrame) {
    ReleaseProbe probe{1024};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::push};
        zmq::socket_t receiver{context, zmq::socket_type::pull};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        receiver.bind("inproc://vp034-credential-frame-peer-close");
        sender.connect("inproc://vp034-credential-frame-peer-close");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        auto outgoing = secret_message(1024, probe);
        ASSERT_TRUE(sender.send(outgoing, zmq::send_flags::dontwait));
        receiver.close();
        context.shutdown();
    }
    EXPECT_EQ(probe.calls.load(), 1U);
    EXPECT_EQ(probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, PartialReplyCancellationReleasesUnreadSecretFrame) {
    ReleaseProbe probe{1024};
    {
        zmq::context_t context{1};
        zmq::socket_t sender{context, zmq::socket_type::pair};
        zmq::socket_t receiver{context, zmq::socket_type::pair};
        sender.set(zmq::sockopt::linger, 0);
        receiver.set(zmq::sockopt::linger, 0);
        receiver.bind("inproc://vp034-credential-frame-cancel");
        sender.connect("inproc://vp034-credential-frame-cancel");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        constexpr std::string_view descriptor = "public-credential-descriptor";
        ASSERT_TRUE(sender.send(zmq::buffer(descriptor),
                                zmq::send_flags::sndmore | zmq::send_flags::dontwait));
        auto outgoing = secret_message(1024, probe);
        ASSERT_TRUE(sender.send(outgoing, zmq::send_flags::dontwait));

        zmq::message_t received_descriptor;
        ASSERT_TRUE(receiver.recv(received_descriptor, zmq::recv_flags::dontwait));
        EXPECT_TRUE(received_descriptor.more());
        receiver.close();
        context.shutdown();
    }
    EXPECT_EQ(probe.calls.load(), 1U);
    EXPECT_EQ(probe.uncleansed_releases.load(), 0U);
}

TEST(CredentialFrame, CurveTcpProtobufMultipartValidatesMaximumBundleUnderBudget) {
    ASSERT_GE(sodium_init(), 0);
    struct CurveKeyPair {
        std::array<char, 41> public_key{};
        std::array<char, 41> secret_key{};
        ~CurveKeyPair() { sodium_memzero(secret_key.data(), secret_key.size()); }
    } server_keys, client_keys;
    ASSERT_EQ(zmq_curve_keypair(server_keys.public_key.data(), server_keys.secret_key.data()), 0);
    ASSERT_EQ(zmq_curve_keypair(client_keys.public_key.data(), client_keys.secret_key.data()), 0);

    auto bundle = maximum_credential_bundle();
    ASSERT_EQ(bundle.size(), mc::credential_bundle_max_bytes);
    const auto descriptor = mc::describe_credential_bundle(bundle);
    ASSERT_TRUE(descriptor);
    const auto metadata_bytes = credential_reply_metadata(*descriptor);
    ASSERT_FALSE(metadata_bytes.empty());
    sbk::edge::ipc::ByteBudget send_budget;
    sbk::edge::ipc::ByteBudget receive_budget;
    auto outgoing = mc::support::make_credential_secret_message(send_budget, bundle);
    ASSERT_TRUE(outgoing);
    {
        zmq::context_t context{1};
        transport::Permission permission;
        ASSERT_NE(zmq_z85_decode(permission.key.data(), client_keys.public_key.data()), nullptr);
        permission.principal = "credential-frame-client";
        transport::Zap zap{context, {permission}};

        zmq::socket_t server{context, zmq::socket_type::pair};
        zmq::socket_t client{context, zmq::socket_type::pair};
        transport::configure(server, 160 * 1024);
        transport::configure(client, 160 * 1024);
        server.set(zmq::sockopt::curve_secretkey, std::string_view(server_keys.secret_key.data(), 40));
        server.set(zmq::sockopt::curve_server, 1);
        server.set(zmq::sockopt::zap_domain, transport::rpc_domain);
        client.set(zmq::sockopt::curve_publickey, std::string_view(client_keys.public_key.data(), 40));
        client.set(zmq::sockopt::curve_secretkey, std::string_view(client_keys.secret_key.data(), 40));
        client.set(zmq::sockopt::curve_serverkey, std::string_view(server_keys.public_key.data(), 40));
        client.set(zmq::sockopt::immediate, 1);

        server.bind("tcp://127.0.0.1:*");
        client.connect(server.get(zmq::sockopt::last_endpoint));
        const auto wait_event = [](zmq::socket_t& socket, short events) {
            for (unsigned attempt = 0; attempt < 200; ++attempt) {
                zmq_pollitem_t item{socket.handle(), 0, events, 0};
                const auto rc = ::zmq_poll(&item, 1, 10);
                if (rc < 0) {
                    if (errno == EINTR) { continue; }
                    return false;
                }
                if (item.revents & events) { return true; }
            }
            return false;
        };
        const auto receive_until = [](zmq::socket_t& socket, zmq::message_t& message) {
            for (unsigned attempt = 0; attempt < 200; ++attempt) {
                if (socket.recv(message, zmq::recv_flags::dontwait)) { return true; }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };
        ASSERT_TRUE(wait_event(client, static_cast<short>(ZMQ_POLLOUT)));

        ASSERT_TRUE(client.send(zmq::buffer(metadata_bytes), zmq::send_flags::sndmore));
        ASSERT_TRUE(client.send(*outgoing, zmq::send_flags::none));
        outgoing.reset();

        zmq::message_t metadata;
        ASSERT_TRUE(receive_until(server, metadata));
        EXPECT_TRUE(metadata.more());
        const auto decoded = mc::decode(
            {static_cast<const char*>(metadata.data()), metadata.size()}, sbk::edge::ipc::MessageKind::reply);
        ASSERT_TRUE(decoded.successful());
        const auto* reply = std::get_if<mc::CredentialBundleReply>(&decoded.value->payload);
        ASSERT_NE(reply, nullptr);
        transport::Credit lease(receive_budget, mc::credential_reply_cap);
        auto received = mc::support::receive_credential_frame(server, reply->descriptor, std::move(lease));
        ASSERT_TRUE(received.successful());
        const auto parsed = received.value->parse();
        ASSERT_TRUE(parsed.successful());
        ASSERT_EQ(parsed.value->count, 3U);
        EXPECT_EQ(received.value->bytes().size(), mc::credential_bundle_max_bytes);
        EXPECT_EQ(receive_budget.used(), mc::credential_reply_cap);
        received.value.reset();
        EXPECT_EQ(receive_budget.used(), 0U);
    }
    EXPECT_EQ(send_budget.used(), 0U);
}

}  // namespace
