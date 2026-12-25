#pragma once

#include <sbk_edge/storage/config_branch_registry.hpp>
#include <array>

namespace sbk::edge::update { class RootBranchAbandonment; }
namespace sbk::edge::rauc_config_branch_abandonment { class ManagerWorker; }
namespace sbk::edge::rauc_config_branch_writer { class PreparedTarget; }

namespace sbk::edge::storage {
// Separate private root shared by the serial Root/Manager maintenance
// composition. Existing registry codecs and readers never parse these files.
struct BranchAbandonmentIdentity {
    std::string registry, operation, job, target_branch, plan_sha256;
    bool operator==(const BranchAbandonmentIdentity&) const = default;
};
struct BranchAbandonmentTarget {
    platform::FileNodeId container, container_lock, root, owner_lock;
    bool operator==(const BranchAbandonmentTarget&) const = default;
};
struct BranchMetadataReservationPin {
    platform::FileNodeId container, container_lock, reservation, manifest;
    std::string manifest_sha256;
    bool operator==(const BranchMetadataReservationPin&) const = default;
};
struct BranchRecordReservationPin {
    platform::FileNodeId container, container_lock, reservation, reservation_lock, manifest;
    std::array<unsigned char,32> manifest_sha256{}, records_sha256{};
    bool operator==(const BranchRecordReservationPin&) const = default;
};
struct BranchMetadataExtentRoots {
    platform::FileNodeId context, context_lock, selection, selection_lock;
    bool operator==(const BranchMetadataExtentRoots&) const = default;
};
struct BranchAbandonmentPreEffect {
    std::string metadata_id, records_id, installation_operation, context_sha256;
    std::uint64_t generation{};
    bool clear_source_hold{};
    BranchMetadataReservationPin metadata;
    BranchMetadataExtentRoots extent_roots;
    BranchRecordReservationPin records;
    bool operator==(const BranchAbandonmentPreEffect&) const = default;
};
struct BranchAbandonmentRecord {
    BranchAbandonmentIdentity identity;
    std::uint64_t revision{}, reset_generation{};
    std::string reset_epoch, source_branch, selection_sha256, evidence_sha256;
    std::optional<BranchAbandonmentTarget> target;
    std::optional<BranchAbandonmentPreEffect> pre_effect{};
    bool operator==(const BranchAbandonmentRecord&) const = default;
};
struct BranchAbandonmentRead {
    StoreOutcome outcome{StoreOutcome::recovery_required};
    std::optional<BranchAbandonmentRecord> record;
    bool completed{};
};
enum class BranchAbandonmentTargetMode { record_new, resume_staged, check_committed };
[[nodiscard]] std::optional<BranchAbandonmentIdentity> branch_abandonment_identity(
    std::string_view registry,const ConfigBranchForkPlan&) noexcept;
class BranchAbandonmentIndex final {
public:
    explicit BranchAbandonmentIndex(std::unique_ptr<platform::DurableFiles>);
    ~BranchAbandonmentIndex();
    [[nodiscard]] StoreOutcome admit(std::string_view operation,std::string_view job,
        std::string_view branch,FileOperation={});
    [[nodiscard]] BranchAbandonmentRead read(std::string_view operation,FileOperation={});
private:
    friend class sbk::edge::update::RootBranchAbandonment;
    friend class sbk::edge::manager::ConfigBranchPrepare;
    friend class sbk::edge::rauc_config_branch_writer::PreparedTarget;
    [[nodiscard]] StoreOutcome record_target(const ConfigBranchRegistryState&,const BranchAbandonmentIdentity&,
        const BranchAbandonmentTarget&,FileOperation,BranchAbandonmentTargetMode);
    [[nodiscard]] StoreOutcome finish(const BranchAbandonmentRecord&,FileOperation);
    [[nodiscard]] StoreOutcome cancel(BranchAbandonmentRecord,FileOperation);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Borrowed, noncopyable scope passed synchronously by the Root owner.
class BranchAbandonmentPermit final {
public:
    BranchAbandonmentPermit(const BranchAbandonmentPermit&)=delete;
    BranchAbandonmentPermit& operator=(const BranchAbandonmentPermit&)=delete;
    [[nodiscard]] const BranchAbandonmentRecord& record() const noexcept { return record_; }
    [[nodiscard]] const ConfigBranchSelectionDocument& selection() const noexcept { return selection_; }
    [[nodiscard]] const BranchAbandonmentIndex& index() const noexcept { return index_; }
    [[nodiscard]] FileOperation operation() const noexcept { return operation_; }
private:
    friend class sbk::edge::update::RootBranchAbandonment;
    friend class sbk::edge::rauc_config_branch_abandonment::ManagerWorker;
    BranchAbandonmentPermit(const BranchAbandonmentRecord& r,const ConfigBranchSelectionDocument& s,
        const BranchAbandonmentIndex& i,FileOperation op):record_(r),selection_(s),index_(i),operation_(op){}
    const BranchAbandonmentRecord& record_;
    const ConfigBranchSelectionDocument& selection_;
    const BranchAbandonmentIndex& index_;
    const FileOperation operation_;
};
}  // namespace sbk::edge::storage
