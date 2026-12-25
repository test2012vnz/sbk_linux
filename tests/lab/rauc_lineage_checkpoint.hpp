#pragma once

#include "rauc_health_checkpoint.hpp"
#include "rauc_install_journal.hpp"
#include "rauc_lineage_retirement.hpp"
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/storage/config_branch_selection.hpp>
#include <sbk_edge/storage/config_install_context.hpp>
#include <algorithm>
#include <functional>
#include <limits>

namespace sbk::edge::rauc_lineage_checkpoint {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace journal = rauc_install_journal;
namespace install = rauc_install_record;
namespace record = boot_effect_record;

inline constexpr std::string_view format = "sbk.edge.qemu.lineage-checkpoint";
inline constexpr std::string_view head_format = "sbk.edge.qemu.lineage-checkpoint-head";
inline constexpr std::string_view active_file = "active.json";
inline constexpr std::string_view staged_head_file = "active.next";
inline constexpr std::array<std::string_view, 2> banks{"lineage-a.json", "lineage-b.json"};
inline constexpr std::size_t maximum_bytes = 512U * 1024U;
inline constexpr std::size_t maximum_head_bytes = 1024;
inline constexpr std::size_t maximum_witnesses = 48;

struct Payload {
    std::uint64_t revision{};
    std::uint32_t generation{};
    std::string previous_sha256, last_good_sha256, context, selection;
    rauc_record_publication::Records witnesses;
    std::optional<RetirementPlan> retirement{};
    std::optional<std::string> health_checkpoint{};
};

struct Head {
    unsigned bank{};
    std::uint64_t revision{};
    std::string sha256;
    bool operator==(const Head&) const = default;
};

inline std::string encode(const Payload& payload) {
    Json encoded{{"format", format}, {"version", payload.health_checkpoint ? 3 : (payload.retirement ? 2 : 1)},
        {"revision", payload.revision}, {"generation", payload.generation},
        {"previous_sha256", payload.previous_sha256}, {"last_good_sha256", payload.last_good_sha256},
        {"context", payload.context}, {"selection", payload.selection}};
    if (payload.health_checkpoint) {
        need(payload.retirement && payload.witnesses.empty(), "lineage rolling checkpoint requires a single predecessor proof and retirement scope");
        encoded["health_checkpoint"] = *payload.health_checkpoint;
    } else { encoded["witnesses"] = payload.witnesses; }
    if (payload.retirement) { encoded["retirement"] = encode_retirement(*payload.retirement); }
    return encoded.dump() + '\n';
}

inline std::string encode_head(const Head& value) {
    need(value.bank < banks.size() && value.revision && install::sha256(value.sha256), "lineage checkpoint head fields");
    return Json{{"format", head_format}, {"version", 1}, {"bank", value.bank},
        {"revision", value.revision}, {"sha256", value.sha256}}.dump() + '\n';
}

inline Json parse_bounded(std::string_view bytes, std::size_t limit, int depth_limit = 3) {
    need(!bytes.empty() && bytes.size() <= limit && bytes.find('\0') == bytes.npos, "lineage checkpoint size");
    return Json::parse(bytes, [depth_limit](int depth, Json::parse_event_t, Json&) {
        need(depth <= depth_limit, "lineage checkpoint depth");
        return true;
    });
}

inline Head decode_head(std::string_view bytes) {
    const auto value = parse_bounded(bytes, maximum_head_bytes);
    record::exact(value, {"format", "version", "bank", "revision", "sha256"});
    need(value.at("format") == head_format && value.at("version") == 1 &&
        value.at("revision").is_number_unsigned(), "lineage checkpoint head version");
    Head out{static_cast<unsigned>(record::integer(value.at("bank"), 1)), value.at("revision").get<std::uint64_t>(),
        value.at("sha256").get<std::string>()};
    need(encode_head(out) == bytes, "lineage checkpoint head canonical bytes");
    return out;
}

struct Verified {
    std::uint64_t revision{};
    std::uint32_t generation{};
    std::string sha256, context_sha256;
    std::shared_ptr<const storage::ConfigInstallContext> context;
    std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection;
    journal::CheckpointBoundary boundary;
    rauc_record_publication::Records witnesses;
    std::optional<RetirementPlan> retirement{};
    unsigned format_version{1};

    [[nodiscard]] bool matches_metadata(const storage::ConfigInstallContext& current,
                                        const storage::ConfigBranchSelectionDocument& selected) const {
        const auto& saved = selection->selections();
        const auto& live = selected.selections();
        if (current.context_id != context->context_id || live.selection_id != saved.selection_id || live.registry_id != saved.registry_id ||
            current.revision < context->revision || live.revision < saved.revision ||
            current.slots.size() != context->slots.size() || live.slots.size() != saved.slots.size()) { return false; }
        if (current.revision == context->revision) {
            const auto bytes = storage::encode_config_install_context(current);
            if (!bytes || record::sha(*bytes) != context_sha256) { return false; }
        }
        if (live.revision == saved.revision && selected.sha256() != selection->sha256()) { return false; }
        for (const auto& prior : saved.slots) {
            const auto slot = std::ranges::find(live.slots, prior.slot, &storage::ConfigBranchSlotSelection::slot);
            const auto committed = std::ranges::find(current.slots, prior.slot, &storage::ConfigInstalledSlot::slot);
            if (slot == live.slots.end() || committed == current.slots.end() ||
                slot->reset_epoch != prior.reset_epoch || slot->reset_generation != prior.reset_generation ||
                slot->install_generation < prior.install_generation ||
                (slot->install_generation == prior.install_generation && *slot != prior) ||
                !agrees(*committed, *slot)) { return false; }
        }
        return true;
    }

    static bool agrees(const storage::ConfigInstalledSlot& committed, const storage::ConfigBranchSlotSelection& selected) {
        return committed.slot == selected.slot && committed.release_sha256 == selected.release_sha256 &&
            committed.generation == selected.install_generation && committed.operation_id == selected.install_operation_id &&
            committed.job_id == selected.job_id;
    }
};

inline rauc_health_checkpoint::Verified verify_health_predecessor(std::string_view bytes, std::uint32_t generation) {
    const auto body = parse_bounded(bytes, rauc_health_checkpoint::maximum_bytes);
    need(body.at("revision").is_number_unsigned(), "lineage rolling health revision");
    const auto intent_name = journal::Leaf{generation, journal::Kind::intent}.name();
    const auto& intent_bytes = body.at("witnesses").at(intent_name).get_ref<const std::string&>();
    const auto intent = install::decode_intent(intent_bytes);
    need(intent && intent->generation == generation, "lineage rolling install intent");
    return rauc_health_checkpoint::verify(bytes, {body.at("revision").get<std::uint64_t>(), record::sha(bytes)}, *intent);
}

inline journal::CheckpointBoundary verify_legacy_witnesses(const Payload& payload) {
    journal::HistoryIndex index(journal::DisarmPolicy::required, journal::FallbackPolicy::supported);
    std::set<std::string> healthy_names;
    for (const auto& [leaf, witness] : payload.witnesses) {
        need(!witness.empty() && witness.size() <= install::max_record_bytes && !leaf.ends_with(".next"), "lineage checkpoint witness bounds");
        if (leaf.starts_with("last-good-")) {
            const auto last_good = rauc_last_good_record::decode(witness);
            need(last_good.has_value(), "lineage checkpoint last-good");
            const auto prefix = "healthy-" + last_good->operation;
            healthy_names.insert(prefix + "-intent.json");
            healthy_names.insert(prefix + "-receipt.json");
        }
    }
    for (const auto& [leaf, witness] : payload.witnesses) {
        (void)witness;
        need(healthy_names.contains(leaf) || leaf.starts_with("last-good-") || leaf.starts_with("disarm-") ||
             leaf.starts_with("install-") || leaf.starts_with("activation-") || leaf.starts_with("fallback-"),
             "lineage checkpoint unexpected witness");
        index.add(leaf);
    }
    return index.verify_checkpoint_generation(payload.generation, [&](const std::string& leaf) -> const std::string& {
        return payload.witnesses.at(leaf);
    });
}

inline Verified verify(std::string_view bytes, const Head& head) {
    need(bytes.size() <= maximum_bytes && record::sha(bytes) == head.sha256, "lineage checkpoint head digest");
    const auto value = parse_bounded(bytes, maximum_bytes, 6);
    const auto version = static_cast<unsigned>(record::integer(value.at("version"), 3));
    const bool rolling = version == 3;
    const bool retirement = version >= 2;
    if (rolling) {
        record::exact(value, {"format", "version", "revision", "generation", "previous_sha256", "last_good_sha256", "context", "selection", "health_checkpoint", "retirement"});
    } else if (retirement) {
        record::exact(value, {"format", "version", "revision", "generation", "previous_sha256", "last_good_sha256", "context", "selection", "witnesses", "retirement"});
    } else {
        record::exact(value, {"format", "version", "revision", "generation", "previous_sha256", "last_good_sha256", "context", "selection", "witnesses"});
    }
    need(value.at("format") == format && version >= 1 && value.at("revision").is_number_unsigned() &&
        (rolling || (value.at("witnesses").is_object() && value.at("witnesses").size() <= maximum_witnesses)),
        "lineage checkpoint version and witness bounds");
    const auto generation = retirement ? retirement_generation(value.at("generation")) : install::read_generation(value);
    const Payload payload{value.at("revision").get<std::uint64_t>(), generation,
        value.at("previous_sha256").get<std::string>(), value.at("last_good_sha256").get<std::string>(),
        value.at("context").get<std::string>(), value.at("selection").get<std::string>(),
        rolling ? rauc_record_publication::Records{} : value.at("witnesses").get<rauc_record_publication::Records>(),
        retirement ? std::optional{decode_retirement(value.at("retirement"), generation)} : std::nullopt,
        rolling ? std::optional{value.at("health_checkpoint").get<std::string>()} : std::nullopt};
    need(payload.revision && payload.revision == head.revision && payload.generation < std::numeric_limits<std::uint32_t>::max() &&
        (!rolling || generation > 0) &&
        (payload.revision == 1 ? payload.previous_sha256.empty() : install::sha256(payload.previous_sha256)) &&
        (generation ? install::sha256(payload.last_good_sha256) : payload.last_good_sha256.empty()) &&
        encode(payload) == bytes, "lineage checkpoint canonical fields");

    const auto context = storage::parse_config_install_context(payload.context);
    const auto selections = storage::parse_config_branch_selections(payload.selection);
    need(context.context && selections.document && context.context->slots.size() == 2 &&
        storage::encode_config_install_context(*context.context) == payload.context, "lineage checkpoint context");
    const auto& selection = selections.document->selections();
    need(selection.slots.size() == 2 && storage::encode_config_branch_selections(selection) == payload.selection,
        "lineage checkpoint selection");
    for (const auto& committed : context.context->slots) {
        const auto row = std::ranges::find(selection.slots, committed.slot, &storage::ConfigBranchSlotSelection::slot);
        need(row != selection.slots.end() && Verified::agrees(committed, *row), "lineage checkpoint slot selection");
        if (retirement) { need(committed.generation > generation, "lineage retirement cannot cover a selected slot"); }
    }
    if (payload.retirement) {
        for (const auto& archive:payload.retirement->archives) {
            need(std::ranges::find(selection.slots,archive.slot,&storage::ConfigBranchSlotSelection::slot)!=selection.slots.end(),
                "lineage retirement archive slot is foreign");
        }
    }

    const auto health = rolling ? std::optional{verify_health_predecessor(*payload.health_checkpoint, generation)} : std::nullopt;
    auto boundary = health ? journal::HistoryIndex::verified_health_predecessor(health->boundary()) : verify_legacy_witnesses(payload);
    if (generation) {
        need(record::sha(boundary.state().latest_good->bytes) == payload.last_good_sha256, "lineage checkpoint terminal digest");
        const auto& predecessor = boundary.state().latest->intent;
        need(std::ranges::any_of(context.context->slots, [&](const auto& slot) { return slot.generation >= payload.generation; }),
            "lineage checkpoint generation is ahead of its committed context");
        for (const auto& slot : context.context->slots) {
            if (slot.generation != payload.generation) { continue; }
            need(slot.release_sha256 == predecessor.release_sha256 && slot.operation_id == predecessor.job &&
                slot.job_id == predecessor.job, "lineage checkpoint committed predecessor binding");
        }
        if (payload.retirement && !payload.retirement->reservations.empty()) {
            need(payload.retirement->reservations.back().job==predecessor.job,"lineage retirement predecessor job changed");
        }
    }
    return {payload.revision, payload.generation, head.sha256, record::sha(payload.context), context.context,
        selections.document, std::move(boundary), health ? health->payload().witnesses : payload.witnesses, payload.retirement, version};
}

inline std::optional<Payload> plan_payload(const rauc_record_publication::Records& history,
        const storage::ConfigInstallContext& context, const storage::ConfigBranchSelectionDocument& selected,
        const std::optional<Verified>& active, const rauc_health_checkpoint::Verified* rolling = nullptr) {
    const auto& selections = selected.selections();
    need(context.slots.size() == 2 && selections.slots.size() == 2, "lineage checkpoint needs two retained slots");
    const auto oldest = std::min(context.slots[0].generation, context.slots[1].generation);
    if (oldest <= 1 || (active && oldest - 1 <= active->generation)) { return {}; }
    need(oldest <= std::numeric_limits<std::uint32_t>::max() &&
        (!active || active->revision < std::numeric_limits<std::uint64_t>::max()), "lineage checkpoint plan bounds");
    need(!active || active->matches_metadata(context, selected), "lineage checkpoint plan from stale metadata");
    const auto generation = static_cast<std::uint32_t>(oldest - 1);
    const auto context_bytes = storage::encode_config_install_context(context);
    need(context_bytes.has_value(), "lineage checkpoint plan context");
    Payload proposal{active ? active->revision + 1 : 1U, generation, active ? active->sha256 : std::string{},
        {}, *context_bytes, std::string(selected.bytes()), {}};

    const auto retain = [&](const std::string& name) {
        const auto row = history.find(name);
        need(row != history.end(), "lineage checkpoint predecessor witness missing");
        proposal.witnesses.emplace(row->first, row->second);
    };
    for (const auto& slot : context.slots) {
        need(slot.generation <= std::numeric_limits<std::uint32_t>::max(), "lineage checkpoint retained generation bounds");
        const auto name = journal::Leaf{static_cast<std::uint32_t>(slot.generation), journal::Kind::intent}.name();
        const auto row = history.find(name);
        const auto install = row == history.end() ? std::nullopt : rauc_install_record::decode_intent(row->second);
        need(install && install->generation == slot.generation && slot.operation_id == install->job && slot.job_id == install->job &&
            slot.release_sha256 == install->release_sha256, "lineage checkpoint retained slot witness");
    }
    if (rolling) {
        need(rolling->payload().generation == generation, "lineage checkpoint rolling predecessor generation");
        for (const auto& [name, bytes] : rolling->payload().witnesses) {
            const auto witness = history.find(name);
            need(witness != history.end() && witness->second == bytes, "lineage checkpoint rolling predecessor witness changed");
        }
        proposal.last_good_sha256 = rolling->payload().last_good_sha256;
        proposal.health_checkpoint = rauc_health_checkpoint::encode(rolling->payload());
        return proposal; // The retention owner must attach its exact retirement scope before encoding.
    }
    for (const auto kind : {journal::Kind::disarm_intent, journal::Kind::disarm_receipt, journal::Kind::intent,
             journal::Kind::receipt, journal::Kind::activation_intent, journal::Kind::activation_receipt}) {
        retain(journal::Leaf{generation, kind}.name());
    }
    const auto good_prefix = "last-good-" + std::to_string(generation) + '-';
    const auto fallback_prefix = "fallback-" + std::to_string(generation) + '-';
    std::uint32_t last_revision{};
    for (const auto& [name, bytes] : history) {
        if (name.starts_with(good_prefix)) {
            const auto proof = journal::good::decode(bytes);
            need(proof && proof->generation == generation && name == journal::Leaf{generation,journal::Kind::last_good,proof->revision}.name(),
                "lineage checkpoint plan last-good binding");
            retain(name);
            retain("healthy-" + proof->operation + "-intent.json");
            retain("healthy-" + proof->operation + "-receipt.json");
            if (proof->revision > last_revision) {
                last_revision = proof->revision;
                proposal.last_good_sha256 = record::sha(bytes);
            }
        } else if (name.starts_with(fallback_prefix)) { retain(name); }
    }
    const auto bytes = encode(proposal);
    (void)verify(bytes, {0, proposal.revision, record::sha(bytes)});
    return proposal;
}

// Read-only view under both the caller's journal lease and the existing
// checkpoint-root lock. Only the bank named by a committed head is read.
class Reader final {
public:
    Reader(const std::filesystem::path& root, const update::UpdateWindow& window) {
        auto opened = native::open_existing_durable_files(root);
        need(window.live() && opened.files, "lineage checkpoint root owner");
        files_ = std::move(opened.files);
        const auto identity = files_->root_identity();
        need(identity.ok(), "lineage checkpoint root identity");
        root_ = identity.identity;
        entries_ = listing();
        const auto active = files_->read(active_file, maximum_head_bytes);
        if (active.error != platform::FileError::missing) {
            need(active.ok(), "lineage checkpoint head unreadable");
            head_ = decode_head(active.bytes);
            const auto snapshot = files_->read(banks.at(head_->bank), maximum_bytes);
            need(snapshot.ok(), "lineage checkpoint bank unreadable");
            verified_ = verify(snapshot.bytes, *head_);
        }
        check(window);
    }

    [[nodiscard]] const std::optional<Verified>& checkpoint() const noexcept { return verified_; }
    [[nodiscard]] const std::optional<Head>& head() const noexcept { return head_; }

    [[nodiscard]] std::optional<rauc_record_publication::CheckpointView> checked_view() const {
        Clock clock;
        check(window(clock));
        if (!verified_) { return {}; }
        return rauc_record_publication::CheckpointView{verified_->boundary, verified_->sha256, verified_->generation,
            verified_->format_version};
    }

    void check(const update::UpdateWindow& window) const {
        const auto root = files_->root_identity();
        need(window.live() && root.ok() && root.identity == root_ && entries_ == listing(), "lineage checkpoint root or inode changed");
        check_active_contents();
        need(window.live() && files_->check_root().ok() && entries_ == listing(), "lineage checkpoint changed during check");
    }

private:
    friend class Writer;

    void check_active_contents() const {
        const auto active = files_->read(active_file, maximum_head_bytes);
        if (head_) {
            need(active.ok() && active.bytes == encode_head(*head_), "lineage checkpoint active head changed");
            const auto snapshot = files_->read(banks.at(head_->bank), maximum_bytes);
            need(snapshot.ok() && record::sha(snapshot.bytes) == head_->sha256, "lineage checkpoint active bank changed");
        } else { need(active.error == platform::FileError::missing, "lineage checkpoint became active"); }
    }

    std::vector<platform::FileEntry> listing() const {
        auto result = files_->list("", 5);
        need(result.ok(), "lineage checkpoint root listing");
        for (const auto& entry : result.entries) {
            need(!entry.directory && entry.identity.device == root_.device && entry.identity.inode != 0 &&
                 (entry.name == "owner.lock" || entry.name == active_file || entry.name == staged_head_file ||
                  std::ranges::find(banks, entry.name) != banks.end()), "lineage checkpoint unexpected root entry");
        }
        std::ranges::sort(result.entries, {}, &platform::FileEntry::name);
        return std::move(result.entries);
    }

    std::unique_ptr<platform::DurableFiles> files_;
    platform::FileNodeId root_;
    std::vector<platform::FileEntry> entries_;
    std::optional<Head> head_;
    std::optional<Verified> verified_;
};

// The checkpoint transaction serializes its own files. The Root maintenance
// caller must separately hold the journal lease and authenticate the payload.
enum class CommitStep { bank_synced, head_staged, head_renamed, directory_synced };

struct CommitResult {
    Head head;
    bool changed{};
};

class Writer final {
public:
    static void prepare_capacity(const std::filesystem::path& root, const std::optional<Head>& expected,
            const update::UpdateWindow& window) {
        Reader reader(root, window);
        prepare_capacity(reader, expected, window);
    }

    static void prepare_capacity(Reader& reader, const std::optional<Head>& expected,
            const update::UpdateWindow& window) {
        reader.check(window);
        need(reader.head_ == expected, "lineage checkpoint capacity head compare failed");
        auto& files = *reader.files_;
        const auto work = file_work(window);
        const auto bank = banks.at(expected ? 1U - expected->bank : 0U);
        const std::array wanted{platform::FileAllocation{std::string(bank), maximum_bytes},
            platform::FileAllocation{std::string(staged_head_file), maximum_head_bytes}};
        std::vector<platform::FileAllocation> existing, fresh;
        for (const auto& file : wanted) {
            const auto entry = std::ranges::find(reader.entries_, file.path, &platform::FileEntry::name);
            if (entry != reader.entries_.end()) {
                if (entry->bytes == file.bytes && files.verify_allocated_file(*entry, work).ok()) {
                    existing.push_back(file);
                    continue;
                }
                need(window.live() && files.remove_file(file.path).ok(), "lineage checkpoint inactive capacity replacement");
            }
            fresh.push_back(file);
        }
        if (!existing.empty()) {
            auto reopened = files.confirm_existing_files(existing, 0, work);
            need(reopened.ok() && reopened.files && reopened.files->finish(work).ok(),
                "lineage checkpoint confirm existing capacity durability");
        }
        if (!fresh.empty()) {
            auto reserved = files.reserve_new_files(fresh, 0, work);
            need(reserved.ok() && reserved.files, "lineage checkpoint reserve inactive capacity");
            const std::array<char,platform::reserved_chunk_bytes> zeros{};
            for (const auto& file : fresh) {
                for (auto left = file.bytes; left > 0;) {
                    const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(left, zeros.size()));
                    need(reserved.files->append(file.path, std::span(zeros).first(chunk), work).ok(),
                        "lineage checkpoint initialize reserved capacity");
                    left -= chunk;
                }
            }
            need(reserved.files->finish(work).ok(), "lineage checkpoint capacity file sync");
        }
        need(window.live() && files.sync_directory("").ok(), "lineage checkpoint capacity directory sync");
        reader.check_active_contents();
        const auto prepared = reader.listing();
        for (const auto& file : wanted) {
            const auto entry = std::ranges::find(prepared, file.path, &platform::FileEntry::name);
            need(entry != prepared.end() && entry->bytes == file.bytes && files.verify_allocated_file(*entry, work).ok(),
                "lineage checkpoint capacity readback");
        }
        need(same_entry(reader.entries_, prepared, active_file) &&
            (!expected || same_entry(reader.entries_, prepared, banks.at(expected->bank))) &&
            window.live() && reader.listing() == prepared, "lineage checkpoint capacity changed");
        reader.entries_ = prepared;
    }

    static CommitResult confirm(Reader& reader, std::string_view expected_sha256, const update::UpdateWindow& window) {
        reader.check(window);
        need(reader.head_ && reader.head_->sha256 == expected_sha256 && reader.files_->sync_directory("").ok(),
            "lineage checkpoint head durability");
        reader.check(window);
        return {*reader.head_, false};
    }

    static CommitResult confirm_rolling_retirement(Reader& reader, std::string_view expected_sha256,
            const update::UpdateWindow& window) {
        reader.check(window);
        need(reader.head_ && reader.head_->sha256 == expected_sha256 && reader.verified_->format_version == 3 &&
            reader.verified_->generation == 2 && reader.head_->revision == 2,
            "lineage rolling settlement requires the exact committed head");
        auto& files = *reader.files_;
        const auto selected_name = banks.at(reader.head_->bank);
        const auto selected = files.read(selected_name, maximum_bytes);
        const auto old_head = files.read(staged_head_file, maximum_head_bytes);
        need(selected.ok() && record::sha(selected.bytes) == expected_sha256 && old_head.ok(),
            "lineage rolling settlement head unavailable");
        const auto previous = decode_head(old_head.bytes);
        need(previous.revision == 1 && previous.bank != reader.head_->bank &&
            parse_bounded(selected.bytes, maximum_bytes, 6).at("previous_sha256") == previous.sha256,
            "lineage rolling settlement predecessor changed");
        const auto previous_name = banks.at(previous.bank);
        const auto old = files.read(previous_name, maximum_bytes);
        need(old.ok(), "lineage rolling settlement predecessor bank unavailable");
        check_factory_predecessor(old.bytes, previous, *reader.verified_);
        const auto work = file_work(window);
        for (const auto name : {active_file, staged_head_file, selected_name, previous_name}) {
            const auto entry = std::ranges::find(reader.entries_, name, &platform::FileEntry::name);
            need(entry != reader.entries_.end() && files.verify_allocated_file(*entry, work).ok(),
                "lineage rolling settlement extent changed");
        }
        const auto committed = confirm(reader, expected_sha256, window);
        const auto final_head = files.read(staged_head_file, maximum_head_bytes);
        const auto final_bank = files.read(previous_name, maximum_bytes);
        need(final_head.ok() && final_head.bytes == old_head.bytes && final_bank.ok() &&
            final_bank.bytes == old.bytes && window.live(), "lineage rolling settlement predecessor mutated");
        return committed;
    }

    static CommitResult publish(const std::filesystem::path& root, const std::optional<Head>& expected,
            const Payload& payload, const update::UpdateWindow& window, const std::function<void(CommitStep)>& cut = {}) {
        Reader reader(root, window);
        return publish(reader, expected, payload, window, cut);
    }

    static CommitResult publish(Reader& reader, const std::optional<Head>& expected,
            const Payload& payload, const update::UpdateWindow& window, const std::function<void(CommitStep)>& cut = {}) {
        reader.check(window);
        auto& files = *reader.files_;
        need(!payload.health_checkpoint && (!reader.verified_ || reader.verified_->format_version < 3),
            "lineage rolling writer requires a separate reader rollout");
        need(payload.witnesses.size() <= maximum_witnesses, "lineage checkpoint witness count");
        const auto bytes = encode(payload);
        need(bytes.size() <= maximum_bytes, "lineage checkpoint proposed size");
        const auto sha256 = record::sha(bytes);
        if (reader.head_ && reader.head_->sha256 == sha256) {
            const bool retry = expected ? expected->sha256 == payload.previous_sha256 &&
                expected->revision == payload.revision - 1 && expected->bank == 1U - reader.head_->bank :
                payload.revision == 1 && reader.head_->bank == 0;
            need(reader.head_ == expected || retry, "lineage checkpoint retry predecessor changed");
            return confirm(reader, sha256, window);
        }
        need(reader.head_ == expected, "lineage checkpoint head compare failed");
        if (expected) {
            const auto& previous=*reader.verified_;
            const bool upgrade=!previous.retirement && payload.retirement && payload.generation==previous.generation &&
                payload.witnesses==previous.witnesses && payload.retirement->previous_boundary==0;
            need(payload.revision > expected->revision && payload.revision - expected->revision == 1 &&
                payload.previous_sha256 == expected->sha256 && (payload.generation > previous.generation || upgrade) &&
                (!previous.retirement || (payload.retirement && payload.retirement->previous_boundary==previous.generation)),
                "lineage checkpoint does not advance its predecessor");
        } else { need(payload.revision == 1, "lineage checkpoint first revision"); }

        const Head next{expected ? 1U - expected->bank : 0U, payload.revision, sha256};
        (void)verify(bytes, next);
        const auto bank = banks.at(next.bank);
        const auto head = encode_head(next);
        const auto work = file_work(window);
        const auto bank_capacity = checked_capacity(reader, bank, maximum_bytes, bytes, work);
        const auto head_capacity = checked_capacity(reader, staged_head_file, maximum_head_bytes, head, work);
        reader.check(window);
        need(files.write_allocated_file(bank_capacity, bytes, work).ok() && files.sync_directory("").ok(),
            "lineage checkpoint bank write or sync");
        const auto entries_with_bank = reader.listing();
        const auto written_bank = std::ranges::find(entries_with_bank, bank, &platform::FileEntry::name);
        const auto stored = files.read(bank, maximum_bytes);
        need(written_bank != entries_with_bank.end() && written_bank->identity == bank_capacity.identity &&
            stored.ok() && stored.bytes == bytes, "lineage checkpoint bank readback");
        if (cut) { cut(CommitStep::bank_synced); }

        need(files.write_allocated_file(head_capacity, head, work).ok() && files.sync_directory("").ok(),
            "lineage checkpoint head stage");
        const auto entries_with_stage = reader.listing();
        const auto staged_head = std::ranges::find(entries_with_stage, staged_head_file, &platform::FileEntry::name);
        need(staged_head != entries_with_stage.end() && staged_head->identity == head_capacity.identity,
            "lineage checkpoint head stage changed");
        if (cut) { cut(CommitStep::head_staged); }

        reader.check_active_contents();
        const auto staged = files.read(staged_head_file, maximum_head_bytes);
        const auto bank_again = files.read(bank, maximum_bytes);
        need(window.live() && reader.listing() == entries_with_stage &&
            staged.ok() && staged.bytes == head && bank_again.ok() && bank_again.bytes == bytes &&
            same_entry(reader.entries_, entries_with_stage, active_file) &&
            (!expected || same_entry(reader.entries_, entries_with_stage, banks.at(expected->bank))) &&
            same_entry(entries_with_bank, entries_with_stage, bank), "lineage checkpoint files changed before commit");
        need(files.replace_file(staged_head_file, active_file).ok(), "lineage checkpoint head replacement");
        if (cut) { cut(CommitStep::head_renamed); }
        need(files.sync_directory("").ok(), "lineage checkpoint directory durability");
        if (cut) { cut(CommitStep::directory_synced); }

        const auto final_entries = reader.listing();
        const auto selected = std::ranges::find(final_entries, active_file, &platform::FileEntry::name);
        const auto actual = files.read(active_file, maximum_head_bytes);
        const auto snapshot = files.read(bank, maximum_bytes);
        need(window.live() && files.check_root().ok() && selected != final_entries.end() &&
            selected->identity == staged_head->identity && same_entry(entries_with_bank, final_entries, bank) &&
            std::ranges::find(final_entries, staged_head_file, &platform::FileEntry::name) == final_entries.end() &&
            actual.ok() && decode_head(actual.bytes) == next && snapshot.ok() && reader.listing() == final_entries,
            "lineage checkpoint commit readback");
        auto verified = verify(snapshot.bytes, next);
        reader.entries_ = final_entries;
        reader.head_ = next;
        reader.verified_ = std::move(verified);
        reader.check(window);
        return {next, true};
    }

    // Root retention supplies a verified rolling frontier and rechecks the
    // live authorization and source at both write boundaries.
    static CommitResult publish_rolling_retirement(Reader& reader, const Head& predecessor,
            const Payload& payload, const rauc_health_checkpoint::Verified& frontier,
            const update::UpdateWindow& window, const std::function<void()>& revalidate,
            const std::function<void(CommitStep)>& cut = {}) {
        reader.check(window);
        need(bool(revalidate) && predecessor.bank < banks.size() && predecessor.revision == 1 && payload.revision == 2 &&
            payload.previous_sha256 == predecessor.sha256 && payload.generation == 2 &&
            payload.retirement && payload.retirement->previous_boundary == 0 &&
            frontier.payload().generation == payload.generation &&
            payload.health_checkpoint == rauc_health_checkpoint::encode(frontier.payload()) &&
            payload.last_good_sha256 == frontier.payload().last_good_sha256,
            "lineage rolling retirement proof or predecessor changed");
        const auto bytes = encode(payload);
        const Head next{1U - predecessor.bank, payload.revision, record::sha(bytes)};
        auto verified = verify(bytes, next);
        auto& files = *reader.files_;
        const auto work = file_work(window);
        const auto previous_bank = banks.at(predecessor.bank);
        const auto previous_head = encode_head(predecessor);
        const auto verify_predecessor = [&] {
            const auto prior = files.read(previous_bank, maximum_bytes);
            need(prior.ok(), "lineage rolling predecessor bank unavailable");
            check_factory_predecessor(prior.bytes, predecessor, verified);
        };
        const auto authorize = [&] {
            need(window.live(), "lineage rolling retirement authorization expired");
            revalidate();
            need(window.live(), "lineage rolling retirement authorization expired");
        };
        verify_predecessor();
        if (reader.head_ == next) {
            authorize();
            const auto prior = files.read(staged_head_file, maximum_head_bytes);
            need(prior.ok() && prior.bytes == previous_head, "lineage rolling displaced head changed");
            return confirm_rolling_retirement(reader, next.sha256, window);
        }
        need(reader.head_ == predecessor, "lineage rolling active head changed");
        const auto bank = banks.at(next.bank);
        const auto head_bytes = encode_head(next);
        const auto bank_capacity = checked_capacity(reader, bank, maximum_bytes, bytes, work);
        const auto head_capacity = checked_capacity(reader, staged_head_file, maximum_head_bytes, head_bytes, work);
        authorize();
        reader.check(window);

        need(files.write_allocated_file(bank_capacity, bytes, work).ok() && files.sync_directory("").ok(),
            "lineage rolling bank write or sync");
        if (cut) { cut(CommitStep::bank_synced); }
        need(files.write_allocated_file(head_capacity, head_bytes, work).ok() && files.sync_directory("").ok(),
            "lineage rolling head stage or sync");
        if (cut) { cut(CommitStep::head_staged); }

        authorize();
        reader.check_active_contents();
        const auto staged = reader.listing();
        const auto active = std::ranges::find(staged, active_file, &platform::FileEntry::name);
        const platform::FileEntry candidate{std::string(staged_head_file), false, head_bytes.size(), head_capacity.identity};
        const platform::FileEntry written_bank{std::string(bank), false, bytes.size(), bank_capacity.identity};
        const auto staged_bytes = files.read(staged_head_file, maximum_head_bytes);
        const auto stored_bytes = files.read(bank, maximum_bytes);
        need(active != staged.end() && same_entry(reader.entries_, staged, active_file) &&
            same_entry(reader.entries_, staged, previous_bank) && same_entry(reader.entries_, staged, "owner.lock") &&
            std::ranges::find(staged, candidate) != staged.end() && std::ranges::find(staged, written_bank) != staged.end() &&
            files.verify_allocated_file(written_bank, work).ok() && staged_bytes.ok() && staged_bytes.bytes == head_bytes &&
            stored_bytes.ok() && stored_bytes.bytes == bytes && reader.listing() == staged && window.live(),
            "lineage rolling files changed before exchange");
        need(files.exchange_allocated_files(*active, candidate, work).ok(), "lineage rolling exchange needs reopen");
        if (cut) { cut(CommitStep::head_renamed); }
        need(files.sync_directory("").ok(), "lineage rolling directory sync needs reopen");
        if (cut) { cut(CommitStep::directory_synced); }

        auto exchanged = staged;
        auto& selected = *std::ranges::find(exchanged, active_file, &platform::FileEntry::name);
        auto& unselected = *std::ranges::find(exchanged, staged_head_file, &platform::FileEntry::name);
        std::swap(selected.identity, unselected.identity);
        std::swap(selected.bytes, unselected.bytes);
        const auto displaced = files.read(staged_head_file, maximum_head_bytes);
        need(displaced.ok() && displaced.bytes == previous_head && reader.listing() == exchanged,
            "lineage rolling exchange readback needs reopen");
        verify_predecessor();
        reader.entries_ = std::move(exchanged);
        reader.head_ = next;
        reader.verified_ = std::move(verified);
        reader.check(window);
        return {next, true};
    }

private:
    static void check_factory_predecessor(std::string_view bytes, const Head& head, const Verified& next) {
        const auto old = verify(bytes, head);
        need(old.format_version == 2 && old.generation == 0 && old.retirement &&
            old.retirement->reservations.empty() && old.matches_metadata(*next.context, *next.selection),
            "lineage rolling predecessor is not the factory retirement");
    }

    static platform::FileWork file_work(const update::UpdateWindow& window) {
        return {[](const void* context) noexcept { return static_cast<const update::UpdateWindow*>(context)->live(); }, &window};
    }

    static platform::FileEntry checked_capacity(const Reader& reader, std::string_view name, std::size_t limit,
            std::string_view bytes, platform::FileWork work) {
        const auto entry = std::ranges::find(reader.entries_, name, &platform::FileEntry::name);
        need(entry != reader.entries_.end() && (entry->bytes == limit || entry->bytes == bytes.size()) &&
            reader.files_->verify_allocated_file(*entry, work).ok(), "lineage checkpoint preallocated capacity unavailable");
        if (entry->bytes != limit) {
            const auto prepared = reader.files_->read(name, limit);
            need(prepared.ok() && prepared.bytes == bytes, "lineage checkpoint interrupted payload differs");
        }
        return *entry;
    }

    static bool same_entry(const std::vector<platform::FileEntry>& before, const std::vector<platform::FileEntry>& after,
            std::string_view name) {
        const auto old = std::ranges::find(before, name, &platform::FileEntry::name);
        const auto current = std::ranges::find(after, name, &platform::FileEntry::name);
        return old == before.end() ? current == after.end() : current != after.end() && *old == *current;
    }
};
}  // namespace sbk::edge::rauc_lineage_checkpoint
