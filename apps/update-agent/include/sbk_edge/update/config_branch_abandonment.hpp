#pragma once

#include <sbk_edge/storage/config_branch_abandonment.hpp>
#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/root_job_records.hpp>
#include <functional>

namespace sbk::edge::update {
// Read-only preimages of both finalized, unused reservation resources. A
// bound snapshot establishes storage state only. It grants neither cleanup
// nor no-effect authority and cannot establish that no writer was dispatched.
struct BranchPreEffectResources {
    RootConfigJobRetentionBinding metadata;
    RootJobRecordRetentionBinding records;
    RootConfigUnusedMetadata metadata_preimage;
    bool operator==(const BranchPreEffectResources&) const = default;
};
struct BranchPreEffectRequest {
    std::string metadata_id;
    RootJobRecordRequest records;
};
[[nodiscard]] std::optional<BranchPreEffectResources> inspect_branch_pre_effect_resources(
    RootConfigPublisher&,RootJobRecordStore&,const storage::ConfigBranchForkPlan&,
    std::string_view metadata_id,const RootJobRecordRequest&,storage::FileOperation);

// Implemented by the trusted Root composition while it holds the boot,
// archive, admission and effect-owner leases. The digest identifies a full
// verified snapshot with no references and a terminal pre-dispatch outcome.
// Missing evidence, old readers and unknown effects return no digest.
class BranchAbandonmentSources {
public:
    virtual ~BranchAbandonmentSources()=default;
    [[nodiscard]] virtual std::optional<std::string> verify_unstarted(const storage::ConfigBranchForkPlan&,
        const RootConfigPublicationResult&,storage::FileOperation)=0;
    // The trusted owner attests that neither dispatch nor unknown effect is
    // possible while the global boot, effect and archive leases are held.
    // Only the exact nominated unused pair may still exist. Its physical
    // bindings are measured independently by the two stores.
    [[nodiscard]] virtual std::optional<std::string> verify_pre_effect(const storage::ConfigBranchForkPlan&,
        const RootConfigPublicationResult&,const BranchPreEffectRequest&,storage::FileOperation){return {};}
    [[nodiscard]] virtual bool live() const noexcept=0;
};
class RootBranchAbandonment final {
public:
    using ManagerApply=std::function<storage::ConfigBranchRegistryResult(const storage::BranchAbandonmentPermit&)>;
    RootBranchAbandonment(RootConfigPublisher&,RootJobRecordStore&,std::shared_ptr<storage::BranchAbandonmentIndex>,
        BranchAbandonmentSources&);
    // Native serial composition. Manager is called synchronously under the
    // original Root stop/deadline and source leases, with an opaque permit.
    [[nodiscard]] storage::ConfigBranchRegistryResult run(const storage::ConfigBranchRegistryState&,
        const storage::ConfigBranchForkPlan&,storage::FileOperation,
        const ManagerApply&);
    [[nodiscard]] storage::ConfigBranchRegistryResult run_pre_effect(const storage::ConfigBranchRegistryState&,
        const storage::ConfigBranchForkPlan&,const BranchPreEffectRequest&,storage::FileOperation,const ManagerApply&);
private:
    [[nodiscard]] storage::ConfigBranchRegistryResult run_impl(const storage::ConfigBranchRegistryState&,
        const storage::ConfigBranchForkPlan&,const BranchPreEffectRequest*,storage::FileOperation,const ManagerApply&);
    RootConfigPublisher& publisher_;
    RootJobRecordStore& records_;
    std::shared_ptr<storage::BranchAbandonmentIndex> index_;
    BranchAbandonmentSources& sources_;
};
}  // namespace sbk::edge::update
