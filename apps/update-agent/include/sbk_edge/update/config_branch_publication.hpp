#pragma once
#include <sbk_edge/storage/config_branch_selection.hpp>
#include <sbk_edge/storage/config_install_context.hpp>
#include <sbk_edge/storage/config_branch_abandonment.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sbk::edge::update {
enum class RootConfigPublicationPhase {unavailable,incomplete,complete};
enum class RootMetadataRead {reconcile,read_only};
struct RootConfigPublicationRequest {
    std::string source_slot;
    std::uint64_t context_revision{},selection_revision{};
    storage::ConfigBranchSlotSelection target;
    bool operator==(const RootConfigPublicationRequest&) const = default;
};
enum class RootConfigJobPhase {reserved,context_published,committed};
struct RootConfigJobObservation {
    RootConfigPublicationRequest request;
    RootConfigJobPhase phase{};
};
using RootConfigJobRetentionBinding=storage::BranchMetadataReservationPin;
struct RootConfigUnusedMetadata {
    std::string context_sha256;
    storage::BranchMetadataExtentRoots extent_roots;
    bool operator==(const RootConfigUnusedMetadata&) const = default;
};
struct RootConfigJobRetirement {
    std::string reservation_id, job_id;
    std::uint64_t generation{};
    RootConfigJobRetentionBinding binding;
};
struct RootConfigJobReclaimResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
};
struct RootConfigJobInventoryRow {
    std::string reservation_id;
    bool pending{};
    std::optional<RootConfigPublicationRequest> request;
    std::optional<RootConfigJobPhase> observed_phase;
    std::uint64_t declared_stage_bytes{};
    std::optional<RootConfigJobRetentionBinding> retention_binding{};
    bool retiring{};
};
struct RootConfigJobInventory {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::size_t limit{};
    std::vector<RootConfigJobInventoryRow> jobs;
};
class RootConfigReservation final {
public:
    [[nodiscard]] const std::string& id() const noexcept;
    [[nodiscard]] const RootConfigPublicationRequest& request() const noexcept;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool metadata_complete() const noexcept;
private:
    friend class RootConfigPublisher;
    struct State;
    explicit RootConfigReservation(std::shared_ptr<State>);
    const std::shared_ptr<State> state_;
};
struct RootConfigReservationResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    std::shared_ptr<const RootConfigReservation> reservation{};
};
struct RootConfigPublicationResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    RootConfigPublicationPhase phase{RootConfigPublicationPhase::unavailable};
    bool resumed_context_only{};
    std::shared_ptr<const storage::ConfigInstallContext> context{};
    std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection{};
    std::shared_ptr<const RootConfigReservation> reservation{}; // Active job, when one has been reserved.
};
// Trusted serial Root install-owner API, never RPC. Roots are private, already
// provisioned and locked in context->selection order. Does not create anchors.
// Caller supplies actual install/branch/reset/readers/journal evidence and keeps
// target disabled until its separate activation gate passes. Metadata-complete
// is not an install/boot/activation grant or whole-job registry reservation.
class RootConfigPublisher final {
public:
    RootConfigPublisher(std::unique_ptr<platform::DurableFiles> context,
        std::unique_ptr<platform::DurableFiles> selection,std::uint64_t free_floor_bytes=64U*1024U);
    // Job mode: publish requires a matching durable reservation. No fallback to
    // legacy allocation. Job root is distinct, private and provisioned already.
    RootConfigPublisher(std::unique_ptr<platform::DurableFiles> context,
        std::unique_ptr<platform::DurableFiles> selection,std::unique_ptr<platform::DurableFiles> jobs,
        std::uint64_t free_floor_bytes=64U*1024U,std::shared_ptr<storage::BranchAbandonmentIndex> abandonment={});
    ~RootConfigPublisher();
    RootConfigPublisher(const RootConfigPublisher&)=delete;
    RootConfigPublisher& operator=(const RootConfigPublisher&)=delete;
    [[nodiscard]] std::shared_ptr<storage::BranchAbandonmentIndex> abandonment_index() const noexcept;
    [[nodiscard]] RootConfigPublicationResult inspect(storage::FileOperation={},RootMetadataRead=RootMetadataRead::reconcile);
    [[nodiscard]] RootConfigPublicationResult publish(const RootConfigPublicationRequest&,storage::FileOperation={});
    // Trusted Root-only API; ID belongs to the reservation/activation attempt,
    // not the stable installation ID. Refresh invalidates older handles.
    [[nodiscard]] RootConfigReservationResult reserve_job(std::string_view,const RootConfigPublicationRequest&,
                                                        storage::FileOperation={});
    // Reopen only a finalized reservation. Recover its immutable request from
    // the ledger and recheck the actual inodes. Never create or promote a job.
    [[nodiscard]] RootConfigReservationResult open_job(std::string_view,storage::FileOperation={});
    // Check the finalized ledger and both original metadata resources without
    // opening a live reservation or checking the new-work floor.
    [[nodiscard]] std::optional<RootConfigJobObservation> read_job_state(std::string_view,storage::FileOperation={});
    // Counts staged, opaque and superseded ledger entries. A phase is present
    // only when the job's original metadata resources can still be verified.
    [[nodiscard]] RootConfigJobInventory inspect_jobs(storage::FileOperation={});
    [[nodiscard]] std::optional<RootConfigUnusedMetadata> inspect_unused_metadata(const RootConfigJobInventoryRow&,
        storage::FileOperation);
    // Global maintenance owner only, after the lineage checkpoint commits.
    // Reclaims a superseded ledger in place without touching selected anchors.
    [[nodiscard]] RootConfigJobReclaimResult reclaim_retired(const RootConfigJobRetirement&,storage::FileOperation={});
    // Read both committed metadata inodes and their finalized ledger. This
    // is evidence for recovery with existing resources, without a new-work floor.
    [[nodiscard]] std::optional<RootConfigPublicationRequest> read_committed_job(std::string_view,storage::FileOperation={});
    // Read-only proof of a retained slot from two adjacent ledger rows pinned
    // by inspect_jobs. The head must still be committed and must name the exact
    // post-publication bytes of its predecessor as its preimage.
    [[nodiscard]] std::optional<RootConfigPublicationRequest> read_retained_predecessor_job(
        const RootConfigJobInventoryRow& head,const RootConfigJobInventoryRow& predecessor,storage::FileOperation={});
    // Read-only history of finalized ledgers proven by the active metadata.
    // The optional exclusion is an unused reservation separately checked by
    // the caller. A gap or an unresolved ledger returns no history.
    [[nodiscard]] std::optional<std::vector<RootConfigPublicationRequest>> read_committed_history(
        std::string_view unused_reservation,storage::FileOperation);
private:
    friend class RootBranchAbandonment;
    [[nodiscard]] RootConfigJobReclaimResult reclaim_unused(const storage::BranchAbandonmentRecord&,storage::FileOperation);
    [[nodiscard]] RootConfigJobReclaimResult reclaim_job(const RootConfigJobRetirement&,
        const storage::BranchAbandonmentRecord*,storage::FileOperation);
    RootConfigReservationResult acquire_job(std::string_view,const RootConfigPublicationRequest*,storage::FileOperation);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace sbk::edge::update
