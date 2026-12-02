#pragma once
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/update/backend.hpp>
#include <filesystem>
#include <memory>

namespace sbk::edge::platform::linux {
inline constexpr std::uint32_t staged_artifact_metadata_version = 1;
struct ArtifactIdentity {
    update::Identity job{};
    update::Digest sha256{};
    std::uint64_t bytes{};
    bool operator==(const ArtifactIdentity&) const = default;
};
struct StagingLimits {
    std::uint64_t maximum_artifact_bytes{}, quota_bytes{}, reserve_free_bytes{};
};
[[nodiscard]] bool valid_staging_limits(StagingLimits) noexcept;
enum class StagingError { none, invalid_input, unsafe, busy, limit, no_space, io, missing,
    recovery_required, hash_mismatch, window_closed, commit_indeterminate };
// Serial updater-owner adapter, no callbacks or state mutex. Same close contract
// as LinuxFileIo: even a failing close consumes its descriptor.
class StagingIo : public LinuxFileIo {
public:
    virtual std::ptrdiff_t read_at(int fd, char*, std::size_t, std::uint64_t offset);
    virtual int publish(int root, const char* from, const char* to);
};
struct StagingState;
class ArtifactStaging;
// Immutable identity + borrowed READONLY native FD. Keep the shared pin alive
// until every child/consumer of that FD is quiesced. This is NOT signed/admitted.
class StagedArtifact final {
public:
    ~StagedArtifact();
    StagedArtifact(const StagedArtifact&) = delete;
    StagedArtifact& operator=(const StagedArtifact&) = delete;
    [[nodiscard]] const ArtifactIdentity& identity() const noexcept;
    [[nodiscard]] int borrow_native_fd() const noexcept;
    [[nodiscard]] StagingError check(const update::UpdateWindow&) const;
private:
    friend class ArtifactStaging;
    friend class LinuxReleaseVerifier;
    [[nodiscard]] int borrow_owner_lock_fd() const noexcept;
    struct Impl;
    explicit StagedArtifact(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
struct StagingResult {
    StagingError error{StagingError::none};
    std::shared_ptr<const StagedArtifact> artifact;
};
struct StagingOpen;
class ArtifactStaging final {
public:
    ~ArtifactStaging();
    ArtifactStaging(const ArtifactStaging&) = delete;
    ArtifactStaging& operator=(const ArtifactStaging&) = delete;
    [[nodiscard]] StagingResult import_file(int readonly_source, const ArtifactIdentity&, const update::UpdateWindow&);
    [[nodiscard]] StagingResult acquire(const ArtifactIdentity&, const update::UpdateWindow&);
    [[nodiscard]] StagingError discard(const ArtifactIdentity&, const update::UpdateWindow&);
    // Only incomplete incoming/discarded paths; ready is never deleted here.
    [[nodiscard]] StagingError recover(const update::UpdateWindow&);
private:
    friend StagingOpen open_artifact_staging(const std::filesystem::path&, StagingLimits, std::shared_ptr<StagingIo>);
    explicit ArtifactStaging(std::shared_ptr<StagingState>);
    std::shared_ptr<StagingState> state_;
};
struct StagingOpen { std::unique_ptr<ArtifactStaging> store; StagingError error{StagingError::none}; };
// Provision root first: canonical absolute, 0700/euid, trusted ancestors, no
// symlinks. Only owner.lock, incoming/ready/discarded fixed names are allowed.
[[nodiscard]] StagingOpen open_artifact_staging(const std::filesystem::path&, StagingLimits, std::shared_ptr<StagingIo> = {});
}
