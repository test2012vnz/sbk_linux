#pragma once

#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/root_job_records.hpp>
#include <sbk_edge/platform/linux/boot_source.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <string_view>

namespace sbk::edge::rauc_config_branch_writer {class ReleaseProofIssuer;}
namespace sbk::edge::update {
class HorusReleaseProofIssuer;
struct RootJobBrokerPeer {
    std::int32_t pid{};
    std::uint32_t uid{},gid{};
};
enum class RootJobBrokerError { none, invalid, denied, expired, disconnected, io };
enum class RootBranchWrite { hold_source, prepare, recover, release_source };
enum class RootBranchReleaseBoot { target, fallback };
enum class RootBranchPreflight { none, release_ready_pending };
struct RootBranchWriteScope {
    RootBranchWrite action{};
    storage::ConfigBranchForkPlan plan;
    std::string operation_id, trace_id, actor_id, registry_id, reset_epoch, active_branch_id;
    std::uint64_t reset_generation{}, registry_revision{};
    storage::ConfigVersion active_version;
    bool operator==(const RootBranchWriteScope&) const = default;
};
class RootBranchReleaseProof final {
public:
    [[nodiscard]] bool check(RootBranchReleaseBoot,const RootConfigReservation&,const RootJobRecordSession&,
        const platform::linux::ObservedLinuxBoot&,const UpdateWindow&) const noexcept;
private:
    friend class sbk::edge::rauc_config_branch_writer::ReleaseProofIssuer;
    friend class HorusReleaseProofIssuer;
    RootBranchReleaseProof(std::shared_ptr<const RootConfigReservation>,std::shared_ptr<RootJobRecordSession>,
        std::shared_ptr<const platform::linux::ObservedLinuxBoot>,RootBranchReleaseBoot,std::function<bool(const UpdateWindow&)>);
    const std::shared_ptr<const RootConfigReservation> metadata_;
    const std::shared_ptr<RootJobRecordSession> records_;
    const std::shared_ptr<const platform::linux::ObservedLinuxBoot> boot_;
    const RootBranchReleaseBoot release_boot_;
    const std::function<bool(const UpdateWindow&)> recheck_;
};
struct RootBranchReaders {
    std::shared_ptr<const platform::linux::ObservedLinuxBoot> boot;
    std::shared_ptr<const platform::linux::VerifiedInstalledPair> installed;
    std::shared_ptr<const platform::linux::SignatureVerifiedRelease> candidate;
    std::shared_ptr<const RootBranchReleaseProof> release{};
};
class RootJobBrokerLease;
struct RootJobBrokerResult {
    RootJobBrokerError error{RootJobBrokerError::invalid};
    std::shared_ptr<const RootJobBrokerLease> lease;
};

// Trusted assembly provides a connected AF_UNIX/SOCK_SEQPACKET pair and turns
// SO_PASSCRED on at both endpoints before handing either to its process.
// Each call borrows its descriptor and holds a close-on-exec duplicate.
// Assembly closes its extra copies so that peer exit signals revocation.
// The lease attests to resource ownership for this plan. COW and boot
// admission require their own evidence.
// Optional preflight on the same channel: Manager signals that bootstrap has
// released its locks; Root authenticates slow inputs, then signals completion.
// Completion waits for the actual lease challenge to be queued before Root
// samples boot. These messages grant no authority and never extend a lease.
// Each deadline is bounded to 30 seconds. All participants must opt in.
[[nodiscard]] RootJobBrokerError request_root_job_preflight(int, RootJobBrokerPeer,
    std::chrono::steady_clock::time_point, std::stop_token={}) noexcept;
[[nodiscard]] RootJobBrokerError accept_root_job_preflight(int, RootJobBrokerPeer,
    std::chrono::steady_clock::time_point, std::stop_token={}) noexcept;
[[nodiscard]] RootJobBrokerError complete_root_job_preflight(int, RootJobBrokerPeer,
    std::chrono::steady_clock::time_point, std::stop_token={}) noexcept;
[[nodiscard]] RootJobBrokerResult issue_root_job_lease(int, RootJobBrokerPeer, RootConfigPublisher&,
    std::shared_ptr<const RootConfigReservation>, std::shared_ptr<RootJobRecordSession>,
    std::chrono::steady_clock::time_point, std::stop_token={}) noexcept;
[[nodiscard]] RootJobBrokerResult request_root_job_lease(int, RootJobBrokerPeer, std::string_view plan_sha256,
    std::chrono::steady_clock::time_point, std::stop_token={}) noexcept;
// Writer grants use a separate versioned frame. The Root side requires the
// measured boot, both signed retained slot trees and the authenticated
// candidate before it can endorse an exact registry operation.
// release_ready_pending requires an accepted preflight on this connection.
// The broker sends Ready after validating release inputs under its deadline.
[[nodiscard]] RootJobBrokerResult issue_root_branch_write_lease(int, RootJobBrokerPeer, RootConfigPublisher&,
    std::shared_ptr<const RootConfigReservation>, std::shared_ptr<RootJobRecordSession>,
    RootBranchWriteScope, RootBranchReaders, const UpdateWindow&, RootBranchPreflight=RootBranchPreflight::none) noexcept;
[[nodiscard]] RootJobBrokerResult request_root_branch_write_lease(int, RootJobBrokerPeer, RootBranchWriteScope,
    std::chrono::steady_clock::time_point, std::stop_token={}) noexcept;

class RootJobBrokerLease final {
public:
    ~RootJobBrokerLease();
    RootJobBrokerLease(const RootJobBrokerLease&)=delete;
    RootJobBrokerLease& operator=(const RootJobBrokerLease&)=delete;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool permits(std::string_view plan_sha256) const noexcept;
    [[nodiscard]] bool owns(const RootConfigReservation&, const RootJobRecordSession&, std::string_view plan_sha256) const noexcept;
    [[nodiscard]] const RootBranchWriteScope* branch_write_scope() const noexcept;
    [[nodiscard]] const RootBranchWriteScope* issued_branch_write_scope() const noexcept;
    [[nodiscard]] bool writer_attached() const noexcept;
    // Manager calls this once after installing the scope in its authority.
    // Root waits for the credential-bound challenge echo before it sends IPC.
    [[nodiscard]] bool acknowledge_writer_attachment() const noexcept;
    [[nodiscard]] std::chrono::steady_clock::time_point deadline() const noexcept;
    // Serial coordinator recheck before irreversible effect. Fences already
    // observable disconnection even if the background monitor has not run.
    [[nodiscard]] bool check_connection() const noexcept;
    // Root dispatch only. Revalidate protected release evidence serially
    // immediately before the Manager command is sent.
    [[nodiscard]] bool check_branch_write(const UpdateWindow&) const noexcept;
private:
    friend RootJobBrokerResult issue_root_job_lease(int,RootJobBrokerPeer,RootConfigPublisher&,
        std::shared_ptr<const RootConfigReservation>,std::shared_ptr<RootJobRecordSession>,
        std::chrono::steady_clock::time_point,std::stop_token) noexcept;
    friend RootJobBrokerResult request_root_job_lease(int,RootJobBrokerPeer,std::string_view,
        std::chrono::steady_clock::time_point,std::stop_token) noexcept;
    friend RootJobBrokerResult issue_root_branch_write_lease(int,RootJobBrokerPeer,RootConfigPublisher&,
        std::shared_ptr<const RootConfigReservation>,std::shared_ptr<RootJobRecordSession>,
        RootBranchWriteScope,RootBranchReaders,const UpdateWindow&,RootBranchPreflight) noexcept;
    friend RootJobBrokerResult request_root_branch_write_lease(int,RootJobBrokerPeer,RootBranchWriteScope,
        std::chrono::steady_clock::time_point,std::stop_token) noexcept;
    struct Impl;
    explicit RootJobBrokerLease(std::unique_ptr<Impl>);
    const std::unique_ptr<Impl> impl_;
};
} // namespace sbk::edge::update
