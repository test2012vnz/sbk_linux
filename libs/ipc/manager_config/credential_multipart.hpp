#pragma once
#include <sbk_edge/ipc/manager_config/credential_bundle.hpp>
#include "../transport/common.hpp"
#include <zmq.hpp>

namespace sbk::edge::ipc::manager_config::support {
class CredentialSecretFrame final : public CredentialBundleLease {
public:
    CredentialSecretFrame(transport::Credit&&, zmq::message_t&&, CredentialBundleDescriptor) noexcept;
    ~CredentialSecretFrame();
    CredentialSecretFrame(const CredentialSecretFrame&) = delete;
    CredentialSecretFrame& operator=(const CredentialSecretFrame&) = delete;
    CredentialSecretFrame(CredentialSecretFrame&&) noexcept;
    CredentialSecretFrame& operator=(CredentialSecretFrame&&) = delete;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept override;
    // Entry spans returned here borrow this frame and must not outlive it.
    [[nodiscard]] CredentialBundleResult parse() const noexcept override;
private:
    transport::Credit credit_;
    zmq::message_t frame_;
    CredentialBundleDescriptor descriptor_;
};

// Receives and validates the binary frame after a decoded metadata frame with SNDMORE.
// The passed credit must cover the complete reply and outlive the returned frame.
[[nodiscard]] Result<CredentialSecretFrame> receive_credential_frame(
    zmq::socket_t&, const CredentialBundleDescriptor&, transport::Credit&&) noexcept;
void wipe_secret_frame(zmq::message_t&) noexcept;
class SecretMessageWiper final {
public:
    explicit SecretMessageWiper(zmq::message_t& frame) noexcept : frame_(frame) {}
    ~SecretMessageWiper() { wipe_secret_frame(frame_); }
    SecretMessageWiper(const SecretMessageWiper&) = delete;
    SecretMessageWiper& operator=(const SecretMessageWiper&) = delete;
private:
    zmq::message_t& frame_;
};
// Bounded drain for malformed multipart messages. Every consumed part is wiped.
[[nodiscard]] bool drain_and_wipe(zmq::socket_t&, bool more,
    std::size_t max_bytes = 160U * 1024U) noexcept;
}  // namespace sbk::edge::ipc::manager_config::support
