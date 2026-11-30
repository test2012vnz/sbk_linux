#include <sbk_edge/platform/linux/vici_lab.hpp>
#include <sbk_edge/platform/linux/vici_lab_reply.hpp>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

extern "C" {
void sbk_edge_davici_test_set_marker(const void*, std::size_t);
unsigned int sbk_edge_davici_test_marker_wipes();
void sbk_edge_davici_test_clear_marker();
}

namespace sbk::edge::platform::linux_net {

struct ViciCredentialTestAccess {
    static bool attach(ViciLab& client, int socket) { return client.attach_fixture_socket(socket); }
};

}  // namespace sbk::edge::platform::linux_net

namespace {

using namespace std::chrono_literals;
using sbk::edge::platform::linux_net::ViciCertificateKind;
using sbk::edge::platform::linux_net::ViciCredentialStatus;
using sbk::edge::platform::linux_net::ViciKeyAlgorithm;
using sbk::edge::platform::linux_net::ViciKeyId;
using sbk::edge::platform::linux_net::ViciLab;
using Json = nlohmann::json;

constexpr std::string_view key_id_a = "1111111111111111111111111111111111111111";
constexpr std::string_view key_id_b = "2222222222222222222222222222222222222222";

enum class ReplyMode {
    key_ack, ack, reject, inventory, malformed_key_id, malformed_inventory, no_reply, close_prefix,
};

struct ObservedRequest {
    std::string command;
    std::map<std::string, std::string> fields;
    std::size_t prefix_bytes{};
};

bool wait_for(int fd, short events, std::chrono::steady_clock::time_point deadline) {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
        std::chrono::steady_clock::now());
    if (remaining <= 0ms) {
        return false;
    }
    pollfd ready{fd, events, 0};
    const auto timeout = static_cast<int>(std::min<std::int64_t>(remaining.count(), 2000));
    int result{};
    do {
        result = ::poll(&ready, 1, timeout);
    } while (result < 0 && errno == EINTR);
    return result > 0 && (ready.revents & (events | POLLERR | POLLHUP | POLLRDHUP)) != 0;
}

bool read_exact(int fd, std::uint8_t* bytes, std::size_t length) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    std::size_t offset{};
    while (offset < length) {
        if (!wait_for(fd, POLLIN, deadline)) {
            return false;
        }
        const auto count = ::recv(fd, bytes + offset, length - offset, 0);
        if (count == 0) {
            return false;
        }
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return false;
        }
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

bool write_exact(int fd, const std::uint8_t* bytes, std::size_t length) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    std::size_t offset{};
    while (offset < length) {
        if (!wait_for(fd, POLLOUT, deadline)) {
            return false;
        }
        const auto count = ::send(fd, bytes + offset, length - offset, MSG_NOSIGNAL);
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return false;
        }
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

bool parse_request(const std::vector<std::uint8_t>& body, ObservedRequest& request) {
    if (body.size() < 2 || body[0] != 0) {
        return false;
    }
    const auto command_size = static_cast<std::size_t>(body[1]);
    if (command_size > body.size() - 2) {
        return false;
    }
    request.command.assign(reinterpret_cast<const char*>(body.data() + 2), command_size);
    std::size_t offset = 2 + command_size;
    while (offset < body.size()) {
        if (body[offset++] != 3 || offset == body.size()) {
            return false;
        }
        const auto name_size = static_cast<std::size_t>(body[offset++]);
        if (name_size > body.size() - offset || body.size() - offset - name_size < 2) {
            return false;
        }
        std::string name(reinterpret_cast<const char*>(body.data() + offset), name_size);
        offset += name_size;
        std::uint16_t network_size{};
        std::memcpy(&network_size, body.data() + offset, sizeof(network_size));
        offset += sizeof(network_size);
        const auto value_size = static_cast<std::size_t>(ntohs(network_size));
        if (value_size > body.size() - offset) {
            return false;
        }
        request.fields.emplace(std::move(name), std::string(
            reinterpret_cast<const char*>(body.data() + offset), value_size));
        offset += value_size;
    }
    return true;
}

void append_value(std::vector<std::uint8_t>& body, std::string_view name, std::string_view value) {
    body.push_back(3);
    body.push_back(static_cast<std::uint8_t>(name.size()));
    body.insert(body.end(), name.begin(), name.end());
    const auto size = htons(static_cast<std::uint16_t>(value.size()));
    const auto* size_bytes = reinterpret_cast<const std::uint8_t*>(&size);
    body.insert(body.end(), size_bytes, size_bytes + sizeof(size));
    body.insert(body.end(), value.begin(), value.end());
}

std::vector<std::uint8_t> response_body(ReplyMode mode) {
    std::vector<std::uint8_t> body{1};
    switch (mode) {
        case ReplyMode::key_ack:
            append_value(body, "success", "yes");
            append_value(body, "id", key_id_a);
            break;
        case ReplyMode::ack:
            append_value(body, "success", "yes");
            break;
        case ReplyMode::reject:
            append_value(body, "success", "no");
            append_value(body, "errmsg", "request rejected");
            break;
        case ReplyMode::inventory:
        case ReplyMode::malformed_inventory: {
            body.push_back(4);
            constexpr std::string_view name = "keys";
            body.push_back(static_cast<std::uint8_t>(name.size()));
            body.insert(body.end(), name.begin(), name.end());
            for (const auto id : mode == ReplyMode::inventory
                     ? std::array<std::string_view, 2>{key_id_b, key_id_a}
                     : std::array<std::string_view, 2>{"invalid", key_id_a}) {
                body.push_back(5);
                const auto size = htons(static_cast<std::uint16_t>(id.size()));
                const auto* size_bytes = reinterpret_cast<const std::uint8_t*>(&size);
                body.insert(body.end(), size_bytes, size_bytes + sizeof(size));
                body.insert(body.end(), id.begin(), id.end());
            }
            body.push_back(6);
            break;
        }
        case ReplyMode::malformed_key_id:
            append_value(body, "success", "yes");
            append_value(body, "id", "not-a-key-id");
            break;
        case ReplyMode::no_reply:
        case ReplyMode::close_prefix:
            break;
    }
    return body;
}

class FakeViciPeer final {
public:
    explicit FakeViciPeer(ReplyMode mode, bool small_send_buffer = false) : mode_(mode) {
        int sockets[2]{-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sockets) != 0) {
            return;
        }
        client_fd_ = sockets[0];
        peer_fd_ = sockets[1];
        if (small_send_buffer) {
            const int bytes = 1024;
            (void)::setsockopt(client_fd_, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes));
        }
    }

    ~FakeViciPeer() { finish(); }
    FakeViciPeer(const FakeViciPeer&) = delete;
    FakeViciPeer& operator=(const FakeViciPeer&) = delete;

    int take_client_fd() noexcept { return std::exchange(client_fd_, -1); }

    void start() { worker_ = std::thread([this] { serve(); }); }

    void finish() {
        if (peer_fd_ >= 0) {
            (void)::shutdown(peer_fd_, SHUT_RDWR);
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        if (peer_fd_ >= 0) {
            ::close(peer_fd_);
            peer_fd_ = -1;
        }
        if (client_fd_ >= 0) {
            ::close(client_fd_);
            client_fd_ = -1;
        }
    }

    [[nodiscard]] const ObservedRequest& observed() const noexcept { return observed_; }

private:
    void serve() {
        if (peer_fd_ < 0) {
            return;
        }
        if (mode_ == ReplyMode::close_prefix) {
            std::array<std::uint8_t, 8> prefix{};
            if (read_exact(peer_fd_, prefix.data(), prefix.size())) {
                observed_.prefix_bytes = prefix.size();
            }
            (void)::shutdown(peer_fd_, SHUT_RDWR);
            return;
        }
        std::uint32_t network_size{};
        if (!read_exact(peer_fd_, reinterpret_cast<std::uint8_t*>(&network_size), sizeof(network_size))) {
            return;
        }
        const auto body_size = static_cast<std::size_t>(ntohl(network_size));
        if (body_size < 2 || body_size > 128 * 1024) {
            return;
        }
        std::vector<std::uint8_t> body(body_size);
        if (!read_exact(peer_fd_, body.data(), body.size()) || !parse_request(body, observed_) ||
            mode_ == ReplyMode::no_reply) {
            return;
        }
        const auto reply = response_body(mode_);
        const auto length = htonl(static_cast<std::uint32_t>(reply.size()));
        if (!write_exact(peer_fd_, reinterpret_cast<const std::uint8_t*>(&length), sizeof(length))) {
            return;
        }
        (void)write_exact(peer_fd_, reply.data(), reply.size());
    }

    ReplyMode mode_;
    int client_fd_{-1};
    int peer_fd_{-1};
    ObservedRequest observed_;
    std::thread worker_;
};

std::unique_ptr<ViciLab> make_client(FakeViciPeer& peer) {
    auto client = std::make_unique<ViciLab>(
        sbk::edge::platform::linux_net::NamespaceId{}, "/unused/vici-test.sock");
    const int socket = peer.take_client_fd();
    if (socket < 0 || !sbk::edge::platform::linux_net::ViciCredentialTestAccess::attach(*client, socket)) {
        if (socket >= 0) {
            ::close(socket);
        }
        return {};
    }
    peer.start();
    return client;
}

sbk::edge::platform::linux_net::Continue live_for(std::chrono::milliseconds duration) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    return [deadline] { return std::chrono::steady_clock::now() < deadline; };
}

std::array<char, 40> key_id(std::string_view text) {
    std::array<char, 40> id{};
    std::copy(text.begin(), text.end(), id.begin());
    return id;
}

TEST(ViciCredentialTransport, SendsBinaryKeyAndWipesRequestBuffer) {
    FakeViciPeer peer(ReplyMode::key_ack);
    auto client = make_client(peer);
    ASSERT_NE(client, nullptr);
    std::vector<char> key(8192, static_cast<char>(0x37));
    const std::array<char, 32> marker = [] {
        std::array<char, 32> value{};
        value.fill(static_cast<char>(0xA7));
        return value;
    }();
    std::copy(marker.begin(), marker.end(), key.begin() + 4096);
    key[17] = '\0';
    sbk_edge_davici_test_set_marker(marker.data(), marker.size());

    const auto reply = client->load_private_key(ViciKeyAlgorithm::ecdsa, key, live_for(1s));

    EXPECT_EQ(reply.status, ViciCredentialStatus::ok);
    ASSERT_EQ(reply.key_count, 1U);
    EXPECT_EQ(reply.key_ids[0], key_id(key_id_a));
    peer.finish();
    EXPECT_EQ(peer.observed().command, "load-key");
    EXPECT_EQ(peer.observed().fields.at("type"), "ecdsa");
    EXPECT_EQ(peer.observed().fields.at("data"), std::string(key.begin(), key.end()));
    EXPECT_GE(sbk_edge_davici_test_marker_wipes(), 1U);
    sbk_edge_davici_test_clear_marker();
}

TEST(ViciCredentialTransport, SortsBoundedInventoryAndUnloadsTypedId) {
    FakeViciPeer list_peer(ReplyMode::inventory);
    auto list_client = make_client(list_peer);
    ASSERT_NE(list_client, nullptr);
    const auto inventory = list_client->list_private_keys(live_for(1s));
    ASSERT_EQ(inventory.status, ViciCredentialStatus::ok);
    ASSERT_EQ(inventory.key_count, 2U);
    EXPECT_EQ(inventory.key_ids[0], key_id(key_id_a));
    EXPECT_EQ(inventory.key_ids[1], key_id(key_id_b));
    list_peer.finish();
    EXPECT_EQ(list_peer.observed().command, "get-keys");

    FakeViciPeer unload_peer(ReplyMode::ack);
    auto unload_client = make_client(unload_peer);
    ASSERT_NE(unload_client, nullptr);
    const auto unloaded = unload_client->unload_private_key(key_id(key_id_a), live_for(1s));
    EXPECT_EQ(unloaded.status, ViciCredentialStatus::ok);
    unload_peer.finish();
    EXPECT_EQ(unload_peer.observed().command, "unload-key");
    EXPECT_EQ(unload_peer.observed().fields.at("id"), key_id_a);
}

TEST(ViciCredentialTransport, EncodesCertificateKindAndFiltersDaemonRejection) {
    FakeViciPeer certificate_peer(ReplyMode::ack);
    auto certificate_client = make_client(certificate_peer);
    ASSERT_NE(certificate_client, nullptr);
    const std::array<char, 5> certificate{'d', '\0', 'e', 'r', '1'};
    const auto loaded = certificate_client->load_certificate(
        ViciCertificateKind::issuer, certificate, live_for(1s));
    EXPECT_EQ(loaded.status, ViciCredentialStatus::ok);
    certificate_peer.finish();
    EXPECT_EQ(certificate_peer.observed().command, "load-cert");
    EXPECT_EQ(certificate_peer.observed().fields.at("type"), "X509");
    EXPECT_EQ(certificate_peer.observed().fields.at("flag"), "CA");
    EXPECT_EQ(certificate_peer.observed().fields.at("data"),
              std::string(certificate.begin(), certificate.end()));

    FakeViciPeer reject_peer(ReplyMode::reject);
    auto reject_client = make_client(reject_peer);
    ASSERT_NE(reject_client, nullptr);
    const std::array<char, 4> key{'t', 'e', 's', 't'};
    const auto rejected = reject_client->load_private_key(
        ViciKeyAlgorithm::rsa, key, live_for(1s));
    EXPECT_EQ(rejected.status, ViciCredentialStatus::rejected);
    EXPECT_EQ(rejected.key_count, 0U);
    EXPECT_NE(reject_client->epoch(), 0U);
    reject_peer.finish();
}

TEST(ViciCredentialTransport, CancelsBeforeQueueAndRejectsOversizedOrInvalidInputs) {
    FakeViciPeer peer(ReplyMode::no_reply);
    auto client = make_client(peer);
    ASSERT_NE(client, nullptr);
    std::vector<char> oversized(
        sbk::edge::platform::linux_net::ViciCredentialLimits::private_key_bytes + 1, 'k');
    EXPECT_EQ(client->load_private_key(ViciKeyAlgorithm::rsa, oversized, live_for(1s)).status,
              ViciCredentialStatus::invalid_input);
    EXPECT_EQ(client->load_certificate(ViciCertificateKind::leaf, oversized, live_for(1s)).status,
              ViciCredentialStatus::invalid_input);
    EXPECT_EQ(client->unload_private_key(ViciKeyId{}, live_for(1s)).status,
              ViciCredentialStatus::invalid_input);
    EXPECT_EQ(client->request("load-key", Json{{"type", "rsa"}, {"data", "must-use-typed-api"}},
                              live_for(1s)), nullptr);

    std::array<char, 64> key{};
    key.fill(static_cast<char>(0xD3));
    sbk_edge_davici_test_set_marker(key.data(), key.size());
    unsigned int checks{};
    const auto cancelled = client->load_private_key(ViciKeyAlgorithm::rsa, key,
        [&checks] { return ++checks == 1; });
    EXPECT_EQ(cancelled.status, ViciCredentialStatus::cancelled);
    peer.finish();
    EXPECT_TRUE(peer.observed().command.empty());
    EXPECT_GE(sbk_edge_davici_test_marker_wipes(), 1U);
    sbk_edge_davici_test_clear_marker();
}

TEST(ViciCredentialTransport, FencesMalformedRepliesAndLostAcknowledgement) {
    FakeViciPeer malformed_peer(ReplyMode::malformed_key_id);
    auto malformed_client = make_client(malformed_peer);
    ASSERT_NE(malformed_client, nullptr);
    const std::array<char, 8> key{'d', 'e', 'r', '\0', 'x', 'y', 'z', '1'};
    const auto malformed = malformed_client->load_private_key(
        ViciKeyAlgorithm::ecdsa, key, live_for(1s));
    EXPECT_EQ(malformed.status, ViciCredentialStatus::reconcile_required);
    EXPECT_EQ(malformed_client->epoch(), 0U);
    malformed_peer.finish();

    FakeViciPeer timeout_peer(ReplyMode::no_reply);
    auto timeout_client = make_client(timeout_peer);
    ASSERT_NE(timeout_client, nullptr);
    std::array<char, 64> secret{};
    secret.fill(static_cast<char>(0xB9));
    sbk_edge_davici_test_set_marker(secret.data(), secret.size());
    const auto timeout = timeout_client->load_private_key(
        ViciKeyAlgorithm::rsa, secret, live_for(40ms));
    EXPECT_EQ(timeout.status, ViciCredentialStatus::reconcile_required);
    EXPECT_EQ(timeout_client->peer_epoch(), 0U);
    timeout_peer.finish();
    EXPECT_GE(sbk_edge_davici_test_marker_wipes(), 1U);
    sbk_edge_davici_test_clear_marker();
}

TEST(ViciCredentialTransport, FencesPartialSendAndWipesQueuedKey) {
    FakeViciPeer peer(ReplyMode::close_prefix, true);
    auto client = make_client(peer);
    ASSERT_NE(client, nullptr);
    std::vector<char> key(
        sbk::edge::platform::linux_net::ViciCredentialLimits::private_key_bytes, 'r');
    const std::array<char, 32> marker = [] {
        std::array<char, 32> value{};
        value.fill(static_cast<char>(0xE5));
        return value;
    }();
    std::copy(marker.begin(), marker.end(), key.begin() + 4096);
    sbk_edge_davici_test_set_marker(marker.data(), marker.size());
    const auto reply = client->load_private_key(ViciKeyAlgorithm::rsa, key, live_for(1s));
    EXPECT_EQ(reply.status, ViciCredentialStatus::reconcile_required);
    peer.finish();
    EXPECT_EQ(peer.observed().prefix_bytes, 8U);
    EXPECT_GE(sbk_edge_davici_test_marker_wipes(), 1U);
    sbk_edge_davici_test_clear_marker();
}

TEST(ViciCredentialTransport, RejectsMalformedInventory) {
    FakeViciPeer peer(ReplyMode::malformed_inventory);
    auto client = make_client(peer);
    ASSERT_NE(client, nullptr);
    const auto reply = client->list_private_keys(live_for(1s));
    EXPECT_EQ(reply.status, ViciCredentialStatus::reconcile_required);
    EXPECT_EQ(client->epoch(), 0U);
    peer.finish();
}

}  // namespace
