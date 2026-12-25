#pragma once
#include <sbk_edge/platform/linux/emmc_boot_state.hpp>
#include <sbk_edge/platform/linux/ota_staging.hpp>
#include <sbk_edge/update/release_manifest.hpp>
#include <string>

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
struct SignedImageDigest {
    update::Digest sha256{};
    std::uint64_t bytes{};
};
struct HorusSignedPayloads {
    EmmcBootSlot target{};
    SignedImageDigest fit, rootfs;
};
enum class HorusImage { fit, rootfs };
inline constexpr std::size_t horus_retained_evidence_max_bytes = 256 * 1024;
class HorusExtractedImages final {
public:
    ~HorusExtractedImages();
    HorusExtractedImages(const HorusExtractedImages&) = delete;
    HorusExtractedImages& operator=(const HorusExtractedImages&) = delete;
    [[nodiscard]] int fit_fd() const noexcept;
    [[nodiscard]] int rootfs_fd() const noexcept;
private:
    friend class SignatureVerifiedRelease;
    HorusExtractedImages(int fit, int rootfs) noexcept : fit_(fit), rootfs_(rootfs) {}
    int fit_, rootfs_;
};
struct HorusExtractionResult {
    ReleaseVerifyError error{ReleaseVerifyError::none};
    std::unique_ptr<HorusExtractedImages> images;
    int child_exit_code{};
};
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
    [[nodiscard]] const std::optional<HorusSignedPayloads>& horus_payloads() const noexcept;
    [[nodiscard]] const std::shared_ptr<const StagedArtifact>& artifact() const noexcept;
    [[nodiscard]] const ArtifactIdentity& bundle_identity() const noexcept;
    [[nodiscard]] bool retained_horus_evidence() const noexcept;
    [[nodiscard]] std::optional<std::string> make_horus_evidence(const update::UpdateWindow&) const;
    [[nodiscard]] ReleaseVerifyError check(const update::UpdateWindow&) const;
    // Extracts only signed fixed Horus members into sealed, read-only descriptors.
    [[nodiscard]] HorusExtractionResult extract_horus_images(const update::UpdateWindow&) const;
    // The borrowed sealed descriptor is valid only for the synchronous consumer.
    [[nodiscard]] HorusExtractionResult with_horus_image(HorusImage, const update::UpdateWindow&,
        const std::function<void(int)>& consumer) const;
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
    [[nodiscard]] ReleaseVerifyResult verify_horus_evidence(std::shared_ptr<const StagedArtifact>,
        const ArtifactIdentity& expected_bundle, const update::UpdateWindow&) const;
private:
    [[nodiscard]] ReleaseVerifyResult verify_impl(std::shared_ptr<const StagedArtifact>, const ArtifactIdentity*,
        const update::UpdateWindow&) const;
    ReleaseVerifierPolicy policy_;
};
}
