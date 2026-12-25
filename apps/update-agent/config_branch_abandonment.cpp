#include <sbk_edge/update/config_branch_abandonment.hpp>

#include <algorithm>
#include <stdexcept>

namespace sbk::edge::update {
using storage::StoreOutcome;
std::optional<BranchPreEffectResources> inspect_branch_pre_effect_resources(
    RootConfigPublisher& publisher,RootJobRecordStore& records,const storage::ConfigBranchForkPlan& plan,
    std::string_view metadata_id,const RootJobRecordRequest& expected,storage::FileOperation op) {
    try {
        if (op.deadline==std::chrono::steady_clock::time_point::max()) { return {}; }
        const auto before=publisher.inspect(op,RootMetadataRead::read_only);
        if (before.phase!=RootConfigPublicationPhase::complete||before.reservation||!before.context||!before.selection) { return {}; }
        const auto id=storage::branch_abandonment_identity(before.selection->selections().registry_id,plan);
        if (!id) { return {}; }
        const auto pinned_metadata=[&]() -> std::optional<std::pair<RootConfigJobRetentionBinding,RootConfigUnusedMetadata>> {
            const auto inventory=publisher.inspect_jobs(op);
            if (inventory.outcome!=StoreOutcome::loaded) { return {}; }
            const auto row=std::ranges::find(inventory.jobs,metadata_id,&RootConfigJobInventoryRow::reservation_id);
            if (row==inventory.jobs.end()||row->pending||row->retiring||!row->request||
                row->observed_phase!=RootConfigJobPhase::reserved||!row->retention_binding) { return {}; }
            const auto& target=row->request->target;
            const auto& scope=expected.scope;
            if (target.job_id!=plan.job_id||target.install_operation_id!=scope.installation_operation||
                scope.job_id!=plan.job_id||target.install_generation!=scope.generation||
                target.release_sha256!=scope.release_sha256||target.release_sha256!=plan.target_release_sha256||
                target.reset_epoch!=scope.reset_epoch||target.reset_generation!=scope.reset_generation||
                target.branch_id!=plan.target_branch_id||target.prepared!=storage::ConfigBranchPreparedReference{plan.operation_id,id->plan_sha256}||
                storage::config_branch_target_version(plan,plan.expected_source.binding_id)!=target.initial_version) { return {}; }
            const auto preimage=publisher.inspect_unused_metadata(*row,op);
            if(!preimage){return {};}
            return std::pair{*row->retention_binding,*preimage};
        };
        const auto metadata=pinned_metadata();
        if (!metadata) { return {}; }
        const auto retained=records.open_retained({},op);
        if (!retained.ok()) { return {}; }
        const auto selected=std::ranges::find_if(retained.sessions,[&](const auto& session){
            const auto& request=session->request();
            return request.scope==expected.scope&&std::ranges::is_permutation(request.records,expected.records);
        });
        if (selected==retained.sessions.end()) { return {}; }
        auto& session=**selected;
        const auto virgin=session.pin_capture(1024U*1024U,op,RootJobRecordSpace::reserved_only);
        if (!virgin.pin||!std::ranges::all_of(virgin.pin->snapshot().records,[](const auto& record){
                return record.ok()&&record.state==RootJobRecordState::unused_bytes;
            })) { return {}; }
        const auto record_pin=session.inspect_retention_binding(op);
        const auto after=publisher.inspect(op,RootMetadataRead::read_only);
        if (!record_pin.binding||after.phase!=RootConfigPublicationPhase::complete||after.reservation||!after.context||!after.selection||
            *after.context!=*before.context||after.selection->sha256()!=before.selection->sha256()||
            pinned_metadata()!=metadata||!session.verify_capture(*virgin.pin,op).ok()) { return {}; }
        return BranchPreEffectResources{metadata->first,*record_pin.binding,metadata->second};
    } catch (...) { return {}; }
}

RootBranchAbandonment::RootBranchAbandonment(RootConfigPublisher& publisher,RootJobRecordStore& records,
    std::shared_ptr<storage::BranchAbandonmentIndex> index,BranchAbandonmentSources& sources)
    :publisher_(publisher),records_(records),index_(std::move(index)),sources_(sources){
    if(!index_||publisher_.abandonment_index()!=index_||records_.abandonment_index()!=index_){
        throw std::invalid_argument("unfenced abandonment composition");
    }
}
storage::ConfigBranchRegistryResult RootBranchAbandonment::run(const storage::ConfigBranchRegistryState& registry,
    const storage::ConfigBranchForkPlan& plan,storage::FileOperation work,const ManagerApply& manager){
    return run_impl(registry,plan,nullptr,work,manager);
}
storage::ConfigBranchRegistryResult RootBranchAbandonment::run_pre_effect(const storage::ConfigBranchRegistryState& registry,
    const storage::ConfigBranchForkPlan& plan,const BranchPreEffectRequest& request,storage::FileOperation work,const ManagerApply& manager){
    return run_impl(registry,plan,&request,work,manager);
}
storage::ConfigBranchRegistryResult RootBranchAbandonment::run_impl(const storage::ConfigBranchRegistryState& registry,
    const storage::ConfigBranchForkPlan& plan,const BranchPreEffectRequest* request,storage::FileOperation work,const ManagerApply& manager){
    struct Admission{const storage::FileOperation& caller;BranchAbandonmentSources& sources;};
    const Admission gate{work,sources_};
    const auto allowed=[](const void* value) noexcept {
        const auto& b=*static_cast<const Admission*>(value);
        return b.sources.live()&&(!b.caller.admitted||b.caller.admitted(b.caller.admission_context));
    };
    const storage::FileOperation op{work.deadline,work.stop,allowed,&gate};
    const auto before_deadline=[&]{return !op.stop.stop_requested()&&std::chrono::steady_clock::now()<op.deadline;};
    const auto live=[&]{return before_deadline()&&allowed(&gate)&&before_deadline();};
    try{
        if(!live()){return {StoreOutcome::cancelled};}
        if(work.deadline==std::chrono::steady_clock::time_point::max()||!manager){return {StoreOutcome::invalid_input};}
        const auto id=storage::branch_abandonment_identity(registry.registry_id,plan);
        if(!id){return {StoreOutcome::invalid_input};}
        auto intent=index_->read(id->operation,op);
        if(intent.outcome!=StoreOutcome::loaded&&intent.outcome!=StoreOutcome::not_initialized){return {intent.outcome};}
        if(intent.record&&(intent.record->identity!=*id||intent.record->pre_effect.has_value()!=(request!=nullptr))){
            return {StoreOutcome::conflict};
        }
        if(request&&intent.record){
            const auto& cut=*intent.record->pre_effect;
            const auto& scope=request->records.scope;
            if(cut.metadata_id!=request->metadata_id||cut.records_id!=scope.reservation_id||scope.job_id!=id->job||
                cut.installation_operation!=scope.installation_operation||cut.generation!=scope.generation||
                scope.release_sha256!=plan.target_release_sha256||scope.reset_epoch!=intent.record->reset_epoch||
                scope.reset_generation!=intent.record->reset_generation){return {StoreOutcome::conflict};}
        }
        if(intent.completed){return {StoreOutcome::loaded};}
        const auto metadata=publisher_.inspect(op,RootMetadataRead::read_only);
        if(metadata.reservation||metadata.phase!=RootConfigPublicationPhase::complete||!metadata.selection||!metadata.context){
            return {StoreOutcome::maintenance};
        }
        const auto mentions=[&](const auto& slot){
            return slot.branch_id==plan.target_branch_id||slot.job_id==plan.job_id||slot.install_operation_id==plan.operation_id||
                slot.initial_version.store_id==plan.target_store_id||(slot.prepared&&slot.prepared->operation_id==plan.operation_id)||
                (request&&slot.install_operation_id==request->records.scope.installation_operation);
        };
        if(metadata.selection->selections().slots.size()!=2||
            std::ranges::any_of(metadata.selection->selections().slots,mentions)){return {StoreOutcome::conflict};}
        const bool close_hold=request&&(intent.record?intent.record->pre_effect->clear_source_hold:
            registry.maintenance&&!registry.maintenance->release);
        if(!intent.record&&!storage::config_branch_can_abandon(registry,plan,*metadata.selection,close_hold)){
            return {StoreOutcome::conflict};
        }
        if(intent.record){
            const auto& committed=*intent.record;
            if(registry.reset_epoch!=committed.reset_epoch||registry.reset_generation!=committed.reset_generation||
                registry.source_branch_id!=committed.source_branch||registry.barrier){return {StoreOutcome::conflict};}
            const bool already_removed=committed.revision!=UINT64_MAX&&registry.revision==committed.revision+1&&
                (!close_hold||!registry.maintenance)&&std::ranges::none_of(registry.jobs,[&](const auto& job){
                    return job.plan.operation_id==plan.operation_id||job.plan.job_id==plan.job_id||job.plan.target_branch_id==plan.target_branch_id;
                });
            if(!already_removed&&(registry.revision!=committed.revision||
                !storage::config_branch_can_abandon(registry,plan,*metadata.selection,close_hold))){return {StoreOutcome::conflict};}
        }
        const auto references_clear=[&](bool before_close){
            // A predecessor can have no live stage because its metadata was
            // replaced by a later committed job. Verify that history against
            // the selected head before treating the older record as terminal.
            const auto history=publisher_.read_committed_history(before_close&&request?request->metadata_id:std::string_view{},op);
            const auto records=records_.inspect_inventory(op);
            if(!history||!records.ok()){return false;}
            return std::ranges::none_of(*history,[&](const auto& row){return mentions(row.target);})&&
                std::ranges::none_of(records.jobs,[&](const auto& row){
                if(request&&row.reservation_id==request->records.scope.reservation_id){return !before_close;}
                return row.retiring||!row.scope||!row.retention_binding||row.scope->job_id==plan.job_id||
                    row.scope->installation_operation==plan.operation_id||
                    (request&&row.scope->installation_operation==request->records.scope.installation_operation);
            });
        };
        if(!references_clear(request!=nullptr)){return {StoreOutcome::maintenance};}
        const auto verify_sources=[&](const RootConfigPublicationResult& selected){
            return request?sources_.verify_pre_effect(plan,selected,*request,op):sources_.verify_unstarted(plan,selected,op);
        };
        const auto evidence=verify_sources(metadata);
        if(!evidence){return {StoreOutcome::maintenance};}
        if(!live()){return {StoreOutcome::cancelled};}
        if(intent.record){
            if(intent.record->selection_sha256!=metadata.selection->sha256()||intent.record->evidence_sha256!=*evidence){
                return {StoreOutcome::conflict};
            }
        }else{
            storage::BranchAbandonmentRecord record{*id,registry.revision,registry.reset_generation,registry.reset_epoch,
                registry.source_branch_id,metadata.selection->sha256(),*evidence,{}};
            if(request){
                const auto& scope=request->records.scope;
                if(scope.reset_epoch!=registry.reset_epoch||scope.reset_generation!=registry.reset_generation){return {StoreOutcome::conflict};}
                const auto reserved=inspect_branch_pre_effect_resources(publisher_,records_,plan,request->metadata_id,request->records,op);
                if(!reserved){return {StoreOutcome::maintenance};}
                record.pre_effect=storage::BranchAbandonmentPreEffect{request->metadata_id,scope.reservation_id,scope.installation_operation,
                    reserved->metadata_preimage.context_sha256,scope.generation,close_hold,reserved->metadata,
                    reserved->metadata_preimage.extent_roots,reserved->records};
            }
            if(!live()){return {StoreOutcome::cancelled};}
            if(verify_sources(metadata)!=evidence){return {StoreOutcome::maintenance};}
            const auto closed=index_->cancel(std::move(record),op);
            if(closed!=StoreOutcome::loaded&&closed!=StoreOutcome::saved){return {closed};}
            intent=index_->read(id->operation,op);
            if(intent.outcome!=StoreOutcome::loaded||!intent.record){return {intent.outcome};}
        }
        if(request){
            const auto& cut=*intent.record->pre_effect;
            const auto closed=publisher_.reclaim_unused(*intent.record,op);
            if(closed.outcome!=StoreOutcome::loaded){return {closed.outcome,closed.file_error};}
            if(!live()){return {StoreOutcome::cancelled};}
            if(verify_sources(metadata)!=evidence){return {StoreOutcome::maintenance};}
            const auto record_closed=records_.reclaim_retired({cut.records_id,cut.records},op);
            if(!record_closed.ok()){return {record_closed.error==RootJobRecordError::cancelled?StoreOutcome::cancelled:
                StoreOutcome::recovery_required,record_closed.file_error};}
        }
        const auto after=publisher_.inspect(op,RootMetadataRead::read_only);
        if(!live()){return {StoreOutcome::cancelled};}
        if(!after.selection||!after.context||after.phase!=RootConfigPublicationPhase::complete||after.reservation||
            after.selection->sha256()!=metadata.selection->sha256()||*after.context!=*metadata.context||
            verify_sources(after)!=evidence||!references_clear(false)){return {StoreOutcome::conflict};}
        if(!live()){return {StoreOutcome::cancelled};}
        const storage::BranchAbandonmentPermit permit(*intent.record,*after.selection,*index_,op);
        auto result=manager(permit);
        if(result.outcome!=StoreOutcome::loaded&&result.outcome!=StoreOutcome::saved){return result;}
        const auto& before=*intent.record;
        if(!result.state||before.revision==UINT64_MAX||result.state->revision!=before.revision+1||
            result.state->registry_id!=id->registry||result.state->reset_epoch!=before.reset_epoch||
            result.state->reset_generation!=before.reset_generation||result.state->source_branch_id!=before.source_branch||
            result.state->barrier||(close_hold&&result.state->maintenance)||
            std::ranges::any_of(result.state->jobs,[&](const auto& job){return job.plan.operation_id==id->operation||
                job.plan.job_id==id->job||job.plan.target_branch_id==id->target_branch;})){
            return {StoreOutcome::recovery_required,{},result.state};
        }
        if(!live()){return {StoreOutcome::cancelled,{},result.state};}
        const auto completed=index_->finish(before,op);
        if(completed!=StoreOutcome::loaded&&completed!=StoreOutcome::saved){return {completed,{},result.state};}
        return result;
    }catch(...){return {StoreOutcome::recovery_required,platform::FileError::io};}
}
}  // namespace sbk::edge::update
