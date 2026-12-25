#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_config_archive_reclamation.hpp"
#include <charconv>
#include <map>
#include <set>
#include <span>

namespace sbk::edge::rauc_config_retained_slots {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace development = update::development;

struct SelectedArchive {
    storage::ConfigInstalledSlot lineage;
    update::Digest record_sha256;
    std::shared_ptr<const native::StagedArtifact> artifact;
};

struct EntryKey {
    std::uint64_t generation{};
    std::string_view manifest;
};

inline std::optional<EntryKey> parse_leaf(std::string_view leaf, std::string_view slot) {
    if (!leaf.starts_with(slot)) { return {}; }
    leaf.remove_prefix(slot.size());
    if (!leaf.starts_with("-g")) { return {}; }
    leaf.remove_prefix(2);
    const auto split = leaf.find('-');
    if (split == leaf.npos || split == 0 || (split > 1 && leaf.front() == '0')) { return {}; }
    std::uint64_t generation{};
    const auto end = leaf.data() + split;
    const auto parsed = std::from_chars(leaf.data(), end, generation);
    const auto manifest = leaf.substr(split + 1);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !boot_effect_record::hex(manifest, 64)) { return {}; }
    return EntryKey{generation, manifest};
}

inline Json node(const platform::FileNodeId& identity) {
    return {{"device", identity.device}, {"inode", identity.inode}};
}

class Inventory final {
public:
    Inventory(const development::InstalledTrustSettings& trust, std::span<const SelectedArchive> selected,
              const update::RootConfigJobInventory& metadata, const update::RootJobRecordInventory& records,
              const native::NorBootPolicy& nor, const update::UpdateWindow& window,
              std::span<const rauc_lineage_checkpoint::RetiredArchive> committed_retirements={}) {
        need(trust.slots.has_value(), "retained installed slot inventory requires v2");
        auto slots = Json::array();
        auto blockers = Json::array();
        std::size_t unknown_references{};
        for (const auto& slot : *trust.slots) {
            auto& references = open(slot.record_root);
            auto& archives = open(slot.retained_stage_root);
            const auto archive_count = archives.entries.size() - 1;
            const auto limit = development::retained_installed_archives_per_slot;
            const auto bootname = rauc_config_branch_writer::bootname(nor, slot.slot);
            std::map<std::string, Row> rows;
            std::size_t unresolved_archives{};
            for (const auto& entry : archives.entries) {
                if (entry.name == "owner.lock") { continue; }
                auto leaf=std::string_view(entry.name);
                const auto suffix=rauc_config_archive_reclamation::retiring_suffix;
                const bool retiring=leaf.ends_with(suffix);
                if(retiring){leaf.remove_suffix(suffix.size());}
                const auto key=parse_leaf(leaf,slot.slot);
                if(entry.directory&&key&&(!retiring||std::ranges::any_of(committed_retirements,[&](const auto& planned){
                    return planned.slot==slot.slot&&planned.generation==key->generation&&planned.manifest_sha256==key->manifest&&
                        planned.archive==entry.identity&&planned.archives==archives.root&&planned.archives_lock==archives.owner;
                }))){
                    auto& row=rows[std::string(leaf)];
                    need(!row.archive,"retained installed archive has two names");
                    row.archive=&entry;
                }else{++unresolved_archives;}
            }
            for (const auto& entry : references.entries) {
                if (entry.name == "owner.lock") { continue; }
                const auto leaf = reference_leaf(entry.name);
                if (entry.directory || !parse_leaf(leaf, slot.slot)) { continue; }
                matched_references_.emplace(slot.record_root, entry.name);
                auto& row = rows[std::string(leaf)];
                if (entry.name.ends_with(".json.pending.tmp")) { row.temporary = &entry; }
                else if (entry.name.ends_with(".json.pending")) { row.draft = &entry; }
                else { row.record = &entry; }
            }
            if (archive_count >= limit) { blockers.push_back({{"slot", slot.slot}, {"reason", "archive_quota"}}); }
            if (unresolved_archives) {
                complete_ = false;
                blockers.push_back({{"slot", slot.slot}, {"reason", "unknown_archive_entry"}});
            }
            const auto expected = std::ranges::find(selected, slot.slot, [](const auto& item) -> const std::string& { return item.lineage.slot; });
            auto entries = Json::array();
            std::size_t selected_verified{};
            for (const auto& [leaf, row] : rows) {
                need(window.live(), "retained installed inventory window");
                auto observed = inspect(trust, slot, leaf, row, expected == selected.end() ? nullptr : &*expected,
                    metadata, records, bootname, archive_count <= limit, window);
                if (observed.at("selected_verified") == true) { ++selected_verified; }
                if (observed.at("retention_reason") == "unresolved" || observed.at("retention_reason") == "pending") {
                    complete_ = false;
                    blockers.push_back({{"slot", slot.slot}, {"reason", "archive_recovery"}, {"leaf", leaf}});
                }
                entries.push_back(std::move(observed));
            }
            if (selected_verified != 1) {
                complete_ = false;
                blockers.push_back({{"slot", slot.slot}, {"reason", "selected_archive_unverified"}});
            }
            slots.push_back({{"slot", slot.slot}, {"archive_quota", limit}, {"archive_entries", archive_count},
                {"unknown_archive_entries", unresolved_archives}, {"archives", std::move(entries)},
                {"reference_root", references.identity()}, {"archive_root", archives.identity()}});
        }
        std::set<std::filesystem::path> visited;
        for (const auto& slot : *trust.slots) {
            if (!visited.insert(slot.record_root).second) { continue; }
            for (const auto& entry : roots_.at(slot.record_root).entries) {
                if (entry.name != "owner.lock" && !matched_references_.contains({slot.record_root, entry.name})) { ++unknown_references; }
            }
        }
        if (unknown_references) {
            complete_ = false;
            blockers.push_back({{"reason", "unknown_reference_entry"}});
        }
        report_ = {{"slots", std::move(slots)}, {"unknown_reference_entries", unknown_references},
            {"blockers", std::move(blockers)}};
    }

    [[nodiscard]] const Json& report() const noexcept { return report_; }

    // Used only by the B8 observation under Root's global owner lease. Acquire
    // the real candidate staging lock too. A resident draft, incoming file,
    // artifact or unknown entry stays charged, even if it appears unrelated.
    [[nodiscard]] bool pin_unreferenced(const std::filesystem::path& candidate_stage,std::string_view job,
        std::string_view installation,std::string_view prepared,const update::UpdateWindow& window) {
        if (!complete_||!boot_effect_record::hex(job,32)||!boot_effect_record::hex(installation,32)||
            !boot_effect_record::hex(prepared,32)||std::ranges::any_of(archive_references_,[&](const auto& ref){
                return ref.job==job||ref.archive_job==job||ref.operation==installation||ref.operation==prepared;
            })||roots_.contains(candidate_stage)) { return false; }
        const auto& stage=open(candidate_stage);
        if (stage.entries.size()!=1) { return false; }
        check(window);
        return true;
    }

    void check(const update::UpdateWindow& window) const {
        for (const auto& [path, root] : roots_) {
            const auto now = root.files->root_identity();
            need(window.live() && now.ok() && now.identity == root.root &&
                 entries(*root.files) == root.entries, "retained installed inventory directory changed");
        }
        for (const auto& record : references_) {
            need(record->check(window) == native::ReleaseFilesError::none, "retained installed reference changed");
        }
        for (const auto& archive : artifacts_) {
            need(archive->check(window) == native::StagingError::none, "retained installed archive changed");
        }
        for (const auto& release : historical_releases_) {
            need(release->check(window) == native::ReleaseVerifyError::none, "retained installed signature inputs changed");
        }
        need(window.live(), "retained installed inventory window");
    }

private:
    struct Root {
        std::unique_ptr<platform::DurableFiles> files;
        platform::FileNodeId root, owner;
        std::vector<platform::FileEntry> entries;

        [[nodiscard]] Json identity() const { return {{"directory", node(root)}, {"owner_lock", node(owner)}}; }
    };
    struct Row {
        const platform::FileEntry* record{};
        const platform::FileEntry* draft{};
        const platform::FileEntry* temporary{};
        const platform::FileEntry* archive{};
    };
    struct ArchiveReference {
        std::optional<std::string> job,operation;
        std::string archive_job;
    };

    static std::vector<platform::FileEntry> entries(platform::DurableFiles& files) {
        constexpr std::size_t entry_limit = 64;
        auto result = files.list("", entry_limit);
        need(result.ok(), "retained installed inventory entries");
        std::ranges::sort(result.entries, {}, &platform::FileEntry::name);
        return std::move(result.entries);
    }

    Root& open(const std::filesystem::path& path) {
        const auto known = roots_.find(path);
        if (known != roots_.end()) { return known->second; }
        auto files = rauc_config_branch_writer::open_files(path);
        const auto root = files->root_identity();
        auto listed = entries(*files);
        const auto lock = std::ranges::find(listed, "owner.lock", &platform::FileEntry::name);
        need(root.ok() && lock != listed.end() && !lock->directory && lock->bytes == 0 &&
             lock->identity.device == root.identity.device && lock->identity.inode != 0, "retained installed inventory owner identity");
        return roots_.emplace(path, Root{std::move(files), root.identity, lock->identity, std::move(listed)}).first->second;
    }

    static std::string_view reference_leaf(std::string_view name) {
        for (const std::string_view suffix : {".json.pending.tmp", ".json.pending", ".json"}) {
            if (name.ends_with(suffix)) { return name.substr(0, name.size() - suffix.size()); }
        }
        return {};
    }

    Json inspect(const development::InstalledTrustSettings& trust, const development::InstalledSlotSettings& slot,
                 const std::string& leaf, const Row& row, const SelectedArchive* selected,
                 const update::RootConfigJobInventory& metadata, const update::RootJobRecordInventory& records,
                 std::string_view bootname, bool within_quota, const update::UpdateWindow& window) {
        const auto key = *parse_leaf(leaf, slot.slot);
        const bool pending = row.draft || row.temporary;
        const auto* entry = row.record ? row.record : row.draft;
        Json result{{"leaf", leaf}, {"generation", key.generation}, {"manifest_sha256", key.manifest},
            {"record", row.record ? node(row.record->identity) : Json(nullptr)},
            {"draft", row.draft ? node(row.draft->identity) : Json(nullptr)},
            {"temporary_draft", row.temporary ? node(row.temporary->identity) : Json(nullptr)},
            {"archive_directory", row.archive ? node(row.archive->identity) : Json(nullptr)},
            {"archive_status", row.archive ? "unverified" : "missing"}, {"record_status", entry ? "unverified" : "missing"},
            {"selected_verified", false}, {"retention_reason", pending ? "pending" : "unresolved"}};
        if (!entry || (row.record && pending)) { return result; }
        const auto input = native::read_pinned_configuration({slot.record_root, entry->name, 0}, window);
        if (!input.configuration || input.configuration->node() != entry->identity) { return result; }
        const auto parsed = update::parse_installed_reference(input.configuration->bytes());
        if (!parsed.document) { return result; }
        const auto& ref = parsed.document->reference();
        if (!ref.installed_slot || ref.slot != slot.slot || ref.installed_slot->lineage.generation != key.generation ||
            hs(ref.manifest) != key.manifest) { return result; }
        const auto& lineage = ref.installed_slot->lineage;
        const auto hex_optional = [](const auto& value) -> std::optional<std::string> {
            return value ? std::optional{hs(*value)} : std::nullopt;
        };
        const storage::ConfigInstalledSlot scope{ref.slot, hs(ref.manifest), lineage.generation,
            hex_optional(lineage.install_operation), hex_optional(lineage.job)};
        const auto paths = development::installed_slot_paths(trust, scope);
        if (!paths || paths->stage_root.filename() != leaf ||
            entry->name != paths->record.path + (row.record ? "" : ".pending")) { return result; }

        references_.push_back(input.configuration);
        const native::ArtifactIdentity expected{ref.installed_slot->archive_job, ref.bundle, ref.installed_slot->bundle_bytes};
        archive_references_.push_back({scope.job_id,scope.operation_id,hs(expected.job)});
        result["record_status"] = row.record ? "published" : "draft";
        result["record_sha256"] = hs(parsed.document->sha256());
        result["install_operation"] = scope.operation_id ? Json(*scope.operation_id) : Json(nullptr);
        result["job"] = scope.job_id ? Json(*scope.job_id) : Json(nullptr);
        result["bundle"] = {{"job", hs(expected.job)}, {"sha256", hs(expected.sha256)}, {"bytes", expected.bytes}};
        auto metadata_ids = Json::array();
        auto record_ids = Json::array();
        for (const auto& item : metadata.jobs) {
            if (!item.request) { continue; }
            const auto& target = item.request->target;
            if (target.slot == scope.slot && target.release_sha256 == scope.release_sha256 &&
                target.install_generation == scope.generation && target.install_operation_id == scope.operation_id &&
                target.job_id == scope.job_id) { metadata_ids.push_back(item.reservation_id); }
        }
        if (scope.job_id && scope.operation_id) {
            for (const auto& item : records.jobs) {
                if (item.scope && item.scope->target_slot == bootname && item.scope->release_sha256 == scope.release_sha256 &&
                    item.scope->generation == scope.generation && item.scope->job_id == *scope.job_id &&
                    item.scope->installation_operation == *scope.operation_id) { record_ids.push_back(item.reservation_id); }
            }
        }
        result["metadata_reservations"] = metadata_ids;
        result["record_reservations"] = record_ids;
        if (!row.archive) { return result; }

        std::shared_ptr<const native::StagedArtifact> artifact;
        const bool is_selected = selected && selected->lineage == scope;
        if (is_selected) {
            if (row.record && selected->record_sha256 == parsed.document->sha256() &&
                selected->artifact && selected->artifact->identity() == expected) { artifact = selected->artifact; }
        } else if (within_quota) {
            auto store = native::open_artifact_staging(paths->stage_root, trust.staging, {}, native::StagingAccess::inspect);
            if (store.error == native::StagingError::busy) { result["archive_status"] = "busy"; }
            if (store.store) { artifact = store.store->acquire(expected, window).artifact; }
        }
        const auto nodes = artifact ? artifact->nodes() : std::nullopt;
        if (!nodes || nodes->root != row.archive->identity || artifact->check(window) != native::StagingError::none) { return result; }
        if (!is_selected) {
            const auto signed_archive = native::LinuxReleaseVerifier(trust.verifier).verify(artifact, window);
            if (!signed_archive.release || signed_archive.release->document().sha256() != ref.manifest ||
                signed_archive.release->document().manifest().release_id != ref.release_id) {
                result["archive_status"] = "signature_or_manifest_mismatch";
                return result;
            }
            historical_releases_.push_back(signed_archive.release);
        }
        artifacts_.push_back(std::move(artifact));
        result["archive_status"] = "verified";
        result["archive_owner_lock"] = node(nodes->owner_lock);
        result["archive_file"] = node(nodes->artifact);
        result["selected_verified"] = is_selected;
        result["retention_reason"] = is_selected ? "selected" : pending ? "pending" :
            (!metadata_ids.empty() || !record_ids.empty()) ? "job_history" : "checkpoint_required";
        return result;
    }

    std::map<std::filesystem::path, Root> roots_;
    std::set<std::pair<std::filesystem::path, std::string>> matched_references_;
    std::vector<std::shared_ptr<const native::PinnedConfiguration>> references_;
    std::vector<std::shared_ptr<const native::StagedArtifact>> artifacts_;
    std::vector<std::shared_ptr<const native::SignatureVerifiedRelease>> historical_releases_;
    std::vector<ArchiveReference> archive_references_;
    bool complete_{true};
    Json report_;
};
}  // namespace sbk::edge::rauc_config_retained_slots
