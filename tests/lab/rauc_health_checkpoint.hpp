#pragma once

#include "rauc_fixed_health_slots.hpp"
#include "rauc_reader_inventory.hpp"

#include <limits>

namespace sbk::edge::rauc_health_checkpoint {
namespace install = rauc_install_record;
namespace journal = rauc_install_journal;
namespace good = rauc_last_good_record;
namespace plans = rauc_health_plan_record;
namespace fixed = rauc_fixed_health_slots;
namespace record = boot_effect_record;
using boot_effect_lab::need;
using Records = rauc_record_publication::Records;

inline constexpr std::string_view format = "sbk.edge.qemu.health-checkpoint";
inline constexpr std::size_t maximum_bytes = 256U * 1024U;
inline constexpr std::size_t maximum_witness_bytes = 64U * 1024U;
inline constexpr std::size_t maximum_witnesses = 12;

// A pin supplied by the Root storage owner, never inferred from a bank alone.
struct Head {
    std::uint64_t revision{};
    std::string sha256;
};
struct Payload {
    std::uint64_t revision{};
    std::uint32_t generation{}, health_revision{};
    std::string previous_sha256, install_sha256, last_good_sha256;
    Records witnesses;
};
inline std::string encode(const Payload& value) {
    return install::Json{{"format", format}, {"version", 1}, {"revision", value.revision},
        {"generation", value.generation}, {"health_revision", value.health_revision},
        {"previous_sha256", value.previous_sha256}, {"install_sha256", value.install_sha256},
        {"last_good_sha256", value.last_good_sha256}, {"witnesses", value.witnesses}}.dump() + '\n';
}
inline std::string good_name(std::uint32_t generation, std::uint32_t revision) {
    return journal::Leaf{generation, journal::Kind::last_good, revision}.name();
}
inline good::Evidence evidence(const Records& files, const good::Record& frontier) {
    const auto prefix = "healthy-" + frontier.operation + '-';
    return {files.at(journal::Leaf{frontier.generation, journal::Kind::intent}.name()),
        files.at(journal::Leaf{frontier.generation, journal::Kind::receipt}.name()),
        files.at(journal::Leaf{frontier.generation, journal::Kind::activation_intent}.name()),
        files.at(prefix + "intent.json"), files.at(prefix + "receipt.json")};
}
inline Records closed_health_records(const Records& files, const good::Record& completed, std::string_view good_bytes,
        const install::Intent& expected) {
    const auto proof = evidence(files, completed);
    auto boot = completed.boot; std::erase(boot, '-');
    fixed::Payloads rows{};
    rows[fixed::position(0, fixed::Role::admission)] = files.at("health-admission-" + boot + ".json");
    rows[fixed::position(0, fixed::Role::intent)] = proof.health_intent;
    rows[fixed::position(0, fixed::Role::plan)] = files.at("health-plan-" + completed.operation + ".json");
    rows[fixed::position(0, fixed::Role::receipt)] = proof.health_receipt;
    rows[fixed::position(0, fixed::Role::good)] = good_bytes;
    return fixed::inspect(rows, expected).records;
}

class Verified;
inline Verified verify(std::string_view bytes, const Head& head, const install::Intent& expected);

// Immutable content verification only. This is neither a native boot proof nor
// permission to grant an effect, reclaim a record, or select a checkpoint head.
class Verified {
public:
    const Payload& payload() const noexcept { return payload_; }
    const good::Record& frontier() const noexcept { return frontier_; }
    const plans::Plan& plan() const noexcept { return plan_; }
    const std::string& sha256() const noexcept { return sha256_; }
    const std::optional<rauc_fallback_record::Record>& fallback() const noexcept { return fallback_; }
    const journal::HealthCheckpointBoundary& boundary() const noexcept { return boundary_; }
    const std::string& last_good_bytes() const { return payload_.witnesses.at(good_name(frontier_.generation, frontier_.revision)); }
    good::Evidence health_evidence() const { return evidence(payload_.witnesses, frontier_); }
private:
    friend Verified verify(std::string_view, const Head&, const install::Intent&);
    Verified(Payload value, good::Record frontier, plans::Plan plan, std::string sha256,
             std::optional<rauc_fallback_record::Record> fallback)
        : payload_(std::move(value)), frontier_(std::move(frontier)), plan_(std::move(plan)),
          sha256_(std::move(sha256)), fallback_(std::move(fallback)), boundary_(make_boundary(payload_,frontier_,sha256_)) {}
    static journal::HealthCheckpointBoundary make_boundary(const Payload& payload, const good::Record& frontier, const std::string& sha256) {
        const auto& rows=payload.witnesses;
        const auto read=[&](journal::Kind kind)->const std::string& {return rows.at(journal::Leaf{payload.generation,kind}.name());};
        journal::State state;
        state.latest=journal::Entry{read(journal::Kind::intent),*install::decode_intent(read(journal::Kind::intent)),
            rauc_install_record::decode_receipt(read(journal::Kind::receipt))};
        state.latest_disarm=journal::DisarmEntry{read(journal::Kind::disarm_intent),*rauc_disarm_record::decode_intent(read(journal::Kind::disarm_intent)),
            rauc_disarm_record::decode_receipt(read(journal::Kind::disarm_receipt))};
        state.latest_activation=journal::ActivationEntry{read(journal::Kind::activation_intent),*rauc_activation_record::decode_intent(read(journal::Kind::activation_intent)),
            rauc_activation_record::decode_receipt(read(journal::Kind::activation_receipt))};
        state.latest_good=journal::LastGoodEntry{rows.at(good_name(payload.generation,frontier.revision)),frontier};
        state.entries=rows.size();state.good_present=true;state.activation_present=true;state.activation_receipt_present=true;
        state.activation_min_version=state.activation_max_version=state.latest_activation->intent.version;
        return journal::HealthCheckpointBoundary(std::move(state),rows,sha256,payload.revision);
    }
    Payload payload_;
    good::Record frontier_;
    plans::Plan plan_;
    std::string sha256_;
    std::optional<rauc_fallback_record::Record> fallback_;
    journal::HealthCheckpointBoundary boundary_;
};

inline Verified verify(std::string_view bytes, const Head& head, const install::Intent& expected) {
    need(!bytes.empty() && bytes.size() <= maximum_bytes && bytes.find('\0') == bytes.npos &&
         head.revision && install::sha256(head.sha256) && record::sha(bytes) == head.sha256,
         "health checkpoint bounds and pinned digest");
    const auto wire = install::Json::parse(bytes, [](int depth, install::Json::parse_event_t, install::Json&) {
        need(depth <= 3, "health checkpoint depth"); return true;
    });
    record::exact(wire, {"format", "version", "revision", "generation", "health_revision", "previous_sha256",
        "install_sha256", "last_good_sha256", "witnesses"});
    need(wire.at("format") == format && record::integer(wire.at("version"), 1) == 1 &&
         wire.at("revision").is_number_unsigned() && wire.at("witnesses").is_object() &&
         wire.at("witnesses").size() <= maximum_witnesses, "health checkpoint schema");
    for (const auto& [name, value] : wire.at("witnesses").items()) {
        need(!name.empty() && name.size() <= 128 && value.is_string() &&
             value.get_ref<const std::string&>().size() <= maximum_witness_bytes, "health checkpoint witness bounds");
    }
    Payload value{wire.at("revision").get<std::uint64_t>(), install::read_generation(wire),
        static_cast<std::uint32_t>(record::integer(wire.at("health_revision"), UINT32_MAX)),
        wire.at("previous_sha256").get<std::string>(), wire.at("install_sha256").get<std::string>(),
        wire.at("last_good_sha256").get<std::string>(), wire.at("witnesses").get<Records>()};
    need(value.revision == head.revision &&
         (value.revision == 1 ? value.previous_sha256.empty() : install::sha256(value.previous_sha256)) &&
         install::valid(expected) && value.generation == expected.generation &&
         value.install_sha256 == record::sha(install::encode_intent(expected)) &&
         install::sha256(value.last_good_sha256) && encode(value) == bytes, "health checkpoint canonical scope");

    const auto& files = value.witnesses;
    const auto frontier_bytes = files.at(good_name(value.generation, value.health_revision));
    const auto frontier = good::decode(frontier_bytes);
    need(frontier && frontier->generation == value.generation && frontier->revision == value.health_revision &&
         record::sha(frontier_bytes) == value.last_good_sha256, "health checkpoint frontier");
    const auto proof = evidence(files, *frontier);
    need(proof.install_intent == install::encode_intent(expected) && good::bound(*frontier, proof),
         "health checkpoint complete health evidence");
    const auto disarm_name = journal::Leaf{value.generation, journal::Kind::disarm_intent}.name();
    const auto disarm_receipt_name = journal::Leaf{value.generation, journal::Kind::disarm_receipt}.name();
    const auto disabled = rauc_disarm_record::decode_receipt(files.at(disarm_receipt_name));
    need(disabled && rauc_disarm_record::permits_install(files.at(disarm_name), *disabled, expected, proof.install_intent),
         "health checkpoint disarm evidence");
    const auto activation_name = journal::Leaf{value.generation, journal::Kind::activation_receipt}.name();
    const auto activated = rauc_activation_record::decode_receipt(files.at(activation_name));
    need(activated && activated->outcome == rauc_activation_record::Readback::activated &&
         rauc_activation_record::matches(proof.activation_intent, *activated), "health checkpoint activation receipt");
    const auto plan_name = "health-plan-" + frontier->operation + ".json";
    const auto plan = plans::decode(files.at(plan_name));
    need(plan && plans::bound(*plan, proof) && plans::matches_completed(*plan, *frontier), "health checkpoint durable plan");

    auto exact = closed_health_records(files, *frontier, frontier_bytes, expected);
    for (const auto kind : {journal::Kind::disarm_intent, journal::Kind::disarm_receipt, journal::Kind::intent,
                           journal::Kind::receipt, journal::Kind::activation_intent, journal::Kind::activation_receipt}) {
        const auto name = journal::Leaf{value.generation, kind}.name(); exact.emplace(name, files.at(name));
    }
    std::optional<rauc_fallback_record::Record> fallback;
    const auto fallback_name = rauc_fallback_record::name(value.generation, frontier->boot);
    if (const auto found = files.find(fallback_name); found != files.end()) {
        fallback = rauc_fallback_record::decode(found->second);
        need(fallback && frontier->revision > 1 && fallback->previous_revision == frontier->revision - 1U &&
             fallback->previous_sha256 == frontier->previous_sha256 && fallback->generation == value.generation &&
             fallback->install_sha256 == frontier->install_sha256 && fallback->activation_sha256 == frontier->activation_sha256 &&
             fallback->boot == frontier->boot && fallback->from == expected.target && fallback->running == expected.source &&
             fallback->running == frontier->running && fallback->source_sha256 == frontier->source_sha256 &&
             fallback->other_sha256 == frontier->other_sha256 && fallback->before == plan->before &&
             fallback->before.target_attempts == frontier->nor.target_attempts, "health checkpoint fallback scope");
        exact.emplace(found->first, found->second);
    }
    need(files == exact, "health checkpoint contains only its closed frontier");
    return Verified(std::move(value), *frontier, *plan, head.sha256, std::move(fallback));
}

// Every subsequent cut carries one newly completed boot. The first selected
// cut still requires the storage owner's verification of the original prefix.
inline void verify_successor(const Verified& previous, const Verified& next) {
    need(previous.payload().revision < std::numeric_limits<std::uint64_t>::max() &&
         next.payload().revision == previous.payload().revision + 1U &&
         next.payload().previous_sha256 == previous.sha256() &&
         next.payload().generation == previous.payload().generation &&
         next.payload().install_sha256 == previous.payload().install_sha256, "health checkpoint successor scope");
    const auto prior = previous.health_evidence();
    need(plans::follows(next.plan(), previous.last_good_bytes(), next.health_evidence().health_intent,
         next.fallback(), {previous.last_good_bytes(), prior}), "health checkpoint successor health lineage");
}

// Read-only candidate construction from the original journal. The Root owner
// must separately pin resources/readers/native scope and commit the head.
// No pending admission or operation of this job may disappear into this cut.
inline Payload initial_candidate(const Records& files, const install::Intent& expected,
        std::optional<rauc_record_publication::CheckpointView> checkpoint = {}) {
    const auto inventory = root_reader_inventory::classify(files, {}, root_reader_inventory::FormatSet::fallback_install, checkpoint);
    need(inventory.install && !inventory.install->pending && !inventory.last_good_staging && !inventory.health_staging,
         "health checkpoint initial prefix must be closed");
    journal::HistoryIndex index(journal::DisarmPolicy::required, journal::FallbackPolicy::supported);
    for (const auto& [name, bytes] : files) { (void)bytes; index.add(name); }
    const auto read = [&](const std::string& name) -> const std::string& { return files.at(name); };
    const auto history = checkpoint ? index.verify_after_checkpoint(checkpoint->boundary, read) : index.verify(read);
    need(history.latest && history.latest->intent == expected && history.latest_good && !history.staging &&
         !history.fallback_pending, "health checkpoint initial installation scope");
    const auto& frontier = history.latest_good->value;
    std::map<std::string, std::string> completed_boots;
    std::set<std::string> completed_operations;
    for (const auto& [name, bytes] : files) {
        if (name.starts_with("last-good-") && name.ends_with(".json")) {
            const auto completed = good::decode(bytes);
            need(completed.has_value(), "health checkpoint initial last-good schema");
            if (completed->generation == expected.generation) {
                auto boot = completed->boot; std::erase(boot, '-');
                need(completed_boots.emplace(std::move(boot), name).second &&
                     completed_operations.insert(completed->operation).second, "health checkpoint initial duplicate completed boot or operation");
            }
        }
    }
    for (const auto& [boot, name] : completed_boots) {
        (void)boot;
        const auto completed = good::decode(files.at(name));
        need(completed.has_value(), "health checkpoint initial completed admission");
        (void)closed_health_records(files, *completed, files.at(name), expected);
    }
    for (const auto& [name, bytes] : files) {
        if (!name.starts_with("health-admission-")) { continue; }
        const auto wire = root_reader_source::json(bytes);
        const auto reply = fixed::channel::decode_confirmation_response(wire.at("admission").get<std::string>());
        need(reply && reply->observation, "health checkpoint initial admission proof");
        if (boot_effect_lab::hs(reply->observation->binding.job) == expected.job) {
            const auto found = completed_boots.find(fixed::admission(bytes, expected).boot);
            need(found != completed_boots.end(), "health checkpoint initial pending admission");
        }
    }
    Payload out{1, expected.generation, frontier.revision, {}, record::sha(install::encode_intent(expected)),
        record::sha(history.latest_good->bytes), {}};
    const auto copy = [&](const std::string& name) { out.witnesses.emplace(name, files.at(name)); };
    for (const auto kind : {journal::Kind::disarm_intent, journal::Kind::disarm_receipt, journal::Kind::intent,
                           journal::Kind::receipt, journal::Kind::activation_intent, journal::Kind::activation_receipt}) {
        copy(journal::Leaf{expected.generation, kind}.name());
    }
    auto boot = frontier.boot; std::erase(boot, '-');
    copy("health-admission-" + boot + ".json");
    copy("healthy-" + frontier.operation + "-intent.json"); copy("healthy-" + frontier.operation + "-receipt.json");
    copy("health-plan-" + frontier.operation + ".json"); copy(good_name(frontier.generation, frontier.revision));
    const auto fallback_name = rauc_fallback_record::name(frontier.generation, frontier.boot);
    if (files.contains(fallback_name)) { copy(fallback_name); }
    const auto bytes = encode(out);
    (void)verify(bytes, {out.revision, record::sha(bytes)}, expected);
    return out;
}

inline Payload capture_initial_candidate(int directory, int lease, const install::Intent& expected,
        const rauc_record_publication::Publisher& publisher, unsigned uid = 0, unsigned gid = 0) {
    need(publisher.logical_storage(), "health checkpoint requires logical publication");
    publisher.check_owner(directory, lease, uid, gid);
    auto files = root_reader_inventory::capture_files(directory, lease, uid, gid);
    for (const auto& [name, bytes] : publisher.logical_records()) {
        need(files.emplace(name, bytes).second, "health checkpoint duplicate logical and physical record");
    }
    const auto candidate = initial_candidate(files, expected, publisher.committed_checkpoint());
    publisher.check_owner(directory, lease, uid, gid);
    return candidate;
}

// Read-only composition for a pinned frontier and named suffix under the same
// protected journal lease. No bank selection, reservation, grant or write API.
class ReadOnlyView final : public rauc_record_publication::Publisher {
public:
    ReadOnlyView(int directory,int lease,std::shared_ptr<const Verified> selected,unsigned uid=0,unsigned gid=0)
        : directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)),
          selected_(std::move(selected)),uid_(uid),gid_(gid) {
        need(directory_.get()>=0&&lease_.get()>=0&&selected_,"health checkpoint read-only descriptors");
        root_=root_reader_source::stat(directory_.get());lock_=root_reader_source::stat(lease_.get());
        check_owner(directory,lease,uid,gid);
    }
    bool logical_storage() const noexcept override {return true;}
    void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override {
        namespace fs=root_reader_source;
        const auto root=fs::stat(directory),lock=fs::stat(lease);struct stat named{};
        need(uid==uid_&&gid==gid_&&fs::same(root,root_)&&fs::same(lock,lock_)&&S_ISDIR(root.st_mode)&&
             root.st_uid==uid_&&root.st_gid==gid_&&(root.st_mode&07777)==0700&&
             !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&fs::same(lock,named)&&S_ISREG(lock.st_mode)&&
             lock.st_uid==uid_&&lock.st_gid==gid_&&lock.st_nlink==1&&lock.st_size==0&&(lock.st_mode&07777)==0600&&
             !::flock(lease,LOCK_EX|LOCK_NB),"health checkpoint read-only owner lease");
    }
    Records logical_records() const override {
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        auto files=root_reader_inventory::capture_files(directory_.get(),lease_.get(),uid_,gid_);
        for(const auto& [name,bytes]:selected_->payload().witnesses){
            need(files.size()<journal::native_journal_entries&&files.emplace(name,bytes).second,
                 "health checkpoint read-only duplicate or quota");
        }
        (void)root_reader_inventory::classify(files,{},root_reader_inventory::FormatSet::fallback_install,{},
            rauc_record_publication::HealthCheckpointView{selected_->boundary()});
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        return selected_->payload().witnesses;
    }
    std::optional<rauc_record_publication::HealthCheckpointView> committed_health_checkpoint() const override {
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        return rauc_record_publication::HealthCheckpointView{selected_->boundary()};
    }
    void check_completion_capacity() const override {throw std::runtime_error("health checkpoint view is read-only");}
    bool publish(const std::string&,const std::string&,const rauc_record_publication::CanReplace&,const rauc_record_publication::Cut&) override {
        throw std::runtime_error("health checkpoint view is read-only");
    }
private:
    boot_effect_lab::Fd directory_,lease_;
    const std::shared_ptr<const Verified> selected_;
    const unsigned uid_,gid_;
    struct stat root_{},lock_{};
};
} // namespace sbk::edge::rauc_health_checkpoint
