#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_config_registry_retention.hpp"
#include "rauc_config_manager_rollover.hpp"
#include "rauc_config_retained_slots.hpp"
#include "rauc_config_branch_abandonment.hpp"
#include "rauc_config_abandonment_worker.hpp"
#include "rauc_lineage_checkpoint.hpp"
#include <sbk_edge/platform/linux/process_support.hpp>
#include <sbk_edge/update/development/source_catalog.hpp>
#include <cstdio>
#include <exception>
#include <map>
#include <set>
#include <tuple>

namespace sbk::edge::rauc_config_retention {
using namespace boot_effect_lab;
namespace launch=rauc_config_branch_writer;
namespace native=platform::linux;
namespace inventory=root_reader_inventory;
namespace manager_registry=rauc_config_registry_retention;
namespace lineage=rauc_lineage_checkpoint;

enum class CheckpointAction { inspect, prepare, publish, reclaim, observe_abandonment, close_abandonment };

class RollingSuffixReopenPin final {
public:
    RollingSuffixReopenPin(const std::filesystem::path& root,
        std::shared_ptr<const rauc_health_window::RetainedHead>& retained,
        const update::UpdateWindow& operation, std::uint32_t authority_uid = 0)
        : root_(root), authority_uid_(authority_uid) {
        need(retained && retained.use_count() == 1, "COW rollover suffix reader still shared");
        binding_ = pin(rauc_health_checkpoint_store::binding, operation);
        head_ = pin(rauc_health_checkpoint_store::active, operation);
        frontier_sha256_ = retained->frontier(operation).sha256();
        // The Root lease and file pins outlive the old health-store lock.
        retained.reset();
    }

    void verify(const rauc_health_window::RetainedHead& reopened, const update::UpdateWindow& operation) const {
        check(rauc_health_checkpoint_store::binding, *binding_, operation);
        check(rauc_health_checkpoint_store::active, *head_, operation);
        need(reopened.frontier(operation).sha256() == frontier_sha256_ && operation.live(),
            "COW rollover reopened a different rolling head");
    }

private:
    std::shared_ptr<const native::PinnedConfiguration> pin(std::string_view name,
        const update::UpdateWindow& operation) const {
        const auto result = native::read_pinned_configuration({root_, std::string(name), authority_uid_}, operation);
        need(result.configuration != nullptr, "COW rollover suffix protected file unavailable");
        return result.configuration;
    }

    void check(std::string_view name, const native::PinnedConfiguration& expected,
        const update::UpdateWindow& operation) const {
        const auto actual = pin(name, operation);
        need(expected.check(operation) == native::ReleaseFilesError::none && actual->node() == expected.node() &&
            actual->bytes() == expected.bytes(), "COW rollover suffix protected file changed");
    }

    std::filesystem::path root_;
    std::uint32_t authority_uid_;
    std::shared_ptr<const native::PinnedConfiguration> binding_, head_;
    std::string frontier_sha256_;
};

class RecheckDiagnostic final {
public:
    RecheckDiagnostic(const update::UpdateWindow& operation, launch::SteadyClock::time_point started,
        launch::SteadyClock::time_point deadline) noexcept
        :operation_(operation),started_(started),deadline_(deadline),exceptions_(std::uncaught_exceptions()) {}
    void checking(const char* phase) noexcept { phase_=phase; code_=0; }
    void require(bool valid, const char* phase, unsigned code=0,const char* message="COW retention evidence changed") {
        checking(phase);
        code_=code;
        need(valid,message);
    }
    ~RecheckDiagnostic() noexcept {
        if(std::uncaught_exceptions()<=exceptions_){return;}
        const auto sample=operation_.clock.now();
        const auto now=launch::SteadyClock::now();
        const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(now-started_).count();
        (void)std::fprintf(stderr,"COW retention recheck failed phase=%s code=%u elapsed_ms=%lld sample_ok=%u "
            "remaining_ms=%lld open=%u steady_open=%u stop=%u\n",phase_,code_,static_cast<long long>(elapsed),
            unsigned(sample.has_value()),static_cast<long long>(sample?operation_.deadline_ms-sample->monotonic_ms:0),
            unsigned(sample&&operation_.contains(*sample)),unsigned(now<deadline_),unsigned(operation_.stop.stop_requested()));
    }
private:
    const update::UpdateWindow& operation_;
    const launch::SteadyClock::time_point started_,deadline_;
    const int exceptions_;
    const char* phase_="metadata_readback";
    unsigned code_{};
};

inline void require_unchanged_metadata(RecheckDiagnostic& diagnostic,const update::RootConfigPublicationResult& expected,
        const update::RootConfigPublicationResult& latest) {
    diagnostic.require(latest.context&&latest.selection,"metadata_readback",static_cast<unsigned>(latest.file_error));
    diagnostic.require(latest.phase==expected.phase,"metadata_phase");
    diagnostic.require(*latest.context==*expected.context,"metadata_context");
    diagnostic.require(latest.selection->sha256()==expected.selection->sha256(),"metadata_selection");
}

struct CheckpointPublication {
    std::filesystem::path root;
    std::string sha256;
    std::map<std::string,std::filesystem::path> boot_policies;
};

inline CheckpointPublication checkpoint_publication(const Json& value) {
    launch::record::exact(value,{"root","proposal_sha256","boot_policies"});
    CheckpointPublication out{launch::development::root_branch_path(value.at("root")),
        value.at("proposal_sha256").get<std::string>(),{}};
    need(rauc_install_record::sha256(out.sha256) && value.at("boot_policies").is_array() &&
        value.at("boot_policies").size()==2,"COW checkpoint publication scope");
    for (const auto& row:value.at("boot_policies")) {
        launch::record::exact(row,{"slot","policy"});
        need(out.boot_policies.emplace(row.at("slot").get<std::string>(),
            launch::development::root_branch_path(row.at("policy"))).second,"COW checkpoint duplicate slot policy");
    }
    return out;
}

inline const Json& require_checkpoint_health_inputs(const Json& health,const Json& metadata,const Json& records,
        std::string_view metadata_reservation,std::string_view record_reservation) {
    launch::record::exact(health,{"format","version","catalog","identity","cow_job"});
    need(health.at("format")=="sbk.edge.qemu.health-owner" && launch::record::integer(health.at("version"),6)==6,
        "COW checkpoint requires Profile3 health policy");
    const auto& job = health.at("cow_job");
    launch::record::exact(job,{"plan_path","metadata","records"});
    auto expected_metadata=metadata,expected_records=records;
    expected_metadata["reservation_id"]=metadata_reservation;
    expected_records["reservation_id"]=record_reservation;
    need(job.at("metadata")==expected_metadata && job.at("records")==expected_records,
        "COW checkpoint health policy storage scope");
    return job.at("plan_path");
}

inline bool factory_rolling_scope(const storage::ConfigInstallContext& context,const lineage::RetirementPlan& retirement) {
    return retirement.previous_boundary==0 && retirement.reservations.empty() && retirement.archives.size()==2 &&
        context.slots.size()==2 && std::ranges::all_of(context.slots,[&](const auto& slot) {
            return slot.generation>0 && std::ranges::count_if(retirement.archives,[&](const auto& archive) {
                return archive.slot==slot.slot && archive.generation==0 && archive.job.empty() && archive.operation.empty();
            })==1;
        });
}

inline bool factory_retirement_pair(const storage::ConfigInstallContext& context,const native::NorBootPolicy& policy) {
    return context.slots.size()==2 && policy.slots.size()==2 &&
        std::ranges::count_if(policy.slots,[](const auto& slot){return slot.bootname=="A";})==1 &&
        std::ranges::count_if(policy.slots,[](const auto& slot){return slot.bootname=="B";})==1 &&
        std::ranges::all_of(policy.slots,[&](const auto& slot) {
            const auto selected=std::ranges::find(context.slots,slot.id,&storage::ConfigInstalledSlot::slot);
            return selected!=context.slots.end() && selected->generation==(slot.bootname=="A"?2U:1U);
        });
}

inline bool job5_retirement_pair(const storage::ConfigInstallContext& context,const native::NorBootPolicy& policy) {
    return context.slots.size()==2 && policy.slots.size()==2 &&
        std::ranges::count_if(policy.slots,[](const auto& slot){return slot.bootname=="A";})==1 &&
        std::ranges::count_if(policy.slots,[](const auto& slot){return slot.bootname=="B";})==1 &&
        std::ranges::all_of(policy.slots,[&](const auto& slot) {
            const auto selected=std::ranges::find(context.slots,slot.id,&storage::ConfigInstalledSlot::slot);
            return selected!=context.slots.end() && selected->generation==(slot.bootname=="A"?4U:3U);
        });
}

inline bool job5_rolling_scope(const native::NorBootPolicy& policy,const lineage::RetirementPlan& retirement) {
    return retirement.previous_boundary==0 && retirement.reservations.size()==2 && retirement.archives.size()==2 &&
        retirement.reservations[0].generation==1 && retirement.reservations[1].generation==2 &&
        std::ranges::all_of(policy.slots,[&](const auto& slot) {
            const auto& retired=retirement.reservations[slot.bootname=="A"?1:0];
            return std::ranges::count_if(retirement.archives,[&](const auto& archive) {
                return archive.slot==slot.id && archive.generation==retired.generation &&
                    archive.job==retired.job && archive.operation==retired.job;
            })==1;
        });
}

inline bool matches_retained_slot_job(const update::RootConfigPublicationRequest& job,
        const storage::ConfigInstalledSlot& slot,const storage::ConfigBranchSelections& selection) {
    const auto selected=std::ranges::find(selection.slots,slot.slot,&storage::ConfigBranchSlotSelection::slot);
    const auto& target=job.target;
    return selected!=selection.slots.end() && *selected==target && target.slot==slot.slot &&
        target.install_generation==slot.generation && target.job_id==slot.job_id &&
        target.install_operation_id==slot.operation_id && target.release_sha256==slot.release_sha256;
}

inline void require_factory_health_inputs(const Json& health,Json metadata,Json records,
        std::string_view metadata_id,std::string_view record_id,const rauc_journal_slots::Retained::HealthRoots& health_windows,
        bool require_lineage=false) {
    const auto root=health_windows.find(std::string(record_id));
    need(root!=health_windows.end() && health.at("mount_namespace")=="inherited-private-lab" &&
        launch::development::root_branch_path(health.at("health_window_root"))==root->second,
        "COW factory checkpoint health window binding");
    metadata["reservation_id"]=metadata_id;
    records["reservation_id"]=record_id;
    records["health_window_root"]=root->second.string();
    if(require_lineage){
        need(records.contains("lineage_checkpoint"),"COW rolling checkpoint required by retained health policy");
    }else{records.erase("lineage_checkpoint");}
    records.erase("retained_health_windows");
    need(health.at("metadata")==metadata,"COW factory checkpoint metadata binding");
    const auto scope=launch::record_settings(health.at("records"));
    for(const auto& [id,path]:scope.retained_health_windows){
        const auto retained=health_windows.find(id);
        need(retained!=health_windows.end() && retained->second==path,"COW factory checkpoint retained health root");
    }
    auto settings=health.at("records");
    settings.erase("retained_health_windows");
    need(settings==records,"COW factory checkpoint records binding");
}

inline bool complete_v1_prefix(const update::RootJobRecordInventory& records,std::uint32_t boundary) {
    if (!records.ok() || boundary==0) { return false; }
    std::set<std::uint64_t> generations;
    for (const auto& row:records.jobs) {
        if (!row.scope || row.scope->generation==0) { return false; }
        const auto generation=row.scope->generation;
        if (generation<=boundary && !generations.insert(generation).second) { return false; }
    }
    return generations.size()==boundary;
}

inline std::vector<lineage::RetiredReservation> reservation_retention_bindings(const update::RootJobRecordInventory& records,
        const update::RootConfigJobInventory& metadata,const Json& record_rows,std::uint32_t boundary) {
    std::vector<lineage::RetiredReservation> bindings;
    for (const auto& row:record_rows) {
        const auto& generation=row.at("generation");
        if (generation.is_null() || generation>boundary) { continue; }
        const auto& metadata_id=row.at("metadata_reservation_id");
        need(metadata_id.is_string() && row.at("boot_slot").is_null(),"COW checkpoint reservation still retained or unpaired");
        const auto record=std::ranges::find(records.jobs,row.at("reservation_id").get<std::string>(),
            &update::RootJobRecordInventoryRow::reservation_id);
        const auto ledger=std::ranges::find(metadata.jobs,metadata_id.get<std::string>(),&update::RootConfigJobInventoryRow::reservation_id);
        need(record!=records.jobs.end() && record->scope && record->retention_binding && ledger!=metadata.jobs.end() &&
             ledger->request && ledger->retention_binding && !ledger->pending,"COW checkpoint reservation physical binding unavailable");
        const auto& scope=*record->scope;
        const auto& target=ledger->request->target;
        need(generation==scope.generation && row.at("job")==scope.job_id && target.job_id==scope.job_id &&
             target.install_generation==scope.generation && target.install_operation_id==scope.installation_operation &&
             target.release_sha256==scope.release_sha256,"COW checkpoint reservation scope changed");
        bindings.push_back({lineage::retirement_generation(generation),scope.job_id,record->reservation_id,ledger->reservation_id,
            *record->retention_binding,*ledger->retention_binding});
    }
    std::ranges::sort(bindings,{},&lineage::RetiredReservation::generation);
    return bindings;
}

inline bool archive_inventory_ready(const Json& report) {
    return std::ranges::all_of(report.at("blockers"),[](const auto& blocker) {return blocker.at("reason")=="archive_quota";});
}

inline bool archive_inventory_reclaimable(const Json& report,const lineage::RetirementPlan& plan) {
    return std::ranges::all_of(report.at("blockers"),[&](const auto& blocker) {
        if(blocker.at("reason")=="archive_quota"){return true;}
        if(blocker.at("reason")!="archive_recovery"){return false;}
        return std::ranges::any_of(plan.archives,[&](const auto& expected) {
            return blocker.at("slot")==expected.slot&&blocker.at("leaf")==
                expected.slot+"-g"+std::to_string(expected.generation)+"-"+expected.manifest_sha256;
        });
    });
}

inline bool retirement_pending(const lineage::RetirementPlan& plan,const update::RootJobRecordInventory& records,
        const update::RootConfigJobInventory& metadata,const Json& archive_report) {
    for(const auto& entry:plan.reservations){
        if(std::ranges::find(records.jobs,entry.record_id,&update::RootJobRecordInventoryRow::reservation_id)!=records.jobs.end() ||
           std::ranges::find(metadata.jobs,entry.metadata_id,&update::RootConfigJobInventoryRow::reservation_id)!=metadata.jobs.end()){return true;}
    }
    for (const auto& slot:archive_report.at("slots")) {
        for (const auto& actual:slot.at("archives")) {
            if(std::ranges::any_of(plan.archives,[&](const auto& entry){
                return slot.at("slot")==entry.slot && actual.at("generation")==entry.generation &&
                    actual.at("manifest_sha256")==entry.manifest_sha256;
            })){return true;}
        }
    }
    return false;
}

inline std::vector<lineage::RetiredArchive> archive_retention_bindings(const Json& report,
        const std::vector<lineage::RetiredReservation>& reservations,std::uint32_t boundary) {
    std::vector<lineage::RetiredArchive> archives;
    std::set<std::uint32_t> paired;
    for (const auto& slot:report.at("slots")) {
        const auto name=slot.at("slot").get<std::string>();
        const auto& references=slot.at("reference_root");
        const auto& stages=slot.at("archive_root");
        for (const auto& row:slot.at("archives")) {
            const auto generation=lineage::retirement_generation(row.at("generation"));
            if (generation>boundary || row.at("selected_verified")==true) { continue; }
            need(row.at("archive_status")=="verified" && row.at("record_status")=="published" &&
                row.at("draft").is_null() && row.at("temporary_draft").is_null(),"COW checkpoint archive proof unavailable");
            const auto reservation=std::ranges::find(reservations,generation,&lineage::RetiredReservation::generation);
            if (generation) {
                need(reservation!=reservations.end() && row.at("job")==reservation->job &&
                    row.at("record_reservations")==Json::array({reservation->record_id}) &&
                    row.at("metadata_reservations")==Json::array({reservation->metadata_id}) && paired.insert(generation).second,
                    "COW checkpoint archive reservation proof");
            } else {
                need(row.at("job").is_null() && row.at("install_operation").is_null() &&
                    row.at("record_reservations").empty() && row.at("metadata_reservations").empty(), "COW checkpoint factory archive scope");
            }
            const auto& bundle=row.at("bundle");
            archives.push_back({generation,name,row.at("manifest_sha256").get<std::string>(),
                generation?row.at("job").get<std::string>():std::string{},
                generation?row.at("install_operation").get<std::string>():std::string{},
                row.at("record_sha256").get<std::string>(),bundle.at("job").get<std::string>(),
                bundle.at("sha256").get<std::string>(),lineage::unsigned_field(bundle.at("bytes")),
                lineage::decode_node(references.at("directory")),lineage::decode_node(references.at("owner_lock")),
                lineage::decode_node(row.at("record")),lineage::decode_node(stages.at("directory")),
                lineage::decode_node(stages.at("owner_lock")),lineage::decode_node(row.at("archive_directory")),
                lineage::decode_node(row.at("archive_owner_lock")),lineage::decode_node(row.at("archive_file"))});
        }
    }
    need(paired.size()==reservations.size(),"COW checkpoint archive for a retiring reservation is missing");
    std::ranges::sort(archives,[](const auto& a,const auto& b){return std::tie(a.slot,a.generation,a.manifest_sha256)<
        std::tie(b.slot,b.generation,b.manifest_sha256);});
    return archives;
}

inline std::optional<lineage::Payload> plan_retirement_checkpoint(const rauc_record_publication::Records& history,
        const storage::ConfigInstallContext& context,const storage::ConfigBranchSelectionDocument& selected,
        const std::optional<lineage::Verified>& active,const update::RootJobRecordInventory& records,
        const update::RootConfigJobInventory& metadata,const Json& record_rows,const Json& archive_report,
        const rauc_health_checkpoint::Verified* rolling=nullptr) {
    need(context.slots.size()==2,"COW checkpoint requires two retained slots");
    if (std::ranges::any_of(context.slots,[](const auto& slot){return !slot.generation;})) { return {}; }
    if(active&&active->format_version>=3&&!rolling){return {};}
    auto proposal=lineage::plan_payload(history,context,selected,active,rolling);
    const bool upgrade=active&&!active->retirement&&complete_v1_prefix(records,active->generation);
    const auto previous_boundary=active&&!upgrade?active->generation:0U;
    if (!proposal) {
        if (active&&!upgrade) { return {}; }
        const auto bytes=storage::encode_config_install_context(context);
        need(bytes && (!active || (active->revision<std::numeric_limits<std::uint64_t>::max() &&
             active->matches_metadata(context,selected))),"COW checkpoint upgrade metadata or revision");
        proposal=lineage::Payload{active?active->revision+1:1U,active?active->generation:0U,active?active->sha256:std::string{},
            active?boot_effect_record::sha(active->boundary.state().latest_good->bytes):std::string{},
            *bytes,std::string(selected.bytes()),active?active->witnesses:rauc_record_publication::Records{}};
    }
    auto reservations=reservation_retention_bindings(records,metadata,record_rows,proposal->generation);
    auto archives=archive_retention_bindings(archive_report,reservations,proposal->generation);
    if (reservations.empty()&&archives.empty()) { return {}; }
    proposal->retirement=lineage::RetirementPlan{previous_boundary,std::move(reservations),std::move(archives)};
    const auto bytes=lineage::encode(*proposal);
    (void)lineage::verify(bytes,{0,proposal->revision,boot_effect_record::sha(bytes)});
    return proposal;
}

struct MeasuredSlot { std::string slot,release_sha256; };

struct InspectedSlotIdentity {
    std::string slot;
    update::Digest reference,manifest;
    platform::FileNodeId reference_node;
    native::ArtifactIdentity artifact;
    std::array<platform::FileNodeId,3> artifact_nodes;
    native::ConfigBranchSlotDevice device;
    bool operator==(const InspectedSlotIdentity&) const = default;
};
using InspectedPairIdentity=std::array<InspectedSlotIdentity,2>;

inline void require_inspect_pair(RecheckDiagnostic& diagnostic,const InspectedPairIdentity& initial,
        const InspectedPairIdentity& final,const update::UpdateWindow& operation,launch::SteadyClock::time_point deadline) {
    diagnostic.require(initial==final,"signed_pair_identity",static_cast<unsigned>(native::ReleaseFilesError::changed));
    diagnostic.require(operation.live()&&launch::SteadyClock::now()<deadline,"signed_pair_window",
        static_cast<unsigned>(native::ReleaseFilesError::window_closed));
}

inline InspectedSlotIdentity inspect_slot_identity(const native::VerifiedReleaseFiles& files,
        const native::PinnedConfiguration& reference,native::ConfigBranchSlotDevice device) {
    const auto& document=files.reference();
    const auto& artifact=*files.release()->artifact();
    const auto nodes=artifact.nodes();
    need(nodes && boot_effect_record::sha(reference.bytes())==hs(document.sha256()),"COW retention inspected slot binding");
    return {document.reference().slot,document.sha256(),document.reference().manifest,reference.node(),artifact.identity(),
        {nodes->root,nodes->owner_lock,nodes->artifact},device};
}

inline Json summarize(const update::RootConfigPublicationResult& metadata,const native::NorBootPolicy& nor,
        const update::RootConfigJobInventory& ledgers,const update::RootJobRecordInventory& records,
        const std::array<MeasuredSlot,2>& measured,const std::optional<inventory::Snapshot>& journal,
        std::size_t generic_count){
    need(metadata.context&&metadata.selection&&records.ok()&&ledgers.outcome==storage::StoreOutcome::loaded,
         "COW retention inventory unavailable");
    const auto& selection=metadata.selection->selections();
    const bool complete=metadata.phase==update::RootConfigPublicationPhase::complete;
    bool matched=complete&&selection.slots.size()==measured.size();
    auto slots=Json::array();
    for(const auto& slot:measured){
        const auto selected=std::ranges::find(selection.slots,slot.slot,&storage::ConfigBranchSlotSelection::slot);
        const bool bound=complete&&selected!=selection.slots.end()&&selected->release_sha256==slot.release_sha256;
        matched=matched&&bound;
        slots.push_back({{"slot",slot.slot},{"release_sha256",slot.release_sha256},{"selection_bound",bound},
            {"reset_epoch",bound?Json(selected->reset_epoch):Json(nullptr)},
            {"reset_generation",bound?Json(selected->reset_generation):Json(nullptr)}});
    }
    const auto kept_slot=[&](const auto& predicate)->Json {
        if(matched){
            const auto row=std::ranges::find_if(selection.slots,predicate);
            if(row!=selection.slots.end()){return row->slot;}
        }
        return nullptr;
    };
    auto ledger_rows=Json::array(),record_rows=Json::array(),blockers=Json::array();
    bool unresolved{};
    for(const auto& row:ledgers.jobs){
        const auto slot=row.request?kept_slot([&](const auto& value){return value==row.request->target;}):Json(nullptr);
        const char* phase="unresolved";
        if(row.observed_phase){
            switch(*row.observed_phase){
                case update::RootConfigJobPhase::reserved:phase="reserved";break;
                case update::RootConfigJobPhase::context_published:phase="context_published";break;
                case update::RootConfigJobPhase::committed:phase="committed";break;
            }
        }
        const bool newer_context=row.request&&metadata.context->revision-1>row.request->context_revision&&
            selection.revision-1>row.request->selection_revision;
        unresolved=unresolved||row.pending||(!row.observed_phase&&!newer_context);
        ledger_rows.push_back({{"reservation_id",row.reservation_id},{"pending_manifest",row.pending},
            {"job",row.request?Json(*row.request->target.job_id):Json(nullptr)},{"observed_phase",phase},
            {"declared_stage_bytes",row.request?Json(row.declared_stage_bytes):Json(nullptr)},
            {"boot_slot",slot}});
        if(row.retiring){ledger_rows.back()["retiring"]=true;}
    }
    const bool history_closed=journal&&!journal->last_good_staging&&!journal->health_staging&&
        (!journal->install||(!journal->install->pending&&!journal->install->staging));
    for(const auto& row:records.jobs){
        Json item{{"reservation_id",row.reservation_id},{"declared_record_bytes",nullptr},{"job",nullptr},
            {"generation",nullptr},{"metadata_reservation_id",nullptr},{"boot_slot",nullptr},{"journal_lineage",false}};
        if(row.retiring){item["retiring"]=true;}
        if(row.scope){
            const auto& scope=*row.scope;
            const auto matches_scope=[&](const storage::ConfigBranchSlotSelection& value){
                return value.job_id==scope.job_id&&value.install_operation_id==scope.installation_operation&&
                    value.install_generation==scope.generation&&value.release_sha256==scope.release_sha256&&
                    value.reset_epoch==scope.reset_epoch&&value.reset_generation==scope.reset_generation&&
                    launch::bootname(nor,value.slot)==scope.target_slot;
            };
            item["job"]=scope.job_id;item["generation"]=scope.generation;
            item["declared_record_bytes"]=row.reserved_bytes;
            item["boot_slot"]=kept_slot(matches_scope);
            item["journal_lineage"]=history_closed&&scope.generation<=journal->latest_generation;
            const auto pairs=[&](const update::RootConfigJobInventoryRow& ledger){
                return !ledger.pending&&ledger.request&&matches_scope(ledger.request->target)&&
                    launch::bootname(nor,ledger.request->source_slot)==scope.source_slot;
            };
            if(std::ranges::count_if(ledgers.jobs,pairs)==1){
                item["metadata_reservation_id"]=std::ranges::find_if(ledgers.jobs,pairs)->reservation_id;
            }
        }
        unresolved=unresolved||item["metadata_reservation_id"].is_null();
        record_rows.push_back(std::move(item));
    }
    for(const auto& ledger:ledger_rows){
        unresolved=unresolved||std::ranges::none_of(record_rows,[&](const auto& row){
            return row["metadata_reservation_id"]==ledger["reservation_id"];
        });
    }
    if(!matched){blockers.push_back("slot_lineage");}
    if(unresolved){blockers.push_back("reservation_recovery");}
    if(ledgers.jobs.size()>=ledgers.limit){blockers.push_back("metadata_quota");}
    if(records.jobs.size()>=records.limit){blockers.push_back("record_quota");}
    if(!history_closed){blockers.push_back("journal_recovery");}
    else {
        try {rauc_journal_slots::Publisher::check_fresh_fixed_health_capacity(journal->entries,generic_count);}
        catch(const std::runtime_error&){blockers.push_back("journal_quota");}
    }
    return {{"event","config_retention_inventory"},{"version",1},{"slots",slots},
        {"registry_id",selection.registry_id},{"selection_revision",selection.revision},
        {"context_revision",metadata.context->revision},{"metadata_limit",ledgers.limit},{"metadata_jobs",ledger_rows},
        {"record_limit",records.limit},{"record_jobs",record_rows},
        {"journal_entries",journal?Json(journal->entries):Json(nullptr)},{"journal_history_complete",history_closed},
        {"journal_latest_generation",journal?Json(journal->latest_generation):Json(nullptr)},
        {"journal_sha256",journal?Json(journal->sha256):Json(nullptr)},
        {"new_reservation_blockers",blockers},{"manager_registry_checked",false},
        {"reclamation_authority",false},{"production_admission",false}};
}

inline void append_manager_registry(Json& report,const update::RootConfigPublicationResult& metadata,
        const update::RootConfigJobInventory& ledgers,std::string_view current_slot,
        const manager_registry::RegistryPin* pin,std::string_view unavailable){
    report["version"]=2;
    if(!pin){
        report["manager_registry"]={{"status",unavailable}};
        report["manager_reclamation_blockers"]=Json::array({unavailable});
        return;
    }
    const auto& state=pin->state();
    const auto& selection=metadata.selection->selections();
    const auto selected=std::ranges::find(selection.slots,current_slot,&storage::ConfigBranchSlotSelection::slot);
    const bool lineage=state.registry_id==selection.registry_id&&selected!=selection.slots.end()&&
        selected->reset_epoch==state.reset_epoch&&selected->reset_generation==state.reset_generation&&
        manager_registry::branch_matches(state,*selected)&&
        std::ranges::any_of(report.at("slots"),[&](const auto& row){return row.at("slot")==current_slot&&row.at("selection_bound")==true;});
    const auto& hold=state.maintenance;
    const auto& barrier=state.barrier;
    const bool hold_active=hold&&!hold->release;
    auto held_ledgers=Json::array(),reset_ledgers=Json::array(),blockers=Json::array();
    for(const auto& row:ledgers.jobs){
        if(!row.request){continue;}
        const auto& target=row.request->target;
        if(hold_active&&target.job_id==hold->job_id&&target.prepared&&target.prepared->operation_id==hold->operation_id&&
           target.prepared->plan_sha256==hold->plan_sha256&&target.reset_epoch==hold->reset_epoch&&target.reset_generation==hold->reset_generation){
            held_ledgers.push_back(row.reservation_id);
        }
        if(barrier&&target.reset_epoch==state.reset_epoch&&target.reset_generation==state.reset_generation){
            const auto former_source=std::ranges::find(selection.slots,row.request->source_slot,&storage::ConfigBranchSlotSelection::slot);
            if(target.branch_id==barrier->branch_id||
               (former_source!=selection.slots.end()&&former_source->branch_id==barrier->branch_id&&
                former_source->reset_epoch==state.reset_epoch&&former_source->reset_generation==state.reset_generation)){
                reset_ledgers.push_back(row.reservation_id);
            }
        }
    }
    if(!lineage){blockers.push_back("manager_registry_lineage");}
    if(pin->staged_entries()>pin->staged_rollovers()){blockers.push_back("manager_registry_staging");}
    if(pin->staged_rollovers()){blockers.push_back("manager_registry_rollover_staging");}
    if(hold_active){blockers.push_back("source_hold");}
    if(barrier){blockers.push_back("reset_barrier");}
    report["manager_registry_checked"]=lineage;
    report["manager_reclamation_blockers"]=std::move(blockers);
    report["manager_registry"]={{"status",lineage?"verified":"lineage_mismatch"},{"registry_id",state.registry_id},
        {"revision",state.revision},{"sha256",pin->sha256()},{"staged_entries",pin->staged_entries()},
        {"format_version",state.format_version},{"jobs",state.jobs.size()},{"job_limit",storage::config_branch_job_limit},
        {"rollover_pending",state.rollover?state.rollover->pending.size():0U},
        {"reset_epoch",state.reset_epoch},{"reset_generation",state.reset_generation},
        {"source_hold",hold?Json{{"job",hold->job_id},{"operation",hold->operation_id},{"branch",hold->branch_id},
             {"active",hold_active},{"release_operation",hold->release?Json(hold->release->operation_id):Json(nullptr)},
             {"metadata_reservations",held_ledgers}}:Json(nullptr)},
        {"reset_barrier",barrier?Json{{"branch",barrier->branch_id},{"operation",barrier->operation_id},
             {"metadata_reservations",reset_ledgers}}:Json(nullptr)}};
}

inline Json run(std::string_view filename,CheckpointAction action=CheckpointAction::inspect){
    need(!::getuid()&&!::geteuid()&&!::getgid()&&!::getegid(),"COW retention Root identity");
    const bool close_abandonment=action==CheckpointAction::close_abandonment;
    const bool abandonment=action==CheckpointAction::observe_abandonment||close_abandonment;
    const bool inspect_only=action==CheckpointAction::inspect||abandonment;
    const auto mount_namespace = rauc_config_slot_mount::enter_for_policy(filename);
    std::optional<native::ProcessSignalBridge> signals;
    // The close actor forks a trusted Manager worker and stays single-threaded.
    // Signal termination is handled by parent-death fencing and durable reopen.
    if(action!=CheckpointAction::inspect&&!close_abandonment){signals.emplace();}
    Clock clock;
    const auto start=clock.now();need(start.has_value(),"COW retention clock");
    const auto started=launch::SteadyClock::now();
    const auto deadline=started+30s;
    const update::UpdateWindow operation{clock,*start,start->monotonic_ms+30000,5,
        signals?signals->cancellation():std::stop_token{}};
    const auto pinned=launch::pin_policy(launch::development::root_branch_path(Json(filename)),operation);
    const auto config=close_abandonment?launch::read_policy(pinned->bytes(),"sbk.edge.rauc-config-b8-close",
        {"format","version","installed_trust","metadata","records","manager_startup","plan_path","candidate"},"lineage_checkpoint"):
        abandonment?launch::read_policy(pinned->bytes(),"sbk.edge.rauc-config-b8-inspect",
            {"format","version","installed_trust","metadata","records","manager_startup","plan_path"},"lineage_checkpoint"):
        launch::read_policy(pinned->bytes(),"sbk.edge.rauc-config-retention",
        {"format","version","installed_trust","metadata","records"},"manager_startup",1,"lineage_checkpoint");
    const auto trust=launch::development::load_installed_bootstrap(
        launch::development::root_branch_path(config.at("installed_trust")),operation);
    need(trust.bootstrap!=nullptr,"COW retention signed trust");
    const auto nor=load_policy("/etc/sbk-boot-source.json");
    const Fd directory(::open("/state/nor-guard",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
    need(directory.get()>=0,"COW retention journal directory");
    const auto lease=owner_lease(directory.get(),true);
    auto job=launch::open_job_storage(config);
    const auto sector = environment();
    const auto boot=native::capture_linux_nor_boot(nor,operation);
    need(boot.boot&&nor.slots.size()==2&&boot.boot->facts().attempts.size()==2&&environment()==sector,"COW retention native boot");
    const auto current_boot = [&] {
        auto fresh = native::capture_linux_nor_boot(nor, operation);
        need(fresh.boot && fresh.boot->facts().boot == boot.boot->facts().boot &&
             fresh.boot->facts().current_slot == boot.boot->facts().current_slot &&
             fresh.boot->facts().root_major == boot.boot->facts().root_major &&
             fresh.boot->facts().root_minor == boot.boot->facts().root_minor &&
             environment() == sector, "COW retention boot or NOR changed");
        return fresh.boot;
    };
    const auto inactive = rauc_config_slot_mount::open(trust.bootstrap->settings(), nor, *boot.boot, operation, mount_namespace.get());
    const auto admitted=[](const void* raw) noexcept{return static_cast<const update::UpdateWindow*>(raw)->live();};
    const storage::FileOperation work{deadline,operation.stop,admitted,&operation};
    const auto metadata=job.publisher->inspect(work,update::RootMetadataRead::read_only);
    need(metadata.context && metadata.selection, "COW retention metadata unavailable");
    const auto archives=launch::authenticate_installed_archives(*trust.bootstrap,metadata.context.get(),
        boot.boot->facts().current_slot,operation,nullptr,native::StagingAccess::inspect);
    const bool rolling_inspect=action==CheckpointAction::inspect && trust.bootstrap->settings().slots && job.health_window_root;
    const bool factory_pair_recheck=!inspect_only && trust.bootstrap->settings().slots &&
        job.health_window_root && factory_retirement_pair(*metadata.context,nor);
    const bool job5_pair=trust.bootstrap->settings().slots && job.health_window_root &&
        job5_retirement_pair(*metadata.context,nor);
    const bool job5_pair_recheck=!inspect_only && job5_pair;
    const bool retirement_pair_recheck=factory_pair_recheck||job5_pair_recheck;
    const bool reobserve_pair=abandonment||rolling_inspect||retirement_pair_recheck;
    std::array<std::shared_ptr<const native::PinnedConfiguration>,2> slot_references;
    if(reobserve_pair){
        slot_references[0]=native::read_pinned_configuration(archives.current_files.record,operation).configuration;
        slot_references[1]=native::read_pinned_configuration(archives.fallback_files.record,operation).configuration;
        need(slot_references[0]&&slot_references[1],"COW retention protected slot references");
    }
    const auto paired=archives.verify(operation);
    need(paired.pair&&paired.pair->current().reference().reference().slot==boot.boot->facts().current_slot,
        "COW retention native boot pair");
    const auto measured_boot = current_boot();
    std::array<MeasuredSlot,2> measured;
    InspectedPairIdentity initial_pair{};
    std::vector<rauc_config_retained_slots::SelectedArchive> selected;
    std::size_t index{};
    for(const auto* slot:{&paired.pair->current(),&paired.pair->fallback()}){
        const auto& reference=slot->reference().reference();
        const auto reader=slot->config_branch_slot_reader(operation);
        need(reader.device&&measured_boot->check_slot_device(reference.slot,*reader.device,operation)==native::ReleaseFilesError::none,
             "COW retention slot reader changed");
        if(reobserve_pair){initial_pair.at(index)=inspect_slot_identity(*slot,*slot_references.at(index),*reader.device);}
        if (trust.bootstrap->settings().slots) {
            const auto context = std::ranges::find(metadata.context->slots, reference.slot, &storage::ConfigInstalledSlot::slot);
            need(context != metadata.context->slots.end(), "COW retention selected archive lineage");
            selected.push_back({*context, slot->reference().sha256(), slot->release()->artifact()});
        }
        measured.at(index++)={reference.slot,hs(reference.manifest)};
    }
    std::optional<manager_registry::StartupRegistry> manager_startup;
    std::unique_ptr<manager_registry::RegistryPin> manager_pin;
    std::string_view manager_unavailable;
    if(config.contains("manager_startup")){
        manager_startup=manager_registry::startup_registry(config.at("manager_startup"),config.at("metadata"),operation);
        try {manager_pin=std::make_unique<manager_registry::RegistryPin>(manager_startup->registry,manager_startup->owner,operation);}
        catch(const manager_registry::RegistryBusy&){manager_unavailable="manager_registry_busy";}
        catch(const std::runtime_error&){manager_unavailable="manager_registry_unavailable";}
    }
    const auto ledgers=job.publisher->inspect_jobs(work);
    const auto records=job.records->inspect_inventory(work);
    std::shared_ptr<rauc_lineage_checkpoint::Reader> lineage_checkpoint;
    std::optional<CheckpointPublication> publication;
    bool checkpoint_matches_metadata = true;
    auto checkpoint_root = job.checkpoint_root;
    if (config.contains("lineage_checkpoint")) {
        const auto& declared=config.at("lineage_checkpoint");
        if (declared.is_object()) { publication=checkpoint_publication(declared); }
        const auto path=publication?publication->root:launch::development::root_branch_path(declared);
        need(!checkpoint_root || *checkpoint_root == path, "COW lineage checkpoint roots disagree");
        checkpoint_root = path;
    }
    need(inspect_only || (publication && job.checkpoint_root==checkpoint_root),
        "COW checkpoint requires a publication scope and common reader root");
    if (checkpoint_root) {
        need(trust.bootstrap->settings().slots.has_value(), "COW lineage checkpoint requires installed trust v2");
        lineage_checkpoint = std::make_shared<rauc_lineage_checkpoint::Reader>(*checkpoint_root, operation);
        if (const auto& checkpoint = lineage_checkpoint->checkpoint()) {
            checkpoint_matches_metadata = launch::matches_checkpoint_metadata(*checkpoint, metadata);
        }
    }
    std::optional<inventory::Snapshot> journal;
    std::shared_ptr<rauc_journal_slots::Retained> history;
    auto health_windows=job.retained_health_windows;
    std::optional<rauc_config_branch_abandonment::ReservedPreimages> unused;
    std::unique_ptr<platform::DurableFiles> candidate_health;
    const auto unused_health=[&]{
        if(!candidate_health){return true;}
        const auto rows=candidate_health->list("",1);
        return rows.ok()&&rows.entries.size()==1&&rows.entries.front().name=="owner.lock"&&
            !rows.entries.front().directory&&rows.entries.front().bytes==0&&candidate_health->check_root().ok();
    };
    if(abandonment){
        need(manager_pin&&trust.bootstrap->settings().slots&&operation.live(),"B8 protected startup inputs");
        if(job.health_window_root){candidate_health=launch::open_files(*job.health_window_root);}
        need(unused_health(),"B8 candidate health window is not empty");
        const auto fence=job.publisher->abandonment_index();
        if(close_abandonment){
            need(fence&&manager_startup&&manager_startup->abandonment_root&&
                manager_startup->abandonment_root==launch::record_settings(config.at("records")).abandonment_root,
                "B8 Root and Manager fences differ");
        }
        const auto plan=launch::development::read_root_branch_plan(config.at("plan_path"),operation);
        const auto cut=fence?fence->read(plan.plan.operation_id,work):storage::BranchAbandonmentRead{storage::StoreOutcome::not_initialized,{},{}};
        need(cut.outcome==storage::StoreOutcome::not_initialized||cut.outcome==storage::StoreOutcome::loaded,"B8 Root fence unreadable");
        unused=cut.record?rauc_config_branch_abandonment::reopen_cancelled(config.at("plan_path"),job,nor,*boot.boot,metadata,operation,work):
            rauc_config_branch_abandonment::inspect_reservations(config.at("plan_path"),job,nor,*boot.boot,operation,work);
        const auto& jobs=manager_pin->state().jobs;
        need(cut.record||std::ranges::any_of(jobs,[&](const auto& row){return row.plan==unused->plan.plan;}),"B8 exact Manager job missing");
    }else if(job.health_window_root){health_windows.emplace(job.record_id,*job.health_window_root);}
    const bool rolling_lineage=lineage_checkpoint&&lineage_checkpoint->checkpoint()&&
        lineage_checkpoint->checkpoint()->format_version>=3;
    if (checkpoint_matches_metadata) {
        try {
            history=rauc_journal_slots::Retained::open(*job.records,unused?std::string_view(job.record_id):std::string_view{},directory.get(),lease.get(),
                {deadline,work.stop,admitted,&operation},0,0,lineage_checkpoint,health_windows,
                rauc_journal_slots::Retained::Capture::retirement_history);
            journal=inventory::capture(directory.get(),lease.get(),{},0,0,inventory::FormatSet::fallback_install,history.get());
        }catch(const std::runtime_error&){} // The report keeps unresolved resources charged.
    }
    auto result=summarize(metadata,nor,ledgers,records,measured,journal,job.generic_count);
    if(manager_startup){
        append_manager_registry(result,metadata,ledgers,boot.boot->facts().current_slot,manager_pin.get(),manager_unavailable);
    }
    if(job5_pair&&history&&journal&&manager_pin){
        if(const auto& audit=history->retirement_history(operation);audit&&audit->rolling.contains(4)){
            const auto& last_good=audit->rolling.at(4)->frontier(operation).payload().last_good_sha256;
            const auto& rollover=manager_pin->state().rollover;
            result["job5_rolling"]={{"last_good_sha256",last_good},
                {"rollover_checkpoint_sha256",rollover?Json(rollover->checkpoint_sha256):Json(nullptr)}};
        }
    }
    std::optional<rauc_config_retained_slots::Inventory> installed;
    const auto* retirement=lineage_checkpoint&&lineage_checkpoint->checkpoint()&&checkpoint_matches_metadata&&
        lineage_checkpoint->checkpoint()->retirement?&*lineage_checkpoint->checkpoint()->retirement:nullptr;
    if (trust.bootstrap->settings().slots) {
        const auto authorized=retirement?std::span<const lineage::RetiredArchive>(retirement->archives):
            std::span<const lineage::RetiredArchive>{};
        installed.emplace(trust.bootstrap->settings(), selected, ledgers, records, nor, operation, authorized);
        result["version"] = 3;
        result["installed_archive_inventory"] = installed->report();
    }
    if(unused){
        need(journal&&history&&installed&&manager_pin,"B8 source inventory unavailable");
        const auto& plan=unused->plan.plan;
        std::optional<rauc_config_branch_abandonment::CancelledStage> cancelled;
        if(close_abandonment){
            const auto candidate=launch::development::parse_installed_request(config.at("candidate").get<std::string>());
            need(candidate.has_value(),"B8 cancelled bundle identity missing");
            cancelled.emplace(trust.bootstrap->settings().candidate_stage,*candidate,*unused,operation);
        }
        const bool archives_clear=installed->pin_unreferenced(trust.bootstrap->settings().candidate_stage,
            plan.job_id,unused->records.scope.installation_operation,plan.operation_id,operation);
        const auto images=rauc_config_branch_abandonment::verify_boot_preimage(
            directory.get(),lease.get(),nor,*boot.boot,sector,history,*journal,*unused,operation);
        const root_reader_source::SlotPair root_readers(boot.boot->facts().current_bootname,images);
        const bool root_reader_pair=root_readers.branch_abandonment_supported();
        constexpr auto message="B8 observation inputs changed";
        const auto verify_b8_pair=[&](RecheckDiagnostic& diagnostic) {
            using Error=native::ReleaseFilesError;
            diagnostic.require(operation.live()&&launch::SteadyClock::now()<deadline,"b8_signed_pair_window",
                static_cast<unsigned>(Error::window_closed),message);
            // Raw slot hashing and journal reads are complete. Take a new
            // read view under the original operation and the same archives.
            diagnostic.checking("b8_signed_pair_capture");
            const auto fresh=archives.verify(operation);
            diagnostic.require(fresh.pair!=nullptr,"b8_signed_pair_capture",static_cast<unsigned>(fresh.error),message);
            InspectedPairIdentity final_pair{};
            std::array<native::BootSlotDevice,2> devices;
            const std::array slots{&fresh.pair->current(),&fresh.pair->fallback()};
            for(std::size_t i=0;i<slots.size();++i){
                diagnostic.checking("b8_signed_pair_reference");
                const auto reference_error=slot_references[i]->check(operation);
                diagnostic.require(reference_error==Error::none,"b8_signed_pair_reference",static_cast<unsigned>(reference_error),message);
                diagnostic.checking("b8_signed_pair_reader");
                const auto reader=slots[i]->config_branch_slot_reader(operation);
                diagnostic.require(reader.device.has_value(),"b8_signed_pair_reader",static_cast<unsigned>(reader.error),message);
                final_pair[i]=inspect_slot_identity(*slots[i],*slot_references[i],*reader.device);
                devices[i]={final_pair[i].slot,final_pair[i].device};
            }
            require_inspect_pair(diagnostic,initial_pair,final_pair,operation,deadline);
            diagnostic.checking("b8_boot_capture");
            const auto final_boot=current_boot();
            diagnostic.checking("b8_boot_pin");
            const auto boot_error=final_boot->check_slot_devices(devices,operation);
            diagnostic.require(boot_error==Error::none,"b8_boot_pin",static_cast<unsigned>(boot_error),message);
            diagnostic.checking("b8_manager_reader_pair");
            const bool capable=fresh.pair->current().check_config_branch_reader(operation,true,true)==Error::none&&
                fresh.pair->fallback().check_config_branch_reader(operation,true,true)==Error::none;
            diagnostic.checking("b8_nor");
            diagnostic.require(environment()==sector,"b8_nor",0,message);
            diagnostic.checking("b8_signed_pair");
            const auto pair_error=fresh.pair->check(operation);
            diagnostic.require(pair_error==Error::none,"b8_signed_pair",static_cast<unsigned>(pair_error),message);
            diagnostic.require(operation.live()&&launch::SteadyClock::now()<deadline,"b8_deadline",0,message);
            return capable;
        };
        std::optional<RecheckDiagnostic> diagnostic(std::in_place,operation,started,deadline);
        diagnostic->checking("b8_reservation_readback");
        const auto recheck=unused->binding?
            rauc_config_branch_abandonment::inspect_reservations(config.at("plan_path"),job,nor,*boot.boot,operation,work):
            rauc_config_branch_abandonment::reopen_cancelled(config.at("plan_path"),job,nor,*boot.boot,metadata,operation,work);
        diagnostic->checking("b8_metadata_readback");
        const auto latest=job.publisher->inspect(work,update::RootMetadataRead::read_only);
        diagnostic->checking("b8_journal_readback");
        const auto latest_journal=inventory::capture(directory.get(),lease.get(),{},0,0,inventory::FormatSet::fallback_install,history.get());
        diagnostic->checking("b8_manager_registry_pin");
        manager_pin->check(operation);
        diagnostic->checking("b8_installed_archives");
        installed->check(operation);
        diagnostic->checking("b8_root_reader_pair");
        root_readers.check();
        diagnostic->require(recheck.binding==unused->binding,"b8_reservations",0,message);
        diagnostic->require(recheck.records==unused->records,"b8_records",0,message);
        diagnostic->require(recheck.plan.plan==plan,"b8_plan",0,message);
        diagnostic->require(latest.context&&*latest.context==*metadata.context,"b8_context",0,message);
        diagnostic->require(latest.selection&&latest.selection->sha256()==metadata.selection->sha256(),"b8_selection",0,message);
        diagnostic->require(latest_journal.sha256==journal->sha256,"b8_journal",0,message);
        diagnostic->checking("b8_candidate_health");
        diagnostic->require(unused_health(),"b8_candidate_health",0,message);
        diagnostic->checking("b8_policy_pin");
        const auto policy_error=pinned->check(operation);
        diagnostic->require(policy_error==native::ReleaseFilesError::none,"b8_policy_pin",static_cast<unsigned>(policy_error),message);
        diagnostic->checking("b8_plan_pin");
        const auto plan_error=unused->plan.input->check(operation);
        diagnostic->require(plan_error==native::ReleaseFilesError::none,"b8_plan_pin",static_cast<unsigned>(plan_error),message);
        const bool manager_reader_pair=verify_b8_pair(*diagnostic);
        diagnostic.reset();
        Json report={{"event","b8_pre_effect_sources_observed"},{"version",1},{"archives_unreferenced",archives_clear},
            {"reservation_bytes_unused",unused->binding.has_value()},{"journal_sha256",journal->sha256},{"nor_sha256",boot_effect_record::sha(sector)},
            {"manager_reader_pair_supports_b8",manager_reader_pair},{"root_reader_pair_supports_b8",root_reader_pair},
            {"abandonment_authorized",false}};
        if(!close_abandonment){return report;}
        need(archives_clear&&manager_reader_pair&&root_reader_pair,"B8 signed reader or archive gate refused close");
        const auto& selection=metadata.selection->selections();
        const auto active=std::ranges::find(selection.slots,boot.boot->facts().current_slot,&storage::ConfigBranchSlotSelection::slot);
        need(active!=selection.slots.end()&&manager_startup,"B8 active Manager slot");
        const auto state=manager_pin->state();
        const auto registry_digest=manager_pin->sha256();
        const auto evidence=boot_effect_record::sha(Json{{"source",active->slot},{"images",images},{"journal",journal->sha256},
            {"cancelled_stage",cancelled->sha256()},
            {"selection",metadata.selection->sha256()}}.dump());
        rauc_config_branch_abandonment::ObservedSources sources(*unused,job.metadata_id,evidence,
            [&]{return operation.live()&&mount_namespace&&mount_namespace->current();},[&]{
                (void)current_boot();
                history->check_owner(directory.get(),lease.get(),0,0);
                cancelled->check(operation);
                installed->check(operation);
                root_readers.check();
                const auto observed=inventory::capture(directory.get(),lease.get(),{},0,0,inventory::FormatSet::fallback_install,history.get());
                if(observed.sha256!=journal->sha256||!unused_health()||
                    pinned->check(operation)!=native::ReleaseFilesError::none||
                    unused->plan.input->check(operation)!=native::ReleaseFilesError::none){return false;}
                RecheckDiagnostic cut_diagnostic(operation,started,deadline);
                return verify_b8_pair(cut_diagnostic);
            });
        update::RootBranchAbandonment transaction(*job.publisher,*job.records,job.publisher->abandonment_index(),sources);
        const auto closed=transaction.run_pre_effect(state,plan,{job.metadata_id,unused->records},work,[&](const auto& permit){
            manager_pin->check(operation);
            manager_pin.reset(); // Hand Manager's lock to the credential-checked worker.
            return rauc_config_branch_abandonment::ManagerWorker::apply(*manager_startup,*active,registry_digest,permit,operation,sector);
        });
        need(environment()==sector,"B8 close changed NOR");
        report["event"]="b8_pre_effect_close_result";
        report["outcome"]=static_cast<unsigned>(closed.outcome);
        report["abandonment_authorized"]=closed.outcome==storage::StoreOutcome::saved||closed.outcome==storage::StoreOutcome::loaded;
        return report;
    }
    std::optional<lineage::Payload> proposal;
    bool retention_verified{};
    if (lineage_checkpoint) {
        const auto& checkpoint = lineage_checkpoint->checkpoint();
        result["version"] = 4;
        result["lineage_checkpoint"] = {{"status", "unpublished"}};
        if (checkpoint) {
            const auto& last_good = checkpoint->boundary.state().latest_good;
            result["lineage_checkpoint"] = {{"status", checkpoint_matches_metadata ? "verified" : "metadata_mismatch"},
                {"revision", checkpoint->revision}, {"generation", checkpoint->generation}, {"sha256", checkpoint->sha256},
                {"format_version", checkpoint->format_version},
                {"journal_replay_verified", journal && journal->checkpoint_sha256 == checkpoint->sha256},
                {"last_good_revision", last_good?Json(last_good->value.revision):Json(nullptr)},
                {"last_good_sha256", last_good?Json(boot_effect_record::sha(last_good->bytes)):Json(nullptr)},
                {"running_slot", last_good?Json(rauc_install_record::slot_name(last_good->value.running)):Json(nullptr)},
                {"source_image_sha256", last_good?Json(last_good->value.source_sha256):Json(nullptr)},
                {"other_image_sha256", last_good?Json(last_good->value.other_sha256):Json(nullptr)}};
            if(checkpoint->retirement){result["lineage_checkpoint"]["retirement"]=lineage::encode_retirement(*checkpoint->retirement);}
            if (!checkpoint_matches_metadata) { result["new_reservation_blockers"].push_back("lineage_checkpoint_metadata"); }
        }
        auto& preview = result["lineage_checkpoint"]["next"];
        preview = {{"status", "retention_unresolved"}};
        const auto& blockers = result.at("new_reservation_blockers");
        const bool quotas_only = std::ranges::all_of(blockers, [](const auto& item) {
            return item == "metadata_quota" || item == "record_quota" || item == "journal_quota";
        });
        const bool pending=checkpoint && checkpoint->retirement && installed &&
            retirement_pending(*checkpoint->retirement,records,ledgers,installed->report());
        retention_verified=history && journal && installed && quotas_only && result.at("manager_registry_checked") == true &&
            result.at("manager_reclamation_blockers").empty() && archive_inventory_ready(installed->report());
        if(pending){preview={{"status","reclamation_pending"}};}
        else if (retention_verified) {
            try {
                const auto& audit=history->retirement_history(operation);
                const rauc_health_checkpoint::Verified* rolling=nullptr;
                if(audit){
                    const auto next=std::ranges::min_element(metadata.context->slots,{},&storage::ConfigInstalledSlot::generation);
                    need(next!=metadata.context->slots.end()&&next->generation<=UINT32_MAX,"rolling retirement generation bounds");
                    if(next->generation>1){
                        const auto prior=audit->rolling.find(static_cast<std::uint32_t>(next->generation-1));
                        if(prior!=audit->rolling.end()){rolling=&prior->second->frontier(operation);}
                    }
                }
                auto retained_records=audit?rauc_record_publication::Records{}:history->logical_records();
                proposal = plan_retirement_checkpoint(audit?audit->records:retained_records, *metadata.context,
                    *metadata.selection, checkpoint,records,ledgers,result.at("record_jobs"),installed->report(),rolling);
                preview = {{"status", "no_new_prefix"}};
                if (proposal) {
                    const auto bytes = rauc_lineage_checkpoint::encode(*proposal);
                    preview = {{"status", "verified"}, {"generation", proposal->generation}, {"revision", proposal->revision},
                        {"sha256", boot_effect_record::sha(bytes)}, {"last_good_sha256", proposal->last_good_sha256},
                        {"bytes", bytes.size()}, {"witness_count", rolling?rolling->payload().witnesses.size():proposal->witnesses.size()},
                        {"retirement",lineage::encode_retirement(*proposal->retirement)}};
                }
            } catch (const std::exception&) {
                proposal.reset();
                preview = {{"status", "predecessor_unverified"}};
            }
        }
    }
    using Error=native::ReleaseFilesError;
    const auto check_pin=[&](RecheckDiagnostic& diagnostic,const auto& pin,const char* phase) {
        diagnostic.checking(phase);
        const auto error=pin->check(operation);
        diagnostic.require(error==Error::none,phase,static_cast<unsigned>(error));
    };
    const auto check_inputs=[&](RecheckDiagnostic& diagnostic) {
        require_unchanged_metadata(diagnostic,metadata,job.publisher->inspect(work,update::RootMetadataRead::read_only));
        check_pin(diagnostic,pinned,"policy");
        check_pin(diagnostic,trust.bootstrap,"installed_trust");
        if(manager_startup){check_pin(diagnostic,manager_startup->input,"manager_policy");}
    };
    const auto check_fresh_pair=[&](RecheckDiagnostic& diagnostic) {
        // The new view is measured from the same authenticated archives and
        // bound to this retention operation. It is never a health grant.
        diagnostic.require(operation.live()&&launch::SteadyClock::now()<deadline,"signed_pair_window",
            static_cast<unsigned>(Error::window_closed));
        if(rolling_inspect&&lineage_checkpoint){diagnostic.checking("lineage_checkpoint");lineage_checkpoint->check(operation);}
        diagnostic.checking("signed_pair_capture");
        const auto fresh=archives.verify(operation);
        diagnostic.require(fresh.pair!=nullptr,"signed_pair_capture",static_cast<unsigned>(fresh.error));
        check_inputs(diagnostic);
        if(manager_pin){diagnostic.checking("manager_registry");manager_pin->check(operation);}
        InspectedPairIdentity final_pair{};
        std::array<native::BootSlotDevice,2> devices;
        const std::array slots{&fresh.pair->current(),&fresh.pair->fallback()};
        for(std::size_t i=0;i<slots.size();++i){
            check_pin(diagnostic,slot_references[i],"signed_pair_reference");
            diagnostic.checking("signed_pair_reader");
            const auto reader=slots[i]->config_branch_slot_reader(operation);
            diagnostic.require(reader.device.has_value(),"signed_pair_reader",static_cast<unsigned>(reader.error));
            if(job5_pair_recheck){
                const auto error=slots[i]->check_config_branch_reader(operation,true);
                diagnostic.require(error==Error::none,"manager_registry_reader_v3",static_cast<unsigned>(error));
            }
            final_pair[i]=inspect_slot_identity(*slots[i],*slot_references[i],*reader.device);
            devices[i]={final_pair[i].slot,final_pair[i].device};
        }
        require_inspect_pair(diagnostic,initial_pair,final_pair,operation,deadline);
        diagnostic.checking("boot_capture");
        const auto live_boot=current_boot();
        diagnostic.checking("signed_pair_devices");
        const auto boot_error=live_boot->check_slot_devices(devices,operation);
        diagnostic.require(boot_error==Error::none,"signed_pair_devices",static_cast<unsigned>(boot_error));
        check_pin(diagnostic,fresh.pair,"signed_pair");
        diagnostic.require(operation.live()&&launch::SteadyClock::now()<deadline,"signed_pair_window",
            static_cast<unsigned>(Error::window_closed));
    };
    const auto recheck=[&](bool check_pair_at_end=true) {
        RecheckDiagnostic diagnostic(operation,started,deadline);
        check_inputs(diagnostic);
        if(!reobserve_pair){check_pin(diagnostic,paired.pair,"signed_pair");}
        diagnostic.require(operation.live(),"window");
        if(manager_pin){diagnostic.checking("manager_registry");manager_pin->check(operation);}
        if(installed){diagnostic.checking("installed_archives");installed->check(operation);}
        if(reobserve_pair){
            if(check_pair_at_end){check_fresh_pair(diagnostic);}
            return;
        }
        diagnostic.checking("boot_capture");
        const auto live_boot=current_boot();
        diagnostic.checking("boot_proof");
        const auto boot_error=live_boot->check(operation);
        diagnostic.require(boot_error==Error::none,"boot_proof",static_cast<unsigned>(boot_error),"COW retention final boot proof");
    };
    recheck();
    if(lineage_checkpoint&&!rolling_inspect){lineage_checkpoint->check(operation);}
    if (action==CheckpointAction::inspect) { return result; }

    const bool reclaim=action==CheckpointAction::reclaim;
    bool reclamation_verified{};
    if(reclaim&&retirement&&history&&journal&&installed&&result.at("manager_registry_checked")==true&&
        std::ranges::all_of(result.at("manager_reclamation_blockers"),[&](const auto& blocker){
            return !retirement->reservations.empty()&&blocker=="manager_registry_rollover_staging";
        })&&archive_inventory_reclaimable(installed->report(),*retirement)){
        auto kept_records=records;
        auto kept_ledgers=ledgers;
        std::erase_if(kept_records.jobs,[&](const auto& row) {
            return std::ranges::find(retirement->reservations,row.reservation_id,&lineage::RetiredReservation::record_id)!=
                retirement->reservations.end();
        });
        std::erase_if(kept_ledgers.jobs,[&](const auto& row) {
            return std::ranges::find(retirement->reservations,row.reservation_id,&lineage::RetiredReservation::metadata_id)!=
                retirement->reservations.end();
        });
        const auto kept=summarize(metadata,nor,kept_ledgers,kept_records,measured,journal,job.generic_count);
        reclamation_verified=std::ranges::all_of(kept.at("new_reservation_blockers"),[](const auto& blocker) {
            return blocker=="metadata_quota"||blocker=="record_quota"||blocker=="journal_quota";
        });
    }
    need((reclaim?reclamation_verified:retention_verified) && lineage_checkpoint && publication &&
         metadata.phase==update::RootConfigPublicationPhase::complete,
        "COW checkpoint retention evidence unresolved");
    const auto expected=lineage_checkpoint->head();
    const bool already_committed=expected && expected->sha256==publication->sha256;
    need(!reclaim||already_committed,"COW reclamation requires the exact committed checkpoint");
    if (!already_committed) {
        need(proposal && boot_effect_record::sha(lineage::encode(*proposal))==publication->sha256,
            "COW checkpoint publication differs from the measured proposal");
    }
    const bool rolling_health=!health_windows.empty();
    const auto& checkpoint=lineage_checkpoint->checkpoint();
    const bool factory_rolling=rolling_health && !rolling_lineage && (already_committed ?
        checkpoint->format_version==2 && checkpoint->revision==1 && checkpoint->generation==0 && retirement &&
            factory_rolling_scope(*metadata.context,*retirement) :
        !expected && proposal->revision==1 && proposal->generation==0 && !proposal->health_checkpoint &&
            proposal->retirement && factory_rolling_scope(*metadata.context,*proposal->retirement));
    const bool job5_rolling=job5_pair_recheck && checkpoint && (already_committed ?
        rolling_lineage && checkpoint->revision==2 && checkpoint->generation==2 && retirement &&
            job5_rolling_scope(nor,*retirement) :
        !rolling_lineage && checkpoint->format_version==2 && checkpoint->revision==1 && checkpoint->generation==0 &&
            retirement && !retirement_pending(*retirement,records,ledgers,installed->report()) &&
            proposal->revision==2 && proposal->generation==2 && proposal->health_checkpoint &&
            proposal->retirement && job5_rolling_scope(nor,*proposal->retirement));
    need((!rolling_health&&!rolling_lineage)||factory_rolling||job5_rolling,
        "rolling health retirement requires the lineage reader rollout");

    namespace install_journal=rauc_install_journal;
    namespace install=rauc_install_support;
    namespace readers=root_journal_readers;
    const auto snapshot=[&](const std::shared_ptr<rauc_journal_slots::Retained>& source) {
        const install_journal::Journal owner(directory.get(),lease.get(),install_journal::DisarmPolicy::required,0,0,{},
            install_journal::FallbackPolicy::supported,source);
        return owner.snapshot();
    };
    const auto confirmed=snapshot(history);
    const auto roles=install::roles(boot.boot->facts().current_bootname);
    const auto boot_id=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
    need(confirmed.latest && confirmed.latest_activation && confirmed.latest_good && !confirmed.fallback_pending && roles &&
         confirmed.latest->intent.generation==confirmed.latest_good->value.generation &&
         rauc_install_guard::boot_matches(boot.boot->facts(),*roles,boot_id) &&
         rauc_last_good_record::matches_boot(confirmed.latest_good->value,boot_id,roles->running,rauc_install_nor::stamp(sector,*roles)),
         "COW checkpoint running last-good proof");
    const auto& intent=confirmed.latest->intent;
    const auto& good=confirmed.latest_good->value;
    if(job5_rolling){
        need(intent.generation==4 && intent.target==rauc_install_record::Slot::a &&
            roles->running==intent.target,"COW rollover requires confirmed A4 running");
    }
    const auto& record_rows=result.at("record_jobs");
    const auto row=std::ranges::find_if(record_rows,[&](const auto& value) {
        return value.at("generation")==intent.generation && value.at("job")==intent.job;
    });
    need(row!=record_rows.end() && row->at("metadata_reservation_id").is_string(),"COW checkpoint terminal job pairing");
    const auto metadata_id=row->at("metadata_reservation_id").get<std::string>();
    const auto record_id=row->at("reservation_id").get<std::string>();
    const auto committed_job=job.publisher->read_committed_job(metadata_id,work);
    need(committed_job && committed_job->target.install_generation==intent.generation &&
         committed_job->target.job_id==intent.job,"COW checkpoint committed terminal job");

    const auto ledger_row=[&](std::string_view id)->const update::RootConfigJobInventoryRow& {
        const auto row=std::ranges::find(ledgers.jobs,id,&update::RootConfigJobInventoryRow::reservation_id);
        need(row!=ledgers.jobs.end(),"COW factory checkpoint pinned metadata job");
        return *row;
    };
    const update::RootConfigJobInventoryRow* retained_job=nullptr;
    std::vector<std::shared_ptr<const native::PinnedConfiguration>> boot_inputs;
    for (const auto& slot:nor.slots) {
        const auto policy=publication->boot_policies.find(slot.id);
        need(policy!=publication->boot_policies.end(),"COW checkpoint missing retained slot policy");
        const auto health=launch::pin_policy(policy->second,operation);
        const auto settings=rolling_health ? launch::read_policy(health->bytes(),"sbk.edge.qemu.health-window-owner",
            {"format","version","catalog","plan_path","metadata","records","installed_trust","health_window_root","identity","mount_namespace"},{},2) :
            launch::read_policy(health->bytes(),"sbk.edge.qemu.health-owner",{"format","version","catalog","identity","cow_job"},{},6);
        auto policy_job=committed_job;
        Json plan_path;
        if(rolling_health){
            const auto selected_slot=std::ranges::find(metadata.context->slots,slot.id,&storage::ConfigInstalledSlot::slot);
            need(selected_slot!=metadata.context->slots.end() && selected_slot->job_id && selected_slot->operation_id,
                "COW factory checkpoint selected slot lineage");
            const auto selected_record=std::ranges::find_if(record_rows,[&](const auto& value) {
                return value.at("generation")==selected_slot->generation && value.at("job")==*selected_slot->job_id &&
                    value.at("boot_slot")==slot.id && value.at("journal_lineage")==true;
            });
            need(selected_record!=record_rows.end() && selected_record->at("metadata_reservation_id").is_string(),
                "COW factory checkpoint selected record pairing");
            const auto selected_metadata_id=selected_record->at("metadata_reservation_id").get<std::string>();
            const auto selected_record_id=selected_record->at("reservation_id").get<std::string>();
            if(retirement_pair_recheck&&selected_metadata_id!=metadata_id){
                retained_job=&ledger_row(selected_metadata_id);
                policy_job=job.publisher->read_retained_predecessor_job(ledger_row(metadata_id),*retained_job,work);
            }else{
                policy_job=job.publisher->read_committed_job(selected_metadata_id,work);
            }
            need(policy_job && matches_retained_slot_job(*policy_job,*selected_slot,metadata.selection->selections()),
                "COW factory checkpoint committed slot job");
            require_factory_health_inputs(settings,config.at("metadata"),config.at("records"),selected_metadata_id,
                selected_record_id,health_windows,job5_rolling);
            boot_inputs.push_back(launch::pin_policy(launch::development::root_branch_path(settings.at("installed_trust")),operation));
            plan_path=settings.at("plan_path");
        }else{
            plan_path=require_checkpoint_health_inputs(settings,config.at("metadata"),config.at("records"),metadata_id,record_id);
        }
        launch::record::exact(settings.at("identity"),{"uid","gid"});
        const auto catalog=launch::development::parse_storage_catalog_settings(settings.at("catalog").dump());
        need(catalog && catalog->metadata.schema_version==3 && catalog->startup && catalog->startup->supervisor &&
             launch::record::integer(settings.at("identity").at("uid"),INT32_MAX)>0 &&
             launch::record::integer(settings.at("identity").at("gid"),INT32_MAX)>0,"COW checkpoint health startup policy");
        auto plan=launch::development::read_root_branch_plan(plan_path,operation);
        launch::require_plan_binding(plan.plan,policy_job->target);
        boot_inputs.push_back(health);
        boot_inputs.push_back(std::move(plan.input));
    }
    const auto source=install::identity(roles->source()),target=install::identity(roles->target());
    need(install::matches_root(boot.boot->facts(),nor,*roles,source,target) &&
         install::device_hash(roles->source().device,intent.image_bytes)==good.source_sha256 &&
         install::device_hash(roles->target().device,intent.image_bytes)==good.other_sha256,"COW checkpoint retained raw slot identities");
    const bool running_a=roles->running==rauc_install_record::Slot::a;
    const Json installed_hashes{{"active_sha256",running_a?good.source_sha256:good.other_sha256},
        {"candidate_sha256",running_a?good.other_sha256:good.source_sha256}};
    const root_reader_source::SlotPair slot_readers(boot.boot->facts().current_bootname,installed_hashes,
        std::string(rauc_install_record::slot_name(intent.target)));
    const auto required_format=job5_rolling?3U:(already_committed&&!checkpoint->retirement?1U:2U);
    need(slot_readers.lineage_checkpoint_supported(required_format) && (!rolling_health || slot_readers.health_window_supported()) &&
        readers::assess(slot_readers.supports(),journal->facts).decision==readers::Decision::compatible &&
        readers::generation_readers_compatible(slot_readers.current_install_support(),slot_readers.other_install_support(),journal->install),
        "COW checkpoint reader floor on both retained slots");
    const bool manager_rollover=required_format>=2&&
        (already_committed?lineage_checkpoint->checkpoint()->generation:proposal->generation)>0;
    const auto check_manager_readers=[&]{
        if (manager_rollover&&!job5_rolling) {
            need(paired.pair->current().check_config_branch_reader(operation,true)==Error::none&&
                 paired.pair->fallback().check_config_branch_reader(operation,true)==Error::none,
                 "COW checkpoint Manager registry v3 reader floor on both retained slots");
        }
    };
    std::shared_ptr<rauc_journal_slots::Retained> rolling_source;
    std::optional<rauc_record_publication::Records> rolling_records;
    std::optional<decltype(rauc_journal_slots::Retained::RetirementHistory::rolling)> rollover_heads;
    if(factory_rolling){
        // The first retirement has no journal prefix. Pin the full rolling suffix independently of the writable lineage head.
        rolling_records=history->logical_records();
        (void)history->retirement_history(operation);
        history.reset();
        rolling_source=rauc_journal_slots::Retained::open(*job.records,{},directory.get(),lease.get(),
            {deadline,work.stop,admitted,&operation},0,0,{},health_windows,rauc_journal_slots::Retained::Capture::retirement_history);
        auto exact=snapshot(rolling_source);
        need(rolling_source->logical_records()==*rolling_records && exact.latest_good &&
            exact.latest_good->bytes==confirmed.latest_good->bytes,"COW factory checkpoint rolling suffix changed");
    }else if(job5_rolling){
        rolling_records=history->logical_records();
        const auto& audit=history->retirement_history(operation);
        need(audit && audit->rolling.size()==(already_committed?2U:4U) &&
            audit->rolling.contains(3) && audit->rolling.contains(4) &&
            (already_committed||(audit->rolling.contains(1)&&audit->rolling.contains(2))),
            "COW rollover requires the exact rolling generations");
        rollover_heads=audit->rolling;
    }
    unsigned pair_cut_reports{};
    const auto recheck_publication=[&] {
        recheck(!retirement_pair_recheck);
        if(rolling_source){(void)rolling_source->retirement_history(operation);}
        if(rollover_heads){
            for(const auto& [generation,head]:*rollover_heads){
                const auto& frontier=head->frontier(operation);
                need(frontier.payload().generation==generation,"COW rollover frontier changed");
                if(!already_committed&&generation==proposal->generation){
                    need(proposal->health_checkpoint==rauc_health_checkpoint::encode(frontier.payload()),
                        "COW rollover predecessor bytes changed");
                }
            }
        }
        if(retained_job){
            const auto observed=job.publisher->read_retained_predecessor_job(ledger_row(metadata_id),*retained_job,work);
            need(observed && observed==retained_job->request,"COW factory checkpoint retained job lineage changed");
        }
        for (const auto& input:boot_inputs) { need(input->check(operation)==Error::none,"COW checkpoint retained boot input changed"); }
        slot_readers.check();
        check_manager_readers();
        if (!already_committed) {
            const auto current_records=job.records->inspect_inventory(work);
            const auto current_ledgers=job.publisher->inspect_jobs(work);
            need(current_records.ok() && current_ledgers.outcome==storage::StoreOutcome::loaded &&
                 reservation_retention_bindings(current_records,current_ledgers,record_rows,proposal->generation)==
                 proposal->retirement->reservations,"COW checkpoint reservation evidence changed");
        }
        if(retirement_pair_recheck){
            RecheckDiagnostic diagnostic(operation,started,deadline);
            const auto pair_started=launch::SteadyClock::now();
            check_fresh_pair(diagnostic);
            if(factory_pair_recheck&&pair_cut_reports++<24U){
                const auto duration=std::chrono::duration_cast<std::chrono::microseconds>(launch::SteadyClock::now()-pair_started);
                (void)std::fprintf(stderr,"COW factory checkpoint pair cut=%u duration_us=%lld\n",
                    pair_cut_reports,static_cast<long long>(duration.count()));
            }
        }
    };
    recheck_publication();
    lineage_checkpoint->check(operation);
    history.reset();
    need(lineage_checkpoint.use_count()==1,"COW checkpoint earlier replay still uses the reader");
    if (!already_committed && action==CheckpointAction::prepare) {
        lineage::Writer::prepare_capacity(*lineage_checkpoint,expected,operation);
        recheck_publication();
        return {{"event","config_lineage_checkpoint_prepared"},{"generation",proposal->generation},
            {"sha256",publication->sha256},{"production_admission",false}};
    }
    const auto commit=[&] {
        if(job5_rolling){
            if(already_committed){
                return lineage::Writer::confirm_rolling_retirement(*lineage_checkpoint,publication->sha256,operation);
            }
            const auto& frontier=rollover_heads->at(2)->frontier(operation);
            return lineage::Writer::publish_rolling_retirement(*lineage_checkpoint,*expected,*proposal,frontier,
                operation,recheck_publication);
        }
        if(already_committed){return lineage::Writer::confirm(*lineage_checkpoint,publication->sha256,operation);}
        return lineage::Writer::publish(*lineage_checkpoint,expected,*proposal,operation,[&](lineage::CommitStep step) {
            if (factory_rolling || step==lineage::CommitStep::head_staged) { recheck_publication(); }
        });
    };
    const auto committed=commit();
    if(reclaim){
        if(manager_rollover&&!retirement->reservations.empty()){
            need(manager_pin&&manager_startup,"COW Manager rollover requires protected startup");
            const auto& slots=metadata.selection->selections().slots;
            const auto active=std::ranges::find(slots,boot.boot->facts().current_slot,&storage::ConfigBranchSlotSelection::slot);
            need(active!=slots.end(),"COW Manager rollover current branch");
            std::vector<std::string> retired_jobs;
            for(const auto& row:retirement->reservations){retired_jobs.push_back(row.job);}
            lineage_checkpoint->check(operation);
            const auto old_revision=manager_pin->state().revision;
            const auto old_sha=manager_pin->sha256();
            manager_pin.reset();
            rauc_config_manager_rollover::run(*manager_startup,*metadata.selection,*active,old_revision,old_sha,
                committed.head.sha256,retired_jobs,work);
            manager_pin=std::make_unique<manager_registry::RegistryPin>(manager_startup->registry,manager_startup->owner,operation);
            const auto& rolled=manager_pin->state();
            need(!manager_pin->staged_entries()&&rolled.format_version==3&&rolled.rollover&&
                rolled.rollover->checkpoint_sha256==committed.head.sha256&&rolled.rollover->pending.empty()&&
                std::ranges::all_of(slots,[&](const auto& slot){return manager_registry::branch_matches(rolled,slot);}),
                "COW Manager rollover readback");
            recheck_publication();
        }
        // Release historical archive pins while keeping the authenticated
        // current/fallback pair and all Root maintenance leases.
        installed.reset();
        const auto guard=[&] {
            recheck_publication();
            lineage_checkpoint->check(operation);
        };
        for(const auto& row:retirement->reservations){
            guard();
            need(job.records->reclaim_retired({row.record_id,row.records},work).ok(),"COW checkpoint reclaim record");
            guard();
            need(job.publisher->reclaim_retired({row.metadata_id,row.job,row.generation,row.metadata},work).outcome==
                storage::StoreOutcome::loaded,"COW checkpoint reclaim metadata");
        }
        for(const auto& row:retirement->archives){
            rauc_config_archive_reclamation::reclaim(trust.bootstrap->settings(),*metadata.context,row,operation,guard);
        }
        guard();
        const auto after_records=job.records->inspect_inventory(work);
        const auto after_ledgers=job.publisher->inspect_jobs(work);
        need(after_records.ok()&&after_ledgers.outcome==storage::StoreOutcome::loaded,"COW reclaimed inventory");
        installed.emplace(trust.bootstrap->settings(),selected,after_ledgers,after_records,nor,operation);
        need(archive_inventory_ready(installed->report())&&
             !retirement_pending(*retirement,after_records,after_ledgers,installed->report()),
            "COW checkpoint reclamation incomplete");
        if(rolling_health){
            need(installed->report().at("blockers").empty(),"COW rolling checkpoint archive quota still blocked");
        }
        if(job5_rolling){
            const auto quotas=summarize(metadata,nor,after_ledgers,after_records,measured,journal,job.generic_count);
            need(quotas.at("new_reservation_blockers").empty(),"COW rollover reservation quota still blocked");
        }
    }
    if(rolling_source){(void)rolling_source->retirement_history(operation);rolling_source.reset();}
    constexpr std::array suffix_generations{3U,4U};
    std::array<std::optional<RollingSuffixReopenPin>,suffix_generations.size()> suffix_pins;
    if(job5_rolling){
        for(std::size_t i=0;i<suffix_generations.size();++i){
            const auto generation=suffix_generations[i];
            const auto stored=std::ranges::find_if(record_rows,[generation](const auto& entry){
                return entry.at("generation")==generation;
            });
            need(stored!=record_rows.end(),"COW rollover suffix reservation missing");
            const auto id=stored->at("reservation_id").get<std::string>();
            suffix_pins[i].emplace(health_windows.at(id),rollover_heads->at(generation),operation);
        }
    }
    const auto reopened=rauc_journal_slots::Retained::open(*job.records,{},directory.get(),lease.get(),
        {deadline,work.stop,admitted,&operation},0,0,lineage_checkpoint,health_windows,
        rolling_health?rauc_journal_slots::Retained::Capture::retirement_history:rauc_journal_slots::Retained::Capture::current_history);
    const auto replayed=snapshot(reopened);
    need(replayed.latest_good && replayed.latest_good->bytes==confirmed.latest_good->bytes && !replayed.fallback_pending,
        "COW checkpoint suffix did not reopen at the same last-good");
    if(rolling_records){
        const auto& suffix=reopened->retirement_history(operation);
        need(reopened->logical_records()==*rolling_records,"COW rolling checkpoint journal suffix changed");
        if(job5_rolling){
            need(suffix&&suffix->rolling.size()==suffix_generations.size(),"COW rollover reopened the wrong number of rolling generations");
            for(std::size_t i=0;i<suffix_generations.size();++i){
                const auto generation=suffix_generations[i];
                const auto row=suffix->rolling.find(generation);
                need(row!=suffix->rolling.end(),"COW rollover reopened the wrong rolling generation");
                suffix_pins[i]->verify(*row->second,operation);
                rollover_heads->at(generation)=row->second;
            }
        }
    }
    recheck_publication();
    if(reclaim){
        return {{"event","config_lineage_checkpoint_reclaimed"},{"revision",committed.head.revision},{"sha256",committed.head.sha256},
            {"reservations",retirement->reservations.size()},{"archives",retirement->archives.size()},
            {"manager_registry_rollover",manager_rollover&&!retirement->reservations.empty()},{"production_admission",false}};
    }
    return {{"event","config_lineage_checkpoint_published"},{"revision",committed.head.revision},{"sha256",committed.head.sha256},
        {"changed",committed.changed},{"production_admission",false}};
}
} // namespace sbk::edge::rauc_config_retention
