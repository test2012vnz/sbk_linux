#pragma once
#include <sbk_edge/platform/linux/ota_staging.hpp>
#include <sbk_edge/update/release_manifest.hpp>

namespace sbk::edge::platform::linux {
struct VerifierFile { std::filesystem::path path; update::Digest sha256{}; };
// Trusted bootstrap policy, never loaded from bundle/caller JSON by this API.
struct ReleaseVerifierPolicy {
    VerifierFile reader, sandbox, unsquashfs, keyring;
    std::filesystem::path library_directory;
    std::int64_t maximum_wall_ms{30000};
};
enum class ReleaseVerifyError { none, invalid_policy, staging_changed, input_changed, io, window_closed,
    output_limit, child_failed, reader_protocol, manifest_hash, invalid_manifest, metadata_mismatch, certificate_time };
class LinuxReleaseVerifier;
// Authenticated release content, NOT target compatibility, admission or install.
// Cannot deserialize a JSON report into this type. Keeps all pins alive.
class SignatureVerifiedRelease final {
public:
    ~SignatureVerifiedRelease();
    SignatureVerifiedRelease(const SignatureVerifiedRelease&) = delete;
    SignatureVerifiedRelease& operator=(const SignatureVerifiedRelease&) = delete;
    [[nodiscard]] const update::ReleaseDocument& document() const noexcept;
    [[nodiscard]] const update::Digest& rauc_manifest_sha256() const noexcept;
    [[nodiscard]] const std::shared_ptr<const StagedArtifact>& artifact() const noexcept;
    [[nodiscard]] ReleaseVerifyError check(const update::UpdateWindow&) const;
private:
    friend class LinuxReleaseVerifier;
    struct Impl;
    explicit SignatureVerifiedRelease(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
struct ReleaseVerifyResult {
    ReleaseVerifyError error{ReleaseVerifyError::none};
    std::shared_ptr<const SignatureVerifiedRelease> release;
    int child_exit_code{};
};
class LinuxReleaseVerifier final {
public:
    explicit LinuxReleaseVerifier(ReleaseVerifierPolicy policy) : policy_(std::move(policy)) {}
    [[nodiscard]] ReleaseVerifyResult verify(std::shared_ptr<const StagedArtifact>, const update::UpdateWindow&) const;
private:
    ReleaseVerifierPolicy policy_;
};
}
