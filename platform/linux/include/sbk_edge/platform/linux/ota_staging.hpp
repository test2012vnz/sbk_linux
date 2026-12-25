#pragma once
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/update/backend.hpp>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace sbk::edge::platform::linux {
inline constexpr std::uint32_t staged_artifact_metadata_version = 1;
struct ArtifactIdentity {
    update::Identity job{};
    update::Digest sha256{};
    std::uint64_t bytes{};
    bool operator==(const ArtifactIdentity&) const = default;
};
struct StagedArtifactNodes {
    FileNodeId root, owner_lock, artifact;
};
struct StagingLimits {
    std::uint64_t maximum_artifact_bytes{}, quota_bytes{}, reserve_free_bytes{};
};
[[nodiscard]] bool valid_staging_limits(StagingLimits) noexcept;
enum class StagingError { none, invalid_input, unsafe, busy, limit, no_space, io, missing,
    recovery_required, hash_mismatch, window_closed, commit_indeterminate, transfer_interrupted };
enum class StagingAccess { owner, inspect, existing_owner, retained_reader };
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
    [[nodiscard]] std::optional<StagedArtifactNodes> nodes() const noexcept;
    [[nodiscard]] StagingError check(const update::UpdateWindow&) const;
private:
    friend class ArtifactStaging;
    friend class LinuxReleaseVerifier;
    friend class SignatureVerifiedRelease;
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
    using ByteSink = std::function<bool(std::span<const char>)>;
    using StreamProducer = std::function<bool(const ByteSink&)>;
    ~ArtifactStaging();
    ArtifactStaging(const ArtifactStaging&) = delete;
    ArtifactStaging& operator=(const ArtifactStaging&) = delete;
    [[nodiscard]] StagingResult import_file(int readonly_source, const ArtifactIdentity&, const update::UpdateWindow&);
    // Adopt the owner-only incoming.raucb on the same filesystem, resuming a
    // prior rename without creating a second copy of the candidate.
    [[nodiscard]] StagingResult adopt_incoming(const std::filesystem::path& private_source_directory,
        const ArtifactIdentity&, const update::UpdateWindow&);
    // The producer calls the sink synchronously and returns true only after a
    // complete transport. A partial or failed stream can only leave incoming.
    [[nodiscard]] StagingResult import_stream(const ArtifactIdentity&, const update::UpdateWindow&, const StreamProducer&);
    [[nodiscard]] StagingResult acquire(const ArtifactIdentity&, const update::UpdateWindow&);
    // Pin a small retained record described by its own protected index. The
    // caller must still authenticate the record and bind it to its original job.
    [[nodiscard]] StagingResult acquire_retained_record(const update::Identity&, const update::UpdateWindow&);
    // Checks published metadata and payload presence only. Use acquire to verify the bytes.
    [[nodiscard]] StagingError ready_status(const ArtifactIdentity&, const update::UpdateWindow&) const;
    [[nodiscard]] StagingError discard(const ArtifactIdentity&, const update::UpdateWindow&);
    // Maintenance after a committed retirement checkpoint. Reopens only the
    // exact existing root/lock and authenticates every payload still present.
    [[nodiscard]] StagingError reclaim_retired(const ArtifactIdentity&, const StagedArtifactNodes&, const update::UpdateWindow&);
    // Only incomplete incoming/discarded paths; ready is never deleted here.
    [[nodiscard]] StagingError recover(const update::UpdateWindow&);
private:
    friend StagingOpen open_artifact_staging(const std::filesystem::path&, StagingLimits, std::shared_ptr<StagingIo>, StagingAccess);
    explicit ArtifactStaging(std::shared_ptr<StagingState>);
    [[nodiscard]] StagingResult import(const ArtifactIdentity&, const update::UpdateWindow&,
        const std::function<StagingError(int)>&, const std::function<StagingError()>& precheck = {});
    std::shared_ptr<StagingState> state_;
};
struct StagingOpen { std::unique_ptr<ArtifactStaging> store; StagingError error{StagingError::none}; };
// Provision root first: canonical absolute, 0700/euid, trusted ancestors, no
// symlinks. Only owner.lock, incoming/ready/discarded fixed names are allowed.
[[nodiscard]] StagingOpen open_artifact_staging(const std::filesystem::path&, StagingLimits, std::shared_ptr<StagingIo> = {});
// Inspection and existing-owner access pin an existing lock without creating
// or syncing it on open. Only existing-owner access permits reclaim_retired.
// A retained_reader shares the lease on bounded read-only evidence records.
[[nodiscard]] StagingOpen open_artifact_staging(const std::filesystem::path&, StagingLimits,
    std::shared_ptr<StagingIo>, StagingAccess);
}
