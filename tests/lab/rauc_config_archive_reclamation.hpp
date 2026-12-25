#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_lineage_retirement.hpp"

namespace sbk::edge::rauc_config_archive_reclamation {
using namespace boot_effect_lab;
namespace native=platform::linux;
namespace development=update::development;
using rauc_lineage_checkpoint::RetiredArchive;
inline constexpr std::string_view retiring_suffix=".retiring";

inline storage::ConfigInstalledSlot lineage(const RetiredArchive& entry) {
    const auto id=[](const std::string& value) -> std::optional<std::string> {
        return value.empty()?std::nullopt:std::optional{value};
    };
    return {entry.slot,entry.manifest_sha256,entry.generation,id(entry.operation),id(entry.job)};
}

inline const platform::FileEntry* entry(const platform::FileEntries& listed,std::string_view name) {
    const auto found=std::ranges::find(listed.entries,name,&platform::FileEntry::name);
    return found==listed.entries.end()?nullptr:&*found;
}

inline platform::FileEntries bound_root(platform::DurableFiles& files,platform::FileNodeId root,platform::FileNodeId lock) {
    constexpr std::size_t maximum_entries=64;
    const auto current=files.root_identity();
    auto listed=files.list("",maximum_entries);
    const auto* owner=entry(listed,"owner.lock");
    need(current.ok()&&current.identity==root&&listed.ok()&&owner&&!owner->directory&&!owner->bytes&&
        owner->identity==lock,"retiring installed archive parent changed");
    return listed;
}

inline void reclaim(const development::InstalledSlotPaths& paths,native::StagingLimits limits,const RetiredArchive& expected,
        platform::DurableFiles& refs,platform::DurableFiles& archives,const update::UpdateWindow& window,
        const std::function<void()>& recheck={}) {
    const auto id=development::parse_installed_request("installed-catalog "+expected.bundle_job+" "+
        expected.bundle_sha256+" "+std::to_string(expected.bundle_bytes));
    need(id.has_value(),"retiring installed bundle identity");
    const auto leaf=paths.stage_root.filename().string();
    const auto detached=leaf+std::string(retiring_suffix);
    const auto archive_nodes=native::StagedArtifactNodes{expected.archive,expected.archive_lock,expected.bundle};
    const auto guard=[&] {
        need(window.live(),"retiring installed archive window");
        if(recheck){recheck();}
    };
    const auto reference_present=[&] {
        const auto listed=bound_root(refs,expected.references,expected.references_lock);
        need(!entry(listed,paths.record.path+".pending")&&!entry(listed,paths.record.path+".pending.tmp"),
            "retiring installed reference has a draft");
        const auto* found=entry(listed,paths.record.path);
        if(!found){return false;}
        const auto bytes=refs.read(paths.record.path,update::deployment_document_max_bytes);
        const auto current=bound_root(refs,expected.references,expected.references_lock);
        const auto* named=entry(current,paths.record.path);
        need(!found->directory&&found->identity==expected.reference&&bytes.ok()&&
            boot_effect_record::sha(bytes.bytes)==expected.reference_sha256&&named&&*named==*found&&
            !entry(current,paths.record.path+".pending")&&!entry(current,paths.record.path+".pending.tmp"),
            "retiring installed reference changed");
        return true;
    };
    guard();
    const bool reference=reference_present();
    auto listed=bound_root(archives,expected.archives,expected.archives_lock);
    const auto* original=entry(listed,leaf);
    const auto* prior=entry(listed,detached);
    need((!original&&!prior)||(reference&&!(original&&prior)),"retiring archive/reference order");
    if(original){
        need(original->directory&&original->identity==expected.archive,"retiring archive directory changed");
        auto stage=native::open_artifact_staging(paths.stage_root,limits,{},native::StagingAccess::existing_owner);
        guard();
        need(stage.store&&stage.store->reclaim_retired(*id,archive_nodes,window)==native::StagingError::none,
            "retiring archive payload could not be reclaimed");
        auto remaining=archives.list(leaf,1);
        const auto* lock=entry(remaining,"owner.lock");
        need(remaining.ok()&&remaining.entries.size()==1&&lock&&lock->identity==expected.archive_lock,
            "retiring archive staging root changed");
        guard();
        need(archives.publish_directory(leaf,detached).ok(),"detaching installed archive directory");
        listed=bound_root(archives,expected.archives,expected.archives_lock);
        need(!entry(listed,leaf)&&entry(listed,detached),"detached installed archive disappeared");
    }
    if(const auto* staged=entry(listed,detached)){
        need(staged->directory&&staged->identity==expected.archive&&archives.sync_directory("").ok(),
            "retiring archive detachment durability");
        const auto remaining=archives.list(detached,1);
        need(remaining.ok(),"retiring archive namespace");
        if(!remaining.entries.empty()){
            const auto* lock=entry(remaining,"owner.lock");
            need(lock&&!lock->directory&&!lock->bytes&&lock->identity==expected.archive_lock,
                "retiring archive lock changed");
            auto locked=archives.open_root(detached,platform::FileRootMode::existing);
            need(locked.ok()&&locked.files,"retiring archive lock unavailable");
            const auto directory=locked.files->root_identity();
            const auto confirmed=locked.files->list("",1);
            need(directory.ok()&&directory.identity==expected.archive&&confirmed.ok()&&confirmed.entries==remaining.entries,
                "retiring archive changed after locking");
            guard();
            need(archives.remove_file(detached+"/owner.lock").ok(),"removing retired archive lock");
        }
        const auto current=bound_root(archives,expected.archives,expected.archives_lock);
        const auto* named=entry(current,detached);
        need(!entry(current,leaf)&&named&&named->identity==expected.archive&&archives.sync_directory(detached).ok(),
            "retiring archive empty directory changed");
        guard();
        need(archives.remove_directory(detached).ok(),"removing retired archive directory");
    }
    need(archives.sync_directory("").ok(),"retiring archive parent durability");
    const auto finished=bound_root(archives,expected.archives,expected.archives_lock);
    need(!entry(finished,leaf)&&!entry(finished,detached),"retiring archive still present");
    if(reference_present()){
        guard();
        need(refs.remove_file(paths.record.path).ok(),"removing retired installed reference");
    }
    need(refs.sync_directory("").ok()&&!reference_present(),"retiring reference parent durability");
}

inline void reclaim(const development::InstalledTrustSettings& trust,const storage::ConfigInstallContext& kept,
        const RetiredArchive& expected,const update::UpdateWindow& window,const std::function<void()>& recheck) {
    need(kept.slots.size()==2&&std::ranges::all_of(kept.slots,[&](const auto& slot) {
        return slot.generation>expected.generation;
    }),"retiring archive is still selected");
    const auto paths=development::installed_slot_paths(trust,lineage(expected));
    need(paths.has_value(),"retiring archive installed slot path");
    auto refs=rauc_config_branch_writer::open_files(paths->record.root);
    auto archives=rauc_config_branch_writer::open_files(paths->stage_root.parent_path());
    reclaim(*paths,trust.staging,expected,*refs,*archives,window,recheck);
}

inline bool completed(const development::InstalledTrustSettings& trust,const RetiredArchive& expected) {
    const auto paths=development::installed_slot_paths(trust,lineage(expected));
    need(paths.has_value(),"retiring archive installed slot path");
    const auto refs=rauc_config_branch_writer::open_files(paths->record.root);
    const auto archives=rauc_config_branch_writer::open_files(paths->stage_root.parent_path());
    const auto references=bound_root(*refs,expected.references,expected.references_lock);
    const auto staged=bound_root(*archives,expected.archives,expected.archives_lock);
    const auto name=paths->stage_root.filename().string();
    return !entry(references,paths->record.path)&&!entry(references,paths->record.path+".pending")&&
        !entry(references,paths->record.path+".pending.tmp")&&!entry(staged,name)&&
        !entry(staged,name+std::string(retiring_suffix))&&archives->sync_directory("").ok()&&refs->sync_directory("").ok();
}
} // namespace sbk::edge::rauc_config_archive_reclamation
