#pragma once

#include <sbk_edge/platform/linux/netlink_ipv4.hpp>

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace sbk::edge::platform::linux_net {

struct ViciLabReply;

struct ViciCredentialLimits {
    static constexpr std::size_t private_key_bytes = 32 * 1024;
    static constexpr std::size_t certificate_bytes = 16 * 1024;
    static constexpr std::size_t key_count = 8;
};

enum class ViciKeyAlgorithm { rsa, ecdsa };
enum class ViciCertificateKind { leaf, issuer, crl };
enum class ViciCredentialStatus {
    ok, invalid_input, unavailable, cancelled, rejected, reconcile_required,
};

// A lowercase hexadecimal public-key identifier, meaningful in its peer epoch.
using ViciKeyId = std::array<char, 40>;

struct ViciCredentialReply {
    ViciCredentialStatus status{ViciCredentialStatus::unavailable};
    std::uint64_t socket_epoch{};
    std::uint64_t peer_epoch{};
    std::array<ViciKeyId, ViciCredentialLimits::key_count> key_ids{};
    std::size_t key_count{};
    [[nodiscard]] bool ok() const noexcept { return status == ViciCredentialStatus::ok; }
};

// Root launcher pins the daemon process and verifies its network namespace
// before handing these values to the unprivileged network owner.
struct ManagedViciPeer { int pid{}, pidfd{-1}; };

// Executor-owned client for a dedicated charon socket in a pinned namespace.
class ViciLab final {
public:
    ViciLab(NamespaceId, std::filesystem::path socket, ManagedViciPeer = {});
    ~ViciLab();

    [[nodiscard]] bool connect(const Continue&);
    void disconnect() noexcept;
    [[nodiscard]] std::uint64_t epoch() const noexcept;
    [[nodiscard]] std::uint64_t peer_epoch() const noexcept;
    // Generic non-credential operations. Credential commands must use typed methods below.
    [[nodiscard]] std::unique_ptr<ViciLabReply> request(const char* command, const nlohmann::json& request,
                                                       const Continue&, const char* event = nullptr);
    // Borrowed synchronous input. The caller owns its lifetime and cleanup.
    // A reconcile_required result closes the socket and carries no key IDs.
    [[nodiscard]] ViciCredentialReply load_private_key(ViciKeyAlgorithm, std::span<const char>,
                                                       const Continue&);
    [[nodiscard]] ViciCredentialReply load_certificate(ViciCertificateKind, std::span<const char>,
                                                       const Continue&);
    [[nodiscard]] ViciCredentialReply list_private_keys(const Continue&);
    [[nodiscard]] ViciCredentialReply unload_private_key(const ViciKeyId&, const Continue&);

private:
#ifdef SBK_EDGE_TEST_VICI_CREDENTIAL
    friend struct ViciCredentialTestAccess;
    bool attach_fixture_socket(int fd);
#endif
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::platform::linux_net
