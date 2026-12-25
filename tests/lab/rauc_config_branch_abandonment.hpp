#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_install_guard.hpp"
#include <sbk_edge/update/config_branch_abandonment.hpp>
#include <functional>

namespace sbk::edge::rauc_config_branch_abandonment {
namespace launch = rauc_config_branch_writer;
namespace native = platform::linux;
namespace install = rauc_install_support;
using boot_effect_lab::need;

struct ReservedPreimages {
    update::development::PinnedRootBranchPlan plan;
    update::RootJobRecordRequest records;
    std::optional<update::BranchPreEffectResources> binding;
};

inline ReservedPreimages inspect_reservations(const nlohmann::json& plan_path,launch::JobStorage& owner,
    const native::NorBootPolicy& policy,const native::ObservedLinuxBoot& boot,const update::UpdateWindow& operation,
    storage::FileOperation work) {
    auto plan=update::development::read_root_branch_plan(plan_path,operation);
    const auto metadata=owner.publisher->read_job_state(owner.metadata_id,work);
    need(metadata&&metadata->phase==update::RootConfigJobPhase::reserved&&
        metadata->request.source_slot==boot.facts().current_slot&&
        metadata->request.target.slot!=boot.facts().current_slot,"B8 pre-effect metadata scope");
    launch::require_plan_binding(plan.plan,metadata->request.target);
    auto records=launch::fixed_health_request(owner,policy,metadata->request);
    const auto observed=update::inspect_branch_pre_effect_resources(*owner.publisher,*owner.records,
        plan.plan,owner.metadata_id,records,work);
    need(observed&&plan.input->check(operation)==native::ReleaseFilesError::none,"B8 pre-effect reservation preimages");
    return {std::move(plan),std::move(records),*observed};
}

inline ReservedPreimages reopen_cancelled(const nlohmann::json& plan_path,launch::JobStorage& owner,
    const native::NorBootPolicy& policy,const native::ObservedLinuxBoot& boot,const update::RootConfigPublicationResult& selected,
    const update::UpdateWindow& operation,storage::FileOperation work) {
    auto plan=update::development::read_root_branch_plan(plan_path,operation);
    const auto fence=owner.publisher->abandonment_index();
    const auto cancelled=fence->read(plan.plan.operation_id,work);
    need(cancelled.outcome==storage::StoreOutcome::loaded&&cancelled.record&&cancelled.record->pre_effect&&
        cancelled.record->identity==storage::branch_abandonment_identity(selected.selection->selections().registry_id,plan.plan),
        "B8 durable cancellation scope");
    const auto& closed=*cancelled.record->pre_effect;
    need(closed.metadata_id==owner.metadata_id&&closed.records_id==owner.record_id&&
        cancelled.record->selection_sha256==selected.selection->sha256(),"B8 cancellation and current selection differ");
    const auto other=std::ranges::find_if(selected.selection->selections().slots,[&](const auto& slot){
        return slot.slot!=boot.facts().current_slot;
    });
    need(other!=selected.selection->selections().slots.end(),"B8 other slot absent");
    const update::RootJobRecordScope scope{owner.record_id,plan.plan.job_id,closed.installation_operation,
        boot.facts().current_bootname,launch::bootname(policy,other->slot),plan.plan.target_release_sha256,
        cancelled.record->reset_epoch,closed.generation,cancelled.record->reset_generation};
    auto records=rauc_journal_slots::Publisher::request(scope,owner.generic_count,rauc_journal_slots::Publisher::Profile::fixed_health);
    return {std::move(plan),std::move(records),{}};
}

class ObservedSources final : public update::BranchAbandonmentSources {
public:
    using Recheck=std::function<bool()>;
    ObservedSources(const ReservedPreimages& expected,std::string metadata,std::string evidence,Recheck live,Recheck verify)
        :expected_(expected),metadata_(std::move(metadata)),evidence_(std::move(evidence)),live_(std::move(live)),verify_(std::move(verify)){}
    [[nodiscard]] bool live() const noexcept override {
        try {return live_();} catch (...) {return false;}
    }
    [[nodiscard]] std::optional<std::string> verify_unstarted(const storage::ConfigBranchForkPlan&,
        const update::RootConfigPublicationResult&,storage::FileOperation) override {return {};}
    [[nodiscard]] std::optional<std::string> verify_pre_effect(const storage::ConfigBranchForkPlan& plan,
        const update::RootConfigPublicationResult&,const update::BranchPreEffectRequest& request,storage::FileOperation op) override {
        if(plan!=expected_.plan.plan||request.metadata_id!=metadata_||request.records!=expected_.records||
            op.stop.stop_requested()||std::chrono::steady_clock::now()>=op.deadline||!live()||!verify_()) {return {};}
        return evidence_;
    }
private:
    const ReservedPreimages& expected_;
    const std::string metadata_,evidence_;
    const Recheck live_,verify_;
};

// The staged supervisor writes this receipt only for a cancelled operation
// which never entered its installing phase. Hold its lock and verify the
// receipt under the same Root lease as the install journal and raw slots.
class CancelledStage final {
public:
    CancelledStage(const std::filesystem::path& stage,const native::ArtifactIdentity& candidate,
        const ReservedPreimages& expected,const update::UpdateWindow& window)
        :root_path_(stage.parent_path()),lock_name_(stage.filename().string()+".ota-lock"),
         marker_path_(stage.parent_path()/(stage.filename().string()+".ota-job")),
         root_(::open(root_path_.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW)),
         lock_(root_reader_source::open_file(root_.get(),lock_name_.c_str())),root_stamp_(root_reader_source::stat(root_.get())),
         lock_stamp_(root_reader_source::stat(lock_.get())) {
        need(S_ISDIR(root_stamp_.st_mode)&&root_stamp_.st_uid==0&&!(root_stamp_.st_mode&0022U)&&
            S_ISREG(lock_stamp_.st_mode)&&lock_stamp_.st_uid==0&&lock_stamp_.st_gid==0&&(lock_stamp_.st_mode&07777U)==0600&&
            lock_stamp_.st_nlink==1&&lock_stamp_.st_size==0&&!::flock(lock_.get(),LOCK_EX|LOCK_NB),"B8 staged job owner lease");
        receipt_=launch::pin_policy(marker_path_,window);
        const auto value=root_reader_source::json(receipt_->bytes());
        boot_effect_record::exact(value,{"format","job","bundle_sha256","bundle_bytes","plan_sha256","phase"});
        need(value.at("format")=="sbk.edge.cow-staged-job.v1"&&value.at("phase")=="cancelled"&&value.at("job")==expected.plan.plan.job_id&&
            boot_effect_lab::hs(candidate.job)==expected.plan.plan.job_id&&value.at("bundle_sha256")==boot_effect_lab::hs(candidate.sha256)&&
            value.at("bundle_bytes").is_number_unsigned()&&value.at("bundle_bytes")==candidate.bytes&&
            value.at("plan_sha256")==boot_effect_record::sha(expected.plan.input->bytes()),"B8 staged job has no terminal pre-dispatch receipt");
        digest_=boot_effect_record::sha(receipt_->bytes());
        check(window);
    }

    [[nodiscard]] const std::string& sha256() const noexcept {return digest_;}
    void check(const update::UpdateWindow& window) const {
        const boot_effect_lab::Fd root(::open(root_path_.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
        const auto current=root_reader_source::open_file(root.get(),lock_name_.c_str());
        const auto receipt=launch::pin_policy(marker_path_,window);
        need(root_reader_source::same(root_stamp_,root_reader_source::stat(root.get()))&&
            root_reader_source::same(lock_stamp_,root_reader_source::stat(current.get()))&&
            !::flock(lock_.get(),LOCK_EX|LOCK_NB)&&receipt_->check(window)==native::ReleaseFilesError::none&&
            receipt->node()==receipt_->node()&&receipt->bytes()==receipt_->bytes(),
            "B8 staged cancellation changed");
    }
private:
    const std::filesystem::path root_path_;
    const std::string lock_name_;
    const std::filesystem::path marker_path_;
    const boot_effect_lab::Fd root_,lock_;
    const struct stat root_stamp_,lock_stamp_;
    std::shared_ptr<const native::PinnedConfiguration> receipt_;
    std::string digest_;
};

// Scope is a confirmed predecessor only. The target job must be independently
// observed as unused before it is excluded from the retained journal view.
inline nlohmann::json verify_boot_preimage(int directory,int lease,const native::NorBootPolicy& policy,
    const native::ObservedLinuxBoot& boot,const auto& sector,const std::shared_ptr<rauc_journal_slots::Retained>& history,
    const root_reader_inventory::Snapshot& journal,const ReservedPreimages& candidate,const update::UpdateWindow& operation) {
    need(history&&journal.install&&!journal.install->pending&&!journal.last_good_staging&&!journal.health_staging&&
        journal.latest_generation<candidate.records.scope.generation,"B8 predecessor journal is not terminal");
    namespace log=rauc_install_journal;
    const log::Journal owner(directory,lease,log::DisarmPolicy::required,0,0,{},log::FallbackPolicy::supported,history);
    const auto state=owner.snapshot();
    const auto roles=install::roles(boot.facts().current_bootname);
    const auto id=boot_effect_lab::read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
    need(state.latest&&state.latest->receipt&&state.latest_activation&&state.latest_good&&!state.fallback_pending&&!state.staging&&roles&&
        state.latest->intent.generation==journal.latest_generation&&state.latest->intent.job!=candidate.plan.plan.job_id&&
        state.latest_good->value.generation==journal.latest_generation&&
        rauc_install_guard::boot_matches(boot.facts(),*roles,id)&&
        rauc_last_good_record::matches_boot(state.latest_good->value,id,roles->running,rauc_install_nor::stamp(sector,*roles)),
        "B8 current NOR and last-good did not match");
    const auto& good=state.latest_good->value;
    const auto bytes=state.latest->intent.image_bytes;
    need(operation.live()&&install::matches_root(boot.facts(),policy,*roles,install::identity(roles->source()),install::identity(roles->target()))&&
        install::device_hash(roles->source().device,bytes)==good.source_sha256&&
        install::device_hash(roles->target().device,bytes)==good.other_sha256&&operation.live(),"B8 signed raw slot preimage changed");
    const auto a=roles->running==install::Slot::a;
    return {{"active_sha256",a?good.source_sha256:good.other_sha256},{"candidate_sha256",a?good.other_sha256:good.source_sha256},
        {"stable_nor_sha256",good.nor.stable_sha256},{"last_good_sha256",boot_effect_record::sha(state.latest_good->bytes)}};
}
} // namespace sbk::edge::rauc_config_branch_abandonment
