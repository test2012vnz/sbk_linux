#include "credential_multipart.hpp"
#include <openssl/crypto.h>
#include <chrono>

namespace sbk::edge::ipc::manager_config::support {
namespace {
constexpr unsigned multipart_drain_max_frames = 8;
constexpr auto multipart_drain_timeout = std::chrono::milliseconds(5);

bool valid_descriptor(const CredentialBundleDescriptor& descriptor) noexcept {
    constexpr auto minimum = credential_bundle_header_bytes +
        credential_bundle_min_entries * (credential_bundle_entry_header_bytes + 1U);
    return descriptor.version == credential_bundle_version && descriptor.total_bytes >= minimum &&
        descriptor.total_bytes <= credential_bundle_max_bytes;
}
}

CredentialSecretFrame::CredentialSecretFrame(transport::Credit&& credit, zmq::message_t&& frame,
    CredentialBundleDescriptor descriptor) noexcept
    : credit_(std::move(credit)), frame_(std::move(frame)), descriptor_(descriptor) {}
CredentialSecretFrame::~CredentialSecretFrame() { wipe_secret_frame(frame_); }
CredentialSecretFrame::CredentialSecretFrame(CredentialSecretFrame&& other) noexcept
    : credit_(std::move(other.credit_)), frame_(std::move(other.frame_)), descriptor_(other.descriptor_) {}
std::span<const std::byte> CredentialSecretFrame::bytes() const noexcept {
    return {static_cast<const std::byte*>(frame_.data()), frame_.size()};
}
CredentialBundleResult CredentialSecretFrame::parse() const noexcept {
    return parse_credential_bundle(bytes(), descriptor_);
}

void wipe_secret_frame(zmq::message_t& frame) noexcept {
    if (frame.size() != 0) { OPENSSL_cleanse(frame.data(), frame.size()); }
}
bool drain_and_wipe(zmq::socket_t& socket, bool more, std::size_t max_bytes) noexcept {
    const auto end = std::chrono::steady_clock::now() + multipart_drain_timeout;
    std::size_t bytes{};
    for (unsigned count = 0; more && count < multipart_drain_max_frames &&
        std::chrono::steady_clock::now() < end; ++count) {
        zmq::message_t part;
        SecretMessageWiper wiper(part);
        try {
            if (!socket.recv(part, zmq::recv_flags::dontwait)) { return false; }
        } catch (...) { return false; }
        const auto size = part.size();
        const bool within_limit = size <= max_bytes - bytes;
        more = part.more();
        if (!within_limit) { return false; }
        bytes += size;
    }
    return !more;
}

Result<CredentialSecretFrame> receive_credential_frame(zmq::socket_t& socket,
    const CredentialBundleDescriptor& descriptor, transport::Credit&& credit) noexcept {
    try {
        transport::Credit owned_credit(std::move(credit));
        zmq::message_t frame;
        SecretMessageWiper wiper(frame);
        if (!socket.recv(frame, zmq::recv_flags::dontwait)) { return {{}, CodecError::malformed_wire}; }
        const auto extra_frames = frame.more();
        if (extra_frames) {
            const auto remaining = frame.size() <= 160U * 1024U ? 160U * 1024U - frame.size() : 0U;
            if (!drain_and_wipe(socket, true, remaining)) { return {{}, CodecError::malformed_wire}; }
            return {{}, CodecError::malformed_wire};
        }
        if (!valid_descriptor(descriptor)) {
            return {{}, CodecError::invalid_message};
        }
        if (!owned_credit || descriptor.total_bytes > owned_credit.size) {
            return {{}, CodecError::resource_limit};
        }
        if (frame.size() != descriptor.total_bytes) {
            return {{}, CodecError::malformed_wire};
        }
        const auto parsed = parse_credential_bundle(
            {static_cast<const std::byte*>(frame.data()), frame.size()}, descriptor);
        if (!parsed.successful()) {
            return {{}, CodecError::malformed_wire};
        }
        return {CredentialSecretFrame{std::move(owned_credit), std::move(frame), descriptor}, {}};
    } catch (...) { return {{}, CodecError::malformed_wire}; }
}
}  // namespace sbk::edge::ipc::manager_config::support
