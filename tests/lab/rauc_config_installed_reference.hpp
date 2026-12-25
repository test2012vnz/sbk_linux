#pragma once

#include "rauc_config_branch_writer.hpp"

namespace sbk::edge::rauc_config_installed_reference {
using namespace boot_effect_lab;
namespace launch=rauc_config_branch_writer;
namespace native=platform::linux;
namespace install=rauc_install_record;

inline storage::ConfigInstalledSlot target(const storage::ConfigBranchSlotSelection& slot) {
    return {slot.slot,slot.release_sha256,slot.install_generation,slot.install_operation_id,slot.job_id};
}

namespace detail {
// Called under the record owner lock after the caller has verified the device,
// receipt, archive and exact record. A restart can observe either name.
inline void commit_reference_file(platform::DurableFiles& owner,std::string_view name,
        std::string_view pending,std::string_view verified,const update::UpdateWindow& window) {
    need(window.live()&&owner.check_root().ok(),"COW installed reference owner or window changed");
    const auto existing=owner.read(name,update::deployment_document_max_bytes);
    if(existing.error==platform::FileError::missing){
        const auto draft=owner.read(pending,update::deployment_document_max_bytes);
        need(draft.ok()&&draft.bytes==verified,"COW installed reference draft changed");
        need(window.live(),"COW installed reference publication window closed");
        need(owner.replace_file(pending,name).ok(),"COW installed reference publish");
    }else{
        need(existing.ok()&&existing.bytes==verified,"COW installed reference conflicts with published record");
    }
    need(window.live()&&owner.sync_directory("").ok(),"COW installed reference publication durability");
    const auto published=owner.read(name,update::deployment_document_max_bytes);
    need(published.ok()&&published.bytes==verified&&window.live(),"COW installed reference publication changed");
}
} // namespace detail

inline void prepare(const update::development::InstalledBootstrap& trust,const storage::ConfigInstalledSlot& target,
        const native::SignatureVerifiedRelease& candidate,std::span<const update::ReleaseFileMapping> files,
        const update::UpdateWindow& window) {
    const auto paths=update::development::installed_slot_paths(trust.settings(),target);
    need(paths&&trust.check(window)==native::ReleaseFilesError::none&&candidate.check(window)==native::ReleaseVerifyError::none,
        "COW installed reference protected inputs");
    const auto& identity=candidate.artifact()->identity();
    const auto& manifest=candidate.document().manifest();
    need(target.generation&&target.operation_id&&target.job_id&&hs(identity.job)==*target.job_id&&
        hs(candidate.document().sha256())==target.release_sha256&&files.size()==manifest.components.size(),
        "COW installed reference exact candidate");
    Json components=Json::array();
    for(const auto& file:files){
        need(std::ranges::find(manifest.components,file.component,&update::ReleaseComponent::id)!=manifest.components.end(),
            "COW installed reference component mapping");
        components.push_back({{"id",file.component},{"path",file.path}});
    }
    const auto bytes=Json{{"format","sbk.edge.installed-release"},{"format_version",2},{"revision",std::to_string(target.generation)},
        {"slot",target.slot},{"release_id",manifest.release_id},{"manifest_sha256",target.release_sha256},
        {"bundle_sha256",hs(identity.sha256)},{"archive_job",hs(identity.job)},{"bundle_bytes",std::to_string(identity.bytes)},
        {"install_generation",std::to_string(target.generation)},{"install_operation_id",*target.operation_id},
        {"job_id",*target.job_id},{"components",std::move(components)}}.dump()+ '\n';
    need(update::parse_installed_reference(bytes).document!=nullptr,"COW installed reference canonical record");
    auto record=launch::open_files(paths->record.root);
    const auto published=record->read(paths->record.path,update::deployment_document_max_bytes);
    need(published.error==platform::FileError::missing,"COW install reference already published or unavailable");
    const auto pending=paths->record.path+".pending";
    const auto draft=record->read(pending,update::deployment_document_max_bytes);
    need(draft.error==platform::FileError::missing||(draft.ok()&&draft.bytes==bytes),"COW install reference changed draft");

    auto kept=update::development::retain_signed_slot_archive(trust,target,candidate,window);
    need(kept.archive&&kept.archive->check(window)&&
        candidate.check(window)==native::ReleaseVerifyError::none,"COW retained archive identity");
    if(draft.error==platform::FileError::missing){
        const auto staging=pending+".tmp";
        const auto removed=record->remove_file(staging);
        need(removed.ok()||removed.error==platform::FileError::missing,"COW reference temporary draft unsafe");
        need(record->write_new(staging,bytes).ok()&&record->replace_file(staging,pending).ok(),"COW reference draft reserve");
    }
    need(record->sync_directory("").ok()&&record->check_root().ok()&&trust.check(window)==native::ReleaseFilesError::none,
        "COW reference draft durability");
}

inline void publish(const update::development::InstalledBootstrap& trust,const storage::ConfigInstalledSlot& target,
        const install::Intent& intent,const install::Receipt& receipt,const native::NorBootPolicy& nor,const update::UpdateWindow& window,
        const rauc_config_slot_mount::MountNamespace* mount_namespace = nullptr) {
    const auto paths=update::development::installed_slot_paths(trust.settings(),target);
    need(paths&&target.generation==intent.generation&&target.job_id==intent.job&&target.operation_id==intent.job&&
        target.release_sha256==intent.release_sha256&&!receipt.recovered&&receipt.outcome==install::Readback::installed&&
        install::matches(install::encode_intent(intent),receipt)&&trust.check(window)==native::ReleaseFilesError::none,
        "COW reference clean install required");
    auto owner=launch::open_files(paths->record.root);
    const auto pending=paths->record.path+".pending";
    auto sealed=owner->read(paths->record.path,update::deployment_document_max_bytes);
    const bool already=sealed.ok();
    if(sealed.error==platform::FileError::missing){sealed=owner->read(pending,update::deployment_document_max_bytes);}
    need(sealed.ok(),"COW installed reference draft unavailable");
    const auto parsed=update::parse_installed_reference(sealed.bytes);
    need(parsed.document!=nullptr,"COW installed reference malformed draft");
    const auto& ref=parsed.document->reference();
    need(ref.installed_slot&&hs(ref.bundle)==intent.bundle_sha256&&hs(ref.installed_slot->archive_job)==intent.job&&
        ref.installed_slot->lineage==paths->binding.lineage&&ref.slot==target.slot&&ref.manifest==paths->binding.manifest,
        "COW reference draft does not match readback");
    const native::ArtifactIdentity identity{ref.installed_slot->archive_job,ref.bundle,ref.installed_slot->bundle_bytes};
    const auto& settings=trust.settings();
    const auto archive=launch::authenticate_archive(settings,paths->stage_root,identity,window);
    native::ReleaseFilesPolicy policy{paths->record,update::InstallationRole::fallback,settings.maximum_component_bytes,
        settings.maximum_total_component_bytes,settings.prepare_timeout_ms,paths->binding};
    policy.installed_slot->record_sha256=parsed.document->sha256();
    if(!already){policy.record.path=pending;}
    const auto mounted_boot=native::capture_linux_nor_boot(nor,window);
    need(mounted_boot.boot&&mounted_boot.boot->facts().current_bootname==install::slot_name(intent.source)&&
        launch::bootname(nor,target.slot)==install::slot_name(intent.target),"COW reference current and target roles");
    const auto inactive = rauc_config_slot_mount::open(settings, nor, *mounted_boot.boot, window, mount_namespace);
    const auto installed=native::verify_release_files(policy,archive,window);
    need(installed.files!=nullptr,"COW installed reference target reader");
    const auto device=installed.files->config_branch_slot_reader(window);
    const auto boot=native::capture_linux_nor_boot(nor,window);
    need(device.device&&boot.boot&&boot.boot->facts().boot==mounted_boot.boot->facts().boot&&
        boot.boot->facts().current_bootname==install::slot_name(intent.source)&&
        boot.boot->check_slot_device(target.slot,*device.device,window)==native::ReleaseFilesError::none&&
        installed.files->check(window)==native::ReleaseFilesError::none&&trust.check(window)==native::ReleaseFilesError::none,
        "COW installed reference raw target and reader");
    auto commit_window=window;
    commit_window.deadline_ms=std::min({window.deadline_ms,installed.files->valid_until_ms(),boot.boot->valid_until_ms()});
    detail::commit_reference_file(*owner,paths->record.path,pending,sealed.bytes,commit_window);
}
} // namespace sbk::edge::rauc_config_installed_reference
