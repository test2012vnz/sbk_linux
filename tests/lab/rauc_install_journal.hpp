#pragma once

#include "rauc_disarm_record.hpp"
#include "rauc_activation_record.hpp"
#include "rauc_last_good_record.hpp"
#include "rauc_fallback_record.hpp"
#include "rauc_reader_source.hpp"
#include "rauc_record_publication.hpp"

#include <cerrno>
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/falloc.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sbk::edge::rauc_health_capacity {class Bank;}
namespace sbk::edge::rauc_health_checkpoint {class Verified;}
namespace sbk::edge::rauc_health_window {class Verified;}
namespace sbk::edge::rauc_install_journal {
namespace install = rauc_install_record;
namespace disarm = rauc_disarm_record;
namespace activation = rauc_activation_record;
namespace good = rauc_last_good_record;
namespace fallback = rauc_fallback_record;
namespace files = root_reader_source;
using boot_effect_lab::Fd;
using boot_effect_lab::need;

inline constexpr std::size_t max_entries = 256;
inline constexpr std::size_t native_journal_entries = 128, native_health_ready_entries = 123;
inline constexpr std::size_t max_native_install_entries = native_health_ready_entries - 6;
enum class Begin { published, already_recorded };
enum class DisarmBegin { write_required, already_disabled, already_recorded };
using PublishStep=rauc_record_publication::Step;
enum class DisarmPolicy { model_only, required };
enum class FallbackPolicy { reject, supported };

struct Entry {
    std::string bytes;
    install::Intent intent;
    std::optional<install::Receipt> receipt;
};

struct DisarmEntry {
    std::string bytes;
    disarm::Intent intent;
    std::optional<disarm::Receipt> receipt;
};

struct ActivationEntry {
    std::string bytes;
    activation::Intent intent;
    std::optional<activation::Receipt> receipt;
};

struct LastGoodEntry {
    std::string bytes;
    good::Record value;
};

enum class Kind { intent, receipt, disarm_intent, disarm_receipt, activation_intent, activation_receipt, last_good };

struct Leaf {
    std::uint32_t generation;
    Kind kind;
    std::uint32_t revision{};
    bool operator==(const Leaf&) const = default;

    std::string name(bool staging = false) const {
        if (kind == Kind::last_good) {
            return "last-good-" + std::to_string(generation) + '-' + std::to_string(revision) + (staging ? ".next" : ".json");
        }
        const bool disarming = kind == Kind::disarm_intent || kind == Kind::disarm_receipt;
        const bool activating = kind == Kind::activation_intent || kind == Kind::activation_receipt;
        const bool intent = kind == Kind::intent || kind == Kind::disarm_intent || kind == Kind::activation_intent;
        const auto prefix = activating ? "activation-" : disarming ? "disarm-" : "install-";
        return prefix + std::to_string(generation) + (intent ? "-intent" : "-receipt") +
            (staging ? ".next" : ".json");
    }
};

struct State {
    std::optional<Entry> latest;
    std::optional<DisarmEntry> latest_disarm;
    std::optional<ActivationEntry> latest_activation;
    std::optional<LastGoodEntry> latest_good;
    std::optional<LastGoodEntry> previous_good;
    std::optional<Leaf> staging;
    std::size_t entries{};
    bool good_present{};
    bool activation_present{}, activation_receipt_present{};
    unsigned activation_min_version{},activation_max_version{};
    bool fallback_pending{};
    std::optional<std::uint32_t> fallback_attempts;
    // A pending latest intent also has committed receipts when generation > 1.
    bool has_receipts() const { return latest && (latest->receipt || latest->intent.generation > 1); }
    std::size_t durable_entries() const { return entries - (staging ? 1U : 0U); }
};

class HistoryIndex;
class CheckpointBoundary final {
public:
    [[nodiscard]] const State& state() const noexcept { return state_; }
private:
    friend class HistoryIndex;
    explicit CheckpointBoundary(State state) : state_(std::move(state)) {}
    State state_;
};
class HealthCheckpointBoundary final {
public:
    const State& state() const noexcept { return state_; }
    const rauc_record_publication::Records& witnesses() const noexcept { return witnesses_; }
    const std::string& sha256() const noexcept { return sha256_; }
    std::uint64_t revision() const noexcept { return revision_; }
private:
    friend class sbk::edge::rauc_health_checkpoint::Verified;
    friend class sbk::edge::rauc_health_window::Verified;
    HealthCheckpointBoundary(State state, rauc_record_publication::Records witnesses, std::string sha256, std::uint64_t revision)
        : state_(std::move(state)), witnesses_(std::move(witnesses)), sha256_(std::move(sha256)), revision_(revision) {}
    State state_;
    rauc_record_publication::Records witnesses_;
    std::string sha256_;
    std::uint64_t revision_;
};

inline std::uint32_t next_generation(const State& state) {
    need(!state.fallback_pending, "install journal fallback health still pending");
    const auto current = state.latest ? state.latest->intent.generation : 0U;
    need(current < std::numeric_limits<std::uint32_t>::max(), "install journal generation exhausted");
    return current + 1U;
}

struct FallbackReference {
    std::string previous, installed, receipt, activation, health_intent, health_receipt;
    fallback::Evidence evidence() const { return {previous, {installed, receipt, activation, health_intent, health_receipt}}; }
};

template<class Read>
FallbackReference fallback_reference(const fallback::Record& value, Read&& read) {
    auto previous = read(Leaf{value.generation, Kind::last_good, value.previous_revision}.name());
    const auto decoded = good::decode(previous); need(decoded.has_value(), "fallback previous last-good decode");
    const auto prefix = "healthy-" + decoded->operation + '-';
    return {std::move(previous), read(Leaf{value.generation, Kind::intent}.name()),
        read(Leaf{value.generation, Kind::receipt}.name()), read(Leaf{value.generation, Kind::activation_intent}.name()),
        read(prefix + "intent.json"), read(prefix + "receipt.json")};
}

// Shared closed names and pairing for the file owner and read-only inventory.
// Generation state retains the latest decoded records. Fallback observations
// used for cross-references remain bounded by the same global entry cap.
class HistoryIndex {
public:
    explicit HistoryIndex(DisarmPolicy disarm, FallbackPolicy policy = FallbackPolicy::reject) : disarm_(disarm), fallback_(policy) {}

    void add(std::string_view name) {
        need(++entries_ <= max_entries, "install journal scan cap");
        if (name.starts_with("fallback-")) {
            need(fallback_ == FallbackPolicy::supported && disarm_ == DisarmPolicy::required && fallback::leaf(name).has_value(),
                 "fallback observation requires explicit reader and a closed filename");
            fallback_names_.emplace_back(name); return;
        }
        const bool disarming = name.starts_with("disarm-");
        const bool activating = name.starts_with("activation-");
        const bool last_good = name.starts_with("last-good-");
        if (!disarming && !activating && !last_good && !name.starts_with("install-")) { return; }
        need((!disarming && !activating && !last_good) || disarm_ == DisarmPolicy::required, "install journal effect requires explicit reader");
        const auto leaf = last_good ? parse_good_leaf(name) : parse_leaf(name, disarming, activating);
        if (name.ends_with(".next")) {
            need(!staging_, "install journal staging conflict");
            staging_ = leaf;
        } else {
            const unsigned bit = bit_for(leaf.kind);
            auto& mask = generations_[leaf.generation];
            if (last_good) { need(revisions_[leaf.generation].insert(leaf.revision).second, "last-good duplicate revision"); }
            else { need(!(mask & bit), "install journal duplicate leaf"); }
            mask |= bit;
        }
    }

    template<class Read>
    State verify(Read&& read) const {
        return verify_impl(std::forward<Read>(read), {}, {});
    }

    // Verification of the exact predecessor generation carried by a checkpoint.
    // Ordinary journal scans always start at generation 1 or a verified boundary.
    template<class Read>
    CheckpointBoundary verify_checkpoint_generation(std::uint32_t generation, Read&& read) const {
        need(disarm_ == DisarmPolicy::required && fallback_ == FallbackPolicy::supported,
            "checkpoint requires guarded journal reader");
        if (generation == 0) {
            need(entries_ == 0, "archive-only checkpoint cannot contain journal witnesses");
            return CheckpointBoundary(State{});
        }
        need(
             generations_.size() == 1 && generations_.contains(generation), "checkpoint has exactly one predecessor generation");
        auto state = verify_impl(std::forward<Read>(read), generation, {});
        need(state.latest && state.latest->receipt && state.latest->receipt->outcome == install::Readback::installed &&
             state.latest_disarm && state.latest_disarm->receipt && state.latest_activation && state.latest_activation->receipt &&
             state.latest_good && !state.staging && !state.fallback_pending, "checkpoint predecessor must have terminal health");
        return CheckpointBoundary(std::move(state));
    }

    static CheckpointBoundary verified_health_predecessor(const HealthCheckpointBoundary& boundary) {
        const auto& state = boundary.state();
        need(state.latest && state.latest->receipt && state.latest->receipt->outcome == install::Readback::installed &&
             state.latest_disarm && state.latest_disarm->receipt && state.latest_activation && state.latest_activation->receipt &&
             state.latest_good && !state.staging && !state.fallback_pending,
             "lineage predecessor requires closed health");
        return CheckpointBoundary(state);
    }

    template<class Read>
    State verify_after_checkpoint(const CheckpointBoundary& boundary, Read&& read) const {
        need(disarm_ == DisarmPolicy::required && fallback_ == FallbackPolicy::supported, "checkpoint requires guarded journal reader");
        return verify_impl(std::forward<Read>(read), {}, &boundary.state());
    }

    template<class Read>
    State verify_after_health_checkpoint(const HealthCheckpointBoundary& boundary, Read&& read) const {
        need(disarm_ == DisarmPolicy::required && fallback_ == FallbackPolicy::supported,
             "health checkpoint requires guarded fallback reader");
        const auto& checkpoint_state = boundary.state();
        if (!checkpoint_state.latest) { throw std::runtime_error("health checkpoint requires an installation predecessor"); }
        auto suffix = *this;
        const auto generation = checkpoint_state.latest->intent.generation;
        suffix.generations_.try_emplace(generation, 0U);
        need(suffix.generations_.begin()->first == generation, "health checkpoint cannot replay an older generation");
        return suffix.verify_impl(std::forward<Read>(read), {}, &checkpoint_state, generation);
    }

private:
    template<class Read>
    State verify_impl(Read&& read, std::optional<std::uint32_t> checkpoint_generation, const State* boundary,
                      std::optional<std::uint32_t> health_generation = {}) const {
        State state = boundary ? *boundary : State{};
        state.staging = staging_;
        state.entries = entries_ + (health_generation ? state.entries : 0U);
        std::map<std::string, fallback::Record> observations;
        std::map<std::string, std::set<std::uint32_t>> source_counts;
        for (const auto& name : fallback_names_) {
            const auto value = fallback::decode(read(name));
            need(value && fallback::name(value->generation, value->boot) == name &&
                 ((revisions_.contains(value->generation) && revisions_.at(value->generation).contains(value->previous_revision)) ||
                  (health_generation == value->generation && boundary && boundary->latest_good &&
                   boundary->latest_good->value.revision == value->previous_revision)), "fallback observation filename and revision");
            const auto reference = fallback_reference(*value, read);
            need(fallback::bound(*value, reference.evidence()) &&
                 source_counts[value->previous_sha256].insert(value->before.source_attempts).second &&
                 observations.emplace(name, *value).second,
                 "fallback observation complete previous evidence");
        }
        for (const auto& [generation, mask] : generations_) {
            const auto predecessor = state.latest_good;
            const bool continued = health_generation == generation;
            if (continued) {
                need((mask & ~bit_for(Kind::last_good)) == 0, "health checkpoint suffix repeats immutable installation");
            } else {
            const bool checkpoint_start = !state.latest && checkpoint_generation == generation;
            need((checkpoint_start || generation == next_generation(state)) && (!state.latest || state.latest->receipt) &&
                 (!state.latest_activation || predecessor) &&
                 (checkpoint_start || generation == 1 || disarm_ == DisarmPolicy::model_only || predecessor),
                 "install journal incomplete or discontinuous history");
            state.latest_activation.reset();
            state.latest_good.reset();
            state.previous_good = predecessor;
            const bool disarm_intent = mask & bit_for(Kind::disarm_intent);
            const bool disarm_receipt = mask & bit_for(Kind::disarm_receipt);
            need(disarm_intent || disarm_ == DisarmPolicy::model_only, "install journal missing disarm intent");
            need(disarm_intent || !disarm_receipt, "install journal disarm receipt without intent");
            if (disarm_intent) {
                auto raw = read(Leaf{generation, Kind::disarm_intent}.name());
                auto intent = disarm::decode_intent(raw);
                need(intent && intent->generation == generation, "install journal bound disarm intent");
                if (predecessor) {
                    need(intent->source == predecessor->value.running &&
                         intent->source_confirmation_sha256 == good::record::sha(predecessor->bytes) &&
                         good::matches_boot(predecessor->value, intent->boot, intent->source, intent->before),
                         "next disarm lacks matching last-good");
                }
                std::optional<disarm::Receipt> receipt;
                if (disarm_receipt) {
                    receipt = disarm::decode_receipt(read(Leaf{generation, Kind::disarm_receipt}.name()));
                    need(receipt && disarm::matches(raw, *receipt), "install journal bound disarm receipt");
                }
                state.latest_disarm = DisarmEntry{std::move(raw), std::move(*intent), std::move(receipt)};
            }
            const bool install_intent = mask & bit_for(Kind::intent);
            const bool install_receipt = mask & bit_for(Kind::receipt);
            if (disarm_intent && !install_intent && !install_receipt) {
                need(!(mask & (bit_for(Kind::activation_intent) | bit_for(Kind::activation_receipt) | bit_for(Kind::last_good))), "activation without install");
                continue;
            }
            need(install_intent, "install journal missing install intent");
            auto bytes = read(Leaf{generation, Kind::intent}.name());
            auto intent = install::decode_intent(bytes);
            need(intent && intent->generation == generation, "install journal bound intent");
            if (predecessor) {
                need(intent->source == predecessor->value.running && intent->source_sha256 == predecessor->value.source_sha256 &&
                     intent->target_before_sha256 == predecessor->value.other_sha256, "next install changed the last-good image pair");
            }
            need(disarm_ == DisarmPolicy::model_only || (state.latest_disarm && state.latest_disarm->receipt &&
                disarm::permits_install(state.latest_disarm->bytes, *state.latest_disarm->receipt, *intent, bytes)),
                "install journal intent lacks verified disarm");
            std::optional<install::Receipt> receipt;
            if (install_receipt) {
                receipt = install::decode_receipt(read(Leaf{generation, Kind::receipt}.name()));
                need(receipt && install::matches(bytes, *receipt), "install journal bound receipt");
            }
            state.latest = Entry{std::move(bytes), std::move(*intent), std::move(receipt)};
            const bool activation_intent = mask & bit_for(Kind::activation_intent);
            const bool activation_receipt = mask & bit_for(Kind::activation_receipt);
            need(activation_intent || !activation_receipt, "activation receipt without intent");
            if (activation_intent) {
                need(state.latest->receipt.has_value(), "activation precedes installed readback");
                auto raw = read(Leaf{generation, Kind::activation_intent}.name());
                auto value = activation::decode_intent(raw);
                const auto installed_bytes = read(Leaf{generation, Kind::receipt}.name());
                need(value && value->generation == generation && activation::bound(*value, state.latest->bytes, installed_bytes),
                     "activation install binding");
                std::optional<activation::Receipt> receipt;
                if (activation_receipt) {
                    receipt = activation::decode_receipt(read(Leaf{generation, Kind::activation_receipt}.name()));
                    need(receipt && activation::matches(raw, *receipt), "activation bound readback");
                }
                state.latest_activation = ActivationEntry{std::move(raw), std::move(*value), std::move(receipt)};
                const auto version=state.latest_activation->intent.version;
                state.activation_min_version=state.activation_min_version?std::min(state.activation_min_version,version):version;
                state.activation_max_version=std::max(state.activation_max_version,version);
                state.activation_present = true;
                state.activation_receipt_present = state.activation_receipt_present || state.latest_activation->receipt.has_value();
            }
            }
            if (mask & bit_for(Kind::last_good)) {
                need(state.latest_activation && state.latest_activation->receipt &&
                     state.latest_activation->receipt->outcome == activation::Readback::activated, "last-good without activated image");
                const auto& values = revisions_.at(generation);
                for (const auto revision : values) {
                    need(revision == (state.latest_good ? static_cast<std::uint64_t>(state.latest_good->value.revision) + 1U : 1U),
                         "last-good revision sequence");
                    auto bytes = read(Leaf{generation, Kind::last_good, revision}.name());
                    auto value = good::decode(bytes);
                    need(value && value->generation == generation && value->revision == revision &&
                         value->previous_sha256 == (state.latest_good ? good::record::sha(state.latest_good->bytes) : ""), "last-good revision binding");
                    const auto prefix = "healthy-" + value->operation + '-';
                    const auto installed_receipt = read(Leaf{generation, Kind::receipt}.name());
                    const auto health_intent = read(prefix + "intent.json"), health_receipt = read(prefix + "receipt.json");
                    need(good::bound(*value, {state.latest->bytes, installed_receipt, state.latest_activation->bytes, health_intent, health_receipt}),
                         "last-good health evidence");
                    if (state.latest_good) {
                        need(state.latest_good->value.boot != value->boot, "last-good revision must follow a fresh boot");
                        const auto observation = observations.empty() ? observations.end() : observations.find(fallback::name(generation, value->boot));
                        if (observation != observations.end()) {
                            const auto reference = fallback_reference(observation->second, read);
                            need(reference.previous == state.latest_good->bytes && fallback::permits_last_good(observation->second,
                                reference.evidence(), *value, {state.latest->bytes, installed_receipt, state.latest_activation->bytes, health_intent, health_receipt}),
                                "cross-slot last-good requires its exact fallback observation");
                            need(observation->second.before.source_attempts == *source_counts.at(observation->second.previous_sha256).begin(),
                                 "source health cannot consume an older fallback counter");
                        } else { need(state.latest_good->value.running == value->running, "last-good changed slot without fallback observation"); }
                    }
                    state.latest_good = LastGoodEntry{std::move(bytes), std::move(*value)};
                }
                state.good_present = true;
            }
            state.fallback_pending = false;
            state.fallback_attempts.reset();
            for (const auto& [name, observation] : observations) {
                (void)name;
                if (observation.generation != generation) { continue; }
                need(state.latest_good.has_value(), "fallback observation without last-good");
                if (observation.previous_revision == state.latest_good->value.revision) {
                    state.fallback_pending = true;
                    state.fallback_attempts = std::min(state.fallback_attempts.value_or(observation.before.source_attempts), observation.before.source_attempts);
                }
                else {
                    const auto next = good::decode(read(Leaf{generation, Kind::last_good, observation.previous_revision + 1U}.name()));
                    need(next && next->running == observation.running && next->previous_sha256 == observation.previous_sha256,
                         "pending fallback cannot be bypassed by a candidate revision");
                }
            }
        }
        if (state.staging) {
            const bool disarm_current = state.latest_disarm && (!state.latest ||
                state.latest_disarm->intent.generation > state.latest->intent.generation);
            switch (state.staging->kind) {
            case Kind::intent:
                need((!state.latest || state.latest->receipt) && state.staging->generation == next_generation(state),
                     "install journal stage intent scope");
                need(disarm_ == DisarmPolicy::model_only || (disarm_current && state.latest_disarm->receipt &&
                    !state.latest_disarm->receipt->recovered && state.latest_disarm->receipt->outcome == disarm::DisarmReadback::disabled),
                    "install journal stage has no disarm proof");
                break;
            case Kind::receipt:
                need(state.latest && !state.latest->receipt && state.staging->generation == state.latest->intent.generation,
                     "install journal stage receipt scope");
                break;
            case Kind::disarm_intent:
                need(!disarm_current && (!state.latest || state.latest_good) && (!state.latest_activation || state.latest_good) &&
                     (!state.latest || state.latest->receipt) && state.staging->generation == next_generation(state),
                     "install journal stage disarm intent scope");
                break;
            case Kind::disarm_receipt:
                need(disarm_current && !state.latest_disarm->receipt && state.staging->generation == next_generation(state),
                     "install journal stage disarm receipt scope");
                break;
            case Kind::activation_intent:
                need(state.latest && state.latest->receipt && !state.latest_activation &&
                     state.staging->generation == state.latest->intent.generation, "activation stage intent scope");
                break;
            case Kind::activation_receipt:
                need(state.latest_activation && !state.latest_activation->receipt &&
                     state.staging->generation == state.latest_activation->intent.generation, "activation stage receipt scope");
                break;
            case Kind::last_good:
                need(state.latest_activation && state.latest_activation->receipt &&
                     state.staging->generation == state.latest_activation->intent.generation &&
                     state.staging->revision == (state.latest_good ? static_cast<std::uint64_t>(state.latest_good->value.revision) + 1U : 1U),
                     "last-good stage scope");
                break;
            }
        }
        return state;
    }

    static constexpr unsigned bit_for(Kind kind) { return 1U << static_cast<unsigned>(kind); }

    static Leaf parse_good_leaf(std::string_view name) {
        const auto middle = name.find('-', std::string_view("last-good-").size()), dot = name.find('.');
        need(middle != name.npos && dot != name.npos && middle < dot, "last-good leaf");
        const auto number = [](std::string_view text) {
            std::uint32_t value{};
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            need(!text.empty() && !text.starts_with('0') && value > 0 && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(),
                 "last-good leaf number");
            return value;
        };
        const auto start = std::string_view("last-good-").size();
        need(name.substr(dot) == ".json" || name.substr(dot) == ".next", "last-good leaf suffix");
        return {number(name.substr(start, middle - start)), Kind::last_good, number(name.substr(middle + 1, dot - middle - 1))};
    }

    static Leaf parse_leaf(std::string_view name, bool disarming, bool activating) {
        const auto prefix = activating ? std::string_view("activation-").size() :
                            disarming ? std::string_view("disarm-").size() : std::string_view("install-").size();
        const auto separator = name.find('-', prefix);
        need(separator != name.npos, "install journal leaf");
        const auto number = name.substr(prefix, separator - prefix);
        std::uint32_t generation{};
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), generation);
        need(parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() && generation > 0 &&
             !number.starts_with('0'), "install journal leaf generation");
        const auto suffix = name.substr(separator);
        if (suffix == "-intent.json" || suffix == "-intent.next") {
            return {generation, activating ? Kind::activation_intent : disarming ? Kind::disarm_intent : Kind::intent};
        }
        need(suffix == "-receipt.json" || suffix == "-receipt.next", "install journal leaf kind");
        return {generation, activating ? Kind::activation_receipt : disarming ? Kind::disarm_receipt : Kind::receipt};
    }

    std::map<std::uint32_t, unsigned> generations_;
    std::map<std::uint32_t, std::set<std::uint32_t>> revisions_;
    std::optional<Leaf> staging_;
    std::size_t entries_{};
    DisarmPolicy disarm_;
    FallbackPolicy fallback_;
    std::vector<std::string> fallback_names_;
};

// Uses the same open-file description as the owner. The caller must have
// acquired this lease from the protected journal before reading native state.
class Journal {
    friend class rauc_health_capacity::Bank;
public:
    using Cut = std::function<void(PublishStep)>;
    static constexpr std::size_t dispatch_capacity_limit=4;
    class DispatchReservation final {
    public:
        std::uint64_t file_device() const {return mapped_?mapped_->marker_inventory().file.device:static_cast<std::uint64_t>(identity_.st_dev);}
        std::uint64_t file_inode() const {return mapped_?mapped_->marker_inventory().file.inode:static_cast<std::uint64_t>(identity_.st_ino);}
        std::uint64_t receipt_file_device() const {return mapped_?mapped_->receipt_inventory().file.device:file_device();}
        std::uint64_t receipt_file_inode() const {return mapped_?mapped_->receipt_inventory().file.inode:file_inode();}
        std::size_t capacity_bytes() const {
            if(mapped_){return (mapped_->published()?0U:install::max_record_bytes)+(mapped_->consumed()?0U:install::max_record_bytes);}
            return consumed_?0:install::max_record_bytes;
        }
        bool published() const {return mapped_?mapped_->published():published_;}
        bool consumed() const {return mapped_?mapped_->consumed():consumed_;}
    private:
        friend class Journal;
        explicit DispatchReservation(std::unique_ptr<rauc_record_publication::DispatchResource> mapped):mapped_(std::move(mapped)){
            need(bool(mapped_),"missing concrete mapped dispatch resource");
        }
        DispatchReservation(const Journal& owner,int directory,int lease,Fd file,std::string name,std::string intent,std::string manifest_name,std::string manifest)
            :directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)),
             journal_(::fcntl(owner.directory_.get(),F_DUPFD_CLOEXEC,3)),journal_lease_(::fcntl(owner.lease_.get(),F_DUPFD_CLOEXEC,3)),
             file_(std::move(file)),name_(std::move(name)),intent_(std::move(intent)),manifest_name_(std::move(manifest_name)),manifest_(std::move(manifest)),identity_(files::stat(file_.get())){
            need(directory_.get()>=0&&lease_.get()>=0&&journal_.get()>=0&&journal_lease_.get()>=0,"dispatch resource descriptor duplication");
        }
        Fd directory_,lease_,journal_,journal_lease_,file_;
        std::string name_,intent_,manifest_name_,manifest_;struct stat identity_{};bool published_{};mutable bool consumed_{};
        std::unique_ptr<rauc_record_publication::DispatchResource> mapped_;
    };

    Journal(int directory, int lease, DisarmPolicy disarm, unsigned uid = 0, unsigned gid = 0, Cut cut = {},
            FallbackPolicy policy = FallbackPolicy::reject,rauc_record_publication::Publisher* publication=nullptr)
        : directory_(::fcntl(directory, F_DUPFD_CLOEXEC, 3)), lease_(::fcntl(lease, F_DUPFD_CLOEXEC, 3)),
          uid_(uid), gid_(gid), disarm_(disarm), cut_(std::move(cut)), fallback_(policy),publication_(publication) {
        check_lease();
        if(publication_){publication_->check_owner(directory_.get(),lease_.get(),uid_,gid_);}
    }
    Journal(int directory,int lease,DisarmPolicy disarm,unsigned uid,unsigned gid,Cut cut,
            FallbackPolicy policy,std::shared_ptr<rauc_record_publication::Publisher> publication)
        : Journal(directory,lease,disarm,uid,gid,std::move(cut),policy,publication.get()) {
        publication_owner_=std::move(publication);
    }

    // One verified value view for consecutive reads under the same owner lease.
    // Never retain it across a publication/effect as authority for a later write.
    State snapshot() const { return scan(); }
    std::optional<std::string> activation_draft() const {
        const auto state=scan();
        if(!state.staging||state.staging->kind!=Kind::activation_intent){return {};}
        need(disarm_==DisarmPolicy::required&&state.latest&&state.latest->receipt&&!state.latest_activation&&
            state.staging->generation==state.latest->intent.generation,"activation draft scope");
        return read(state.staging->name(true),true);
    }
    void abandon_partial_activation(std::string_view boot,install::Slot running,const install::NorStamp& observed,
        std::string_view expected_sha256) const {
        need(!publication_||!publication_->logical_storage(),"mapped journal requires explicit cancellation");
        const auto state=scan();const auto draft=activation_draft();
        need(draft&&state.latest&&state.latest->receipt&&!state.latest_activation&&state.staging&&
            state.latest->intent.boot==boot&&state.latest->intent.source==running&&
            !state.latest->receipt->recovered&&state.latest->receipt->outcome==install::Readback::installed&&
            state.latest->receipt->observed.nor==observed&&install::record::sha(*draft)==expected_sha256&&
            install::Json::parse(*draft,nullptr,false).is_discarded(),"partial activation is not an unpublished unchanged draft");
        check_lease();need(!::unlinkat(directory_.get(),state.staging->name(true).c_str(),0),"remove unpublished activation draft");sync();
    }

    std::optional<Entry> latest() const { return scan().latest; }

    std::optional<DisarmEntry> latest_disarm() const { return scan().latest_disarm; }
    std::optional<ActivationEntry> latest_activation() const { return scan().latest_activation; }
    std::optional<LastGoodEntry> latest_good() const { return scan().latest_good; }

    LastGoodEntry record_good(std::uint32_t generation, std::string_view boot, install::Slot running,
                              const std::string& operation, const install::NorStamp& observed) const {
        need(disarm_ == DisarmPolicy::required && good::record::hex(operation, 32), "last-good journal policy and operation");
        const auto state = scan();
        need(state.latest && state.latest->intent.generation == generation && state.latest->receipt &&
             state.latest_activation && state.latest_activation->receipt, "last-good journal generation not active");
        if (state.latest_good && state.latest_good->value.boot == boot) {
            const auto& value = state.latest_good->value;
            need(!state.staging && value.operation == operation && value.running == running && value.nor == observed, "last-good same-boot conflict");
            if(publication_){(void)publication_->publish(Leaf{generation,Kind::last_good,value.revision}.name(),state.latest_good->bytes,
                [](std::string_view){return false;},{});}
            sync();
            return *state.latest_good;
        }
        need(!state.latest_good || state.latest_good->value.revision < UINT32_MAX, "last-good revision exhausted");
        const auto revision = state.latest_good ? state.latest_good->value.revision + 1U : 1U;
        const auto predecessor = state.latest_good ? good::record::sha(state.latest_good->bytes) : "";
        const auto installed_receipt = read(Leaf{generation, Kind::receipt}.name());
        const auto prefix = "healthy-" + operation + '-';
        const auto health_intent = read(prefix + "intent.json"), health_receipt = read(prefix + "receipt.json");
        const auto value = good::make({state.latest->bytes, installed_receipt, state.latest_activation->bytes, health_intent, health_receipt},
                                     running, observed, revision, predecessor);
        need(value.boot == boot && state.durable_entries() < max_entries, "last-good live boot scope or quota");
        need(!state.fallback_pending || (state.latest_good && state.latest_good->value.running != running),
             "pending fallback requires source health before another candidate revision");
        if (state.latest_good) {
            bool accepted{};
            if (fallback_ == FallbackPolicy::supported) {
                const auto name = fallback::name(generation, boot);
                const bool observed = exists(name);
                if (observed) {
                    const auto observation = fallback::decode(read(name)); need(observation.has_value(), "fallback observation decode");
                    const auto reference = fallback_reference(*observation, [this](const std::string& leaf) { return read(leaf); });
                    need(reference.previous == state.latest_good->bytes && fallback::permits_last_good(*observation, reference.evidence(), value,
                        {state.latest->bytes, installed_receipt, state.latest_activation->bytes, health_intent, health_receipt}),
                        "last-good fallback observation scope");
                    need(state.fallback_attempts && observation->before.source_attempts == *state.fallback_attempts,
                         "last-good cannot consume a superseded source boot");
                    accepted = true;
                }
            }
            need(accepted || state.latest_good->value.running == running, "last-good changed slot without fallback observation");
        }
        const auto bytes = good::encode(value);
        publish({generation, Kind::last_good, revision}, bytes, state, [&](std::string_view staging) { return bytes.starts_with(staging); });
        return {bytes, value};
    }

    Begin prepare_activation(const activation::Intent& intent, const install::NorStamp& preimage) const {
        need(!publication_||!publication_->logical_storage()||intent.version==1||publication_->logical_dispatch(),"mapped protocol2 witness is not composed");
        need(disarm_ == DisarmPolicy::required, "activation requires explicit journal policy");
        const auto bytes = activation::encode(intent);
        const auto state = scan();
        if (state.latest_activation) {
            need(state.latest_activation->bytes == bytes, "activation intent conflict");
            confirm_record({intent.generation,Kind::activation_intent},bytes);
            sync();
            return Begin::already_recorded;
        }
        need(state.latest && state.latest->receipt && intent.generation == state.latest->intent.generation &&
             activation::bound(intent, state.latest->bytes, read(Leaf{intent.generation, Kind::receipt}.name())) &&
             preimage == intent.before && state.durable_entries() <= max_entries - 2, "activation install/preimage scope");
        publish({intent.generation, Kind::activation_intent}, bytes, state,
                [&](std::string_view staging) { return bytes.starts_with(staging); });
        return Begin::published;
    }

    std::unique_ptr<DispatchReservation> reserve_activation_dispatch(std::uint32_t generation,int directory,int lease,Cut cut={}) const {
        need(!publication_||!publication_->logical_storage(),"mapped protocol2 witness is not composed");
        const auto state=scan();need(disarm_==DisarmPolicy::required&&state.latest_activation&&state.latest_activation->intent.generation==generation&&
            state.latest_activation->intent.version==2&&!state.latest_activation->receipt&&!state.staging,"dispatch resource requires no-grant intent2");
        check_directory_lease(directory,lease,uid_,gid_);const auto parent=files::stat(directory),journal=files::stat(directory_.get());
        need(parent.st_dev==journal.st_dev&&parent.st_ino!=journal.st_ino,"dispatch resource needs distinct same-filesystem root");
        const auto& entry=*state.latest_activation;const auto marker=activation::dispatch_pending(entry.bytes);
        const auto prefix="dispatch-"+entry.intent.operation,name=prefix+".reserve",manifest=prefix+".json",next=prefix+".next";
        const auto known=dispatch_resources(directory);need(known.contains(entry.intent.operation)||known.size()<dispatch_capacity_limit,"dispatch resource quota");
        struct stat main_info{},next_info{};const bool main_present=!::fstatat(directory,manifest.c_str(),&main_info,AT_SYMLINK_NOFOLLOW);
        if(!main_present){need(errno==ENOENT,"dispatch manifest lookup");}
        const bool next_present=!::fstatat(directory,next.c_str(),&next_info,AT_SYMLINK_NOFOLLOW);if(!next_present){need(errno==ENOENT,"dispatch manifest staging lookup");}
        need(!(main_present&&next_present),"dispatch manifest duplicate staging");const bool existing_manifest=main_present||next_present;
        Fd file(::openat(directory,name.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(existing_manifest?0:(O_CREAT|O_EXCL)),0600));
        const bool fresh=!existing_manifest&&file.get()>=0;
        if(file.get()<0){need(!existing_manifest&&errno==EEXIST,"dispatch resource create/open");file=Fd(::openat(directory,name.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));}
        if(fresh){need(!::fchmod(file.get(),0600),"dispatch resource mode");}
        check_owned_file(directory,name,file.get(),install::max_record_bytes);if(cut){cut(PublishStep::created);}
        validate_marker_prefix(read_dispatch_bytes(directory,name),marker);
        const auto expected=dispatch_manifest(entry,directory,lease,file.get());
        if(main_present){need(read_dispatch_bytes(directory,manifest)==expected,"dispatch manifest identity changed");}
        if(next_present){need(expected.starts_with(read_dispatch_bytes(directory,next)),"dispatch manifest foreign partial");}
        if(read_dispatch_bytes(directory,name)!=marker){
            need(::lseek(file.get(),0,SEEK_SET)==0,"dispatch resource marker seek");dispatch_write(file.get(),marker);
            need(!::ftruncate(file.get(),static_cast<off_t>(marker.size())),"dispatch resource marker size");
        }
        if(cut){cut(PublishStep::written);}
        need(!::fallocate(file.get(),FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(install::max_record_bytes)),"dispatch extent allocation");
        need(!::fsync(file.get())&&!::fsync(lease)&&!::fsync(lease_.get())&&!::fsync(directory),"dispatch capacity/lease sync");
        if(!main_present){
            Fd output(::openat(directory,next.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(next_present?0:(O_CREAT|O_EXCL)),0600));
            if(!next_present){need(output.get()>=0&&!::fchmod(output.get(),0600),"dispatch manifest staging create");}
            check_owned_file(directory,next,output.get(),install::max_record_bytes);need(::lseek(output.get(),0,SEEK_SET)==0,"dispatch manifest seek");
            dispatch_write(output.get(),expected);need(!::ftruncate(output.get(),static_cast<off_t>(expected.size())),"dispatch manifest size");
            need(!::fsync(output.get()),"dispatch manifest file sync");need(!::close(output.release()),"dispatch manifest checked close");if(cut){cut(PublishStep::file_synced);}
            check_directory_lease(directory,lease,uid_,gid_);check_lease();
            need(!::syscall(SYS_renameat2,directory,next.c_str(),directory,manifest.c_str(),RENAME_NOREPLACE),"dispatch manifest no-replace");if(cut){cut(PublishStep::renamed);}
        }
        need(!::fsync(directory),"dispatch manifest directory sync");if(cut){cut(PublishStep::directory_synced);}
        need(read_dispatch_bytes(directory,manifest)==expected,"dispatch manifest readback");check_lease();check_directory_lease(directory,lease,uid_,gid_);
        check_owned_file(directory,name,file.get(),install::max_record_bytes);
        need(dispatch_extent(files::stat(file.get())),"dispatch allocated extent missing");
        return std::unique_ptr<DispatchReservation>(new DispatchReservation(*this,directory,lease,std::move(file),name,entry.bytes,manifest,expected));
    }

    // Existing resources only: no allocation, ledger repair or grant on recovery.
    std::unique_ptr<DispatchReservation> reopen_activation_dispatch(std::uint32_t generation,int directory,int lease) const {
        need(!publication_||!publication_->logical_storage(),"mapped protocol2 witness is not composed");
        const auto state=scan();need(disarm_==DisarmPolicy::required&&state.latest_activation&&state.latest_activation->intent.generation==generation&&
            state.latest_activation->intent.version==2,"dispatch recovery requires intent2");
        const auto& entry=*state.latest_activation;const Leaf leaf{generation,Kind::activation_receipt};
        need(entry.receipt||!state.staging||*state.staging==leaf,"dispatch recovery foreign staging");
        check_directory_lease(directory,lease,uid_,gid_);const auto parent=files::stat(directory),journal=files::stat(directory_.get());
        need(parent.st_dev==journal.st_dev&&parent.st_ino!=journal.st_ino,"dispatch recovery distinct same-filesystem root");
        const auto known=dispatch_resources(directory);need(known.contains(entry.intent.operation),"dispatch recovery manifest missing");
        const auto prefix="dispatch-"+entry.intent.operation,name=prefix+".reserve",manifest=prefix+".json";
        need(dispatch_absent(directory,prefix+".next"),"dispatch recovery incomplete manifest");
        const bool staged=state.staging&&*state.staging==leaf,committed=entry.receipt.has_value();
        need(!(staged&&committed),"dispatch recovery duplicate receipt");
        const bool source=!dispatch_absent(directory,name);need(source!=static_cast<bool>(staged||committed),"dispatch recovery ambiguous/missing inode");
        const int location=source?directory:directory_.get();const auto actual_name=source?name:leaf.name(staged);
        Fd file(::openat(location,actual_name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
        check_owned_file(location,actual_name,file.get(),install::max_record_bytes);
        const auto expected=dispatch_manifest(entry,directory,lease,file.get());
        need(read_dispatch_bytes(directory,manifest)==expected,"dispatch recovery manifest identity changed");
        const auto payload=read_dispatch_bytes(location,actual_name);const auto old=activation::decode_receipt(payload);
        const bool complete=old&&activation::matches(entry.bytes,*old)&&activation::encode(*old)==payload;
        if(source){need(payload==activation::dispatch_pending(entry.bytes),"dispatch recovery unpublished marker changed");}
        else if(committed){need(complete&&entry.receipt==old,"dispatch recovery committed receipt mismatch");}
        else{need(complete||activation::matches_dispatch(entry.bytes,payload)||install::Json::parse(payload,nullptr,false).is_discarded(),"dispatch recovery foreign witness");}
        need(complete||dispatch_extent(files::stat(file.get())),"dispatch recovery pending extent missing");
        check_lease();check_directory_lease(directory,lease,uid_,gid_);check_owned_file(location,actual_name,file.get(),install::max_record_bytes);
        auto result=std::unique_ptr<DispatchReservation>(new DispatchReservation(*this,directory,lease,std::move(file),name,entry.bytes,manifest,expected));
        result->published_=!source;result->consumed_=complete;return result;
    }

    // Explicit mapped resource path: never silently ignores raw-bank FD args.
    std::unique_ptr<DispatchReservation> open_mapped_dispatch(std::uint32_t generation,bool recovering=false,rauc_record_publication::Work work={}) const {
        need(publication_&&publication_->logical_storage()&&publication_->logical_dispatch(),"mapped dispatch profile unavailable");
        const auto state=scan();
        need(disarm_==DisarmPolicy::required&&state.latest_activation&&state.latest_activation->intent.generation==generation&&
             state.latest_activation->intent.version==2,"mapped dispatch activation scope");
        if(!recovering){need(!state.latest_activation->receipt&&!state.staging,"mapped dispatch requires ungranted intent");}
        auto resource=publication_->reserve_dispatch(state.latest_activation->bytes,recovering,work);
        need(bool(resource),"mapped dispatch missing resource");
        resource->check(directory_.get(),lease_.get(),uid_,gid_,state.latest_activation->bytes,work);
        return std::unique_ptr<DispatchReservation>(new DispatchReservation(std::move(resource)));
    }

    Begin prepare_activation_dispatch(std::uint32_t generation,DispatchReservation* capacity=nullptr,rauc_record_publication::Work work={}) const {
        if(publication_&&publication_->logical_storage()){
            const auto state=scan();
            need(publication_->logical_dispatch()&&capacity&&capacity->mapped_&&state.latest_activation&&
                 state.latest_activation->intent.generation==generation&&state.latest_activation->intent.version==2&&
                 !state.latest_activation->receipt,"mapped dispatch requires pending protocol2 and actual resource");
            capacity->mapped_->check(directory_.get(),lease_.get(),uid_,gid_,state.latest_activation->bytes,work);
            return capacity->mapped_->publish_marker(cut_,work)?Begin::published:Begin::already_recorded;
        }
        need(!capacity||!capacity->mapped_,"mapped resource cannot be used by raw journal");
        const auto state=scan();
        need(disarm_==DisarmPolicy::required&&state.latest_activation&&state.latest_activation->intent.generation==generation&&
            state.latest_activation->intent.version==2&&!state.latest_activation->receipt,"dispatch requires pending protocol2 intent");
        const Leaf leaf{generation,Kind::activation_receipt};const auto stage=leaf.name(true);
        if(state.staging){
            need(*state.staging==leaf,"dispatch foreign staging");(void)read(stage,true);sync();return Begin::already_recorded;
        }
        need(state.durable_entries()<max_entries,"dispatch witness capacity");check_lease();
        if(capacity){
            need(!capacity->published_&&capacity->intent_==state.latest_activation->bytes,"dispatch resource intent mismatch");
            need(files::same(files::stat(capacity->journal_.get()),files::stat(directory_.get()))&&
                files::same(files::stat(capacity->journal_lease_.get()),files::stat(lease_.get())),"dispatch resource global owner changed");
            check_directory_lease(capacity->directory_.get(),capacity->lease_.get(),uid_,gid_);
            check_owned_file(capacity->directory_.get(),capacity->name_,capacity->file_.get(),install::max_record_bytes);
            const auto actual=files::stat(capacity->file_.get());need(actual.st_dev==capacity->identity_.st_dev&&actual.st_ino==capacity->identity_.st_ino,"dispatch resource file changed");
            need(dispatch_extent(actual),"dispatch retained extent missing");
            const auto marker=activation::dispatch_pending(state.latest_activation->bytes);
            need(read_dispatch_bytes(capacity->directory_.get(),capacity->manifest_name_)==capacity->manifest_,"dispatch live manifest changed");
            need(read_dispatch_bytes(capacity->directory_.get(),capacity->name_)==marker,"dispatch prepared marker changed");point(PublishStep::created);point(PublishStep::written);
            need(!::fsync(capacity->file_.get()),"dispatch retained file sync");point(PublishStep::file_synced);check_lease();
            check_directory_lease(capacity->directory_.get(),capacity->lease_.get(),uid_,gid_);
            check_owned_file(capacity->directory_.get(),capacity->name_,capacity->file_.get(),install::max_record_bytes);
            need(!::syscall(SYS_renameat2,capacity->directory_.get(),capacity->name_.c_str(),directory_.get(),stage.c_str(),RENAME_NOREPLACE),"dispatch reserved inode move");
            capacity->published_=true;point(PublishStep::renamed);sync();need(!::fsync(capacity->directory_.get()),"dispatch source removal sync");point(PublishStep::directory_synced);
            check_dispatch_identity(*capacity,state.latest_activation->bytes,stage);
            need(dispatch_extent(files::stat(capacity->file_.get()))&&read(stage,true)==marker,"dispatch reserved witness readback");return Begin::published;
        }
        Fd file(::openat(directory_.get(),stage.c_str(),O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600));
        need(file.get()>=0&&!::fchmod(file.get(),0600),"dispatch witness create");point(PublishStep::created);
        boot_effect_lab::write_all(file.get(),activation::dispatch_pending(state.latest_activation->bytes));point(PublishStep::written);
        need(!::fsync(file.get()),"dispatch witness sync");point(PublishStep::file_synced);check_lease();sync();point(PublishStep::directory_synced);
        return Begin::published;
    }

    // Read-only check for the serial coordinator while its sole writer still
    // awaits the first grant. This does not prove absence of a prior effect
    // after restart, and must never be used as a recovery retry decision.
    void check_pending_activation_dispatch(const DispatchReservation& capacity,rauc_record_publication::Work work={}) const {
        const auto state=scan();
        check_pending_activation_dispatch(capacity,state,work);
    }
    // Caller has just obtained this snapshot under the same owner; no
    // publication, callback or effect may intervene before this check.
    void check_pending_activation_dispatch(const DispatchReservation& capacity,const State& state,
                                            rauc_record_publication::Work work={}) const {
        need(state.latest_activation&&!state.latest_activation->receipt&&state.latest_activation->intent.version==2&&
             state.staging&&*state.staging==Leaf{state.latest_activation->intent.generation,Kind::activation_receipt}&&
             capacity.published()&&!capacity.consumed(),"pending dispatch concrete scope");
        const auto& bytes=state.latest_activation->bytes;
        if(capacity.mapped_){
            need(publication_&&publication_->logical_dispatch(),"pending mapped dispatch owner");
            // scan() already validated the bound marker bytes and original
            // session inventory. Keep the concrete resource on that publisher.
            capacity.mapped_->check_pinned_owner(*publication_,directory_.get(),lease_.get(),uid_,gid_,bytes,work);
        }else{
            check_dispatch_identity(capacity,bytes,state.staging->name(true));
            need(activation::matches_dispatch(bytes,read(state.staging->name(true),true)),"pending dispatch marker changed");
        }
    }

    activation::Receipt complete_activation(std::uint32_t generation, std::string_view boot, install::Slot running,
                                            const install::NorStamp& observed, bool quiesced, bool recovered,const DispatchReservation* capacity=nullptr,
                                            rauc_record_publication::Work work={}) const {
        const auto state = scan();
        need(state.latest_activation && state.latest_activation->intent.generation == generation, "unknown activation intent");
        const auto& entry = *state.latest_activation;
        if(publication_&&publication_->logical_storage()&&entry.intent.version==2){
            need(publication_->logical_dispatch()&&capacity&&capacity->mapped_,"mapped activation requires concrete dispatch resource");
            capacity->mapped_->check(directory_.get(),lease_.get(),uid_,gid_,entry.bytes,work);
            const auto receipt=activation::observe(entry.bytes,boot,running,observed,quiesced,recovered);
            need(receipt.has_value(),"mapped activation readback unresolved");
            if(entry.receipt){
                need(entry.receipt->outcome==receipt->outcome,"mapped activation receipt conflicts with readback");
                capacity->mapped_->finish(read(Leaf{generation,Kind::activation_receipt}.name()),{},work);return *entry.receipt;
            }
            need(state.staging&&*state.staging==Leaf{generation,Kind::activation_receipt},"mapped activation missing durable dispatch marker");
            capacity->mapped_->finish(activation::encode(*receipt),cut_,work);check_lease();return *receipt;
        }
        need(!capacity||!capacity->mapped_,"mapped resource cannot be used by raw/protocol1 journal");
        if(capacity){check_dispatch_identity(*capacity,entry.bytes,Leaf{generation,Kind::activation_receipt}.name(!entry.receipt.has_value()));}
        const auto receipt = activation::observe(entry.bytes, boot, running, observed, quiesced, recovered);
        need(receipt.has_value(), "activation readback unresolved");
        if (entry.receipt) {
            need(capacity?entry.receipt->outcome==receipt->outcome:entry.receipt==receipt,"activation receipt conflict");
            confirm_record({generation,Kind::activation_receipt});
            sync();
            if(capacity){capacity->consumed_=true;check_dispatch_identity(*capacity,entry.bytes,Leaf{generation,Kind::activation_receipt}.name());}
            return *entry.receipt;
        }
        need(state.durable_entries() < max_entries, "activation receipt capacity");
        const auto bytes = activation::encode(*receipt);
        if(entry.intent.version==2){
            need(receipt->outcome!=activation::Readback::activated||state.staging.has_value(),"protocol2 effect without dispatch witness");
            if(state.staging){
                const Leaf leaf{generation,Kind::activation_receipt};need(*state.staging==leaf,"activation receipt foreign staging");
                const auto previous=read(leaf.name(true),true);const auto parsed=install::Json::parse(previous,nullptr,false);
                const auto old=activation::decode_receipt(previous);
                need(parsed.is_discarded()||activation::matches_dispatch(entry.bytes,previous)||
                    (old&&activation::matches(entry.bytes,*old)&&old->outcome==receipt->outcome),"activation witness scope changed");
                if(capacity&&old&&activation::encode(*old)==previous){
                    publish_activation_receipt(leaf,previous,capacity,true);return *old;
                }
                if(capacity){need(dispatch_extent(files::stat(capacity->file_.get())),"activation recovery pending extent missing");}
                publish_activation_receipt(leaf,bytes,capacity);return *receipt;
            }
        }
        publish({generation, Kind::activation_receipt}, bytes, state, [&](std::string_view staging) {
            if (bytes.starts_with(staging)) { return true; }
            const auto previous = activation::decode_receipt(staging);
            return recovered && previous && previous->outcome == receipt->outcome && activation::matches(entry.bytes, *previous);
        });
        return *receipt;
    }

    DisarmBegin prepare_disarm(const disarm::Intent& intent, const install::NorStamp& preimage) const {
        need(disarm_ == DisarmPolicy::required, "disarm journal requires explicit policy");
        const auto bytes = disarm::encode(intent);
        const auto state = scan();
        if (state.latest_disarm && state.latest_disarm->intent.generation == intent.generation) {
            need(state.latest_disarm->bytes == bytes, "disarm journal intent conflict");
            confirm_record({intent.generation,Kind::disarm_intent},bytes);
            sync();
            return DisarmBegin::already_recorded;
        }
        need((!state.latest || state.latest->receipt) && (!state.latest_activation || state.latest_good) && intent.generation == next_generation(state) &&
             (intent.generation == 1 || state.latest_good) &&
             state.durable_entries() <= max_entries - 7 && preimage == intent.before, "disarm journal preimage or capacity");
        if (state.latest_good) {
            need(intent.source == state.latest_good->value.running &&
                 intent.source_confirmation_sha256 == good::record::sha(state.latest_good->bytes) &&
                 good::matches_boot(state.latest_good->value, intent.boot, intent.source, preimage), "disarm current last-good scope");
        }
        if(publication_){publication_->check_fixed_health_install();}
        publish({intent.generation, Kind::disarm_intent}, bytes, state,
                [&](std::string_view staging) { return bytes.starts_with(staging); });
        return intent.before.target_attempts ? DisarmBegin::write_required : DisarmBegin::already_disabled;
    }

    disarm::Receipt complete_disarm(std::uint32_t generation, std::string_view boot, install::Slot running,
                                   const install::NorStamp& observed, bool quiesced, bool recovered) const {
        const auto state = scan();
        need(state.latest_disarm && state.latest_disarm->intent.generation == generation, "disarm journal unknown intent");
        const auto& entry = *state.latest_disarm;
        const auto result = disarm::observe(entry.bytes, boot, running, observed, quiesced, recovered);
        need(result.has_value(), "disarm journal readback unresolved");
        if (entry.receipt) {
            need(entry.receipt == result, "disarm journal receipt conflict");
            confirm_record({generation,Kind::disarm_receipt});
            sync();
            return *result;
        }
        const auto bytes = disarm::encode(*result);
        need(state.durable_entries() < max_entries, "disarm journal receipt capacity");
        publish({generation, Kind::disarm_receipt}, bytes, state, [&](std::string_view staging) {
            if (bytes.starts_with(staging)) { return true; }
            const auto previous = disarm::decode_receipt(staging);
            return previous && recovered && previous->outcome == result->outcome && disarm::matches(entry.bytes, *previous);
        });
        return *result;
    }

    Begin prepare(const install::Intent& intent, const install::Observation& preimage) const {
        const auto bytes = install::encode_intent(intent);
        const auto state = scan();
        if (state.latest && state.latest->intent.generation == intent.generation) {
            need(state.latest->bytes == bytes, "install journal intent conflict");
            confirm_record({intent.generation,Kind::intent},bytes);
            sync();
            return Begin::already_recorded;
        }
        need(!state.latest || state.latest->receipt.has_value(), "install journal unresolved predecessor");
        const auto& predecessor = state.latest_good ? state.latest_good : state.previous_good;
        if (predecessor) {
            need(intent.source == predecessor->value.running && intent.source_sha256 == predecessor->value.source_sha256 &&
                 intent.target_before_sha256 == predecessor->value.other_sha256, "install preimage differs from last-good pair");
        }
        need(disarm_ == DisarmPolicy::model_only || (state.latest_disarm && state.latest_disarm->receipt &&
             disarm::permits_install(state.latest_disarm->bytes, *state.latest_disarm->receipt, intent, bytes)),
             "install journal intent lacks verified disarm");
        need(intent.generation == next_generation(state) && state.durable_entries() <= max_entries - 2,
             "install journal next generation or capacity");
        need(intent.boot == preimage.boot && install::classify(intent, preimage, true) == install::Readback::unchanged,
             "install journal live preimage");
        if(publication_){publication_->check_fixed_health_install();}
        const Leaf leaf{intent.generation, Kind::intent};
        publish(leaf, bytes, state, [&](std::string_view staging) { return replaceable_staging(leaf, bytes, staging, state, preimage); });
        return Begin::published;
    }

    install::Receipt complete(std::uint32_t generation, const install::Observation& readback,
                              bool child_quiesced, bool recovered) const {
        const auto state = scan();
        need(state.latest && state.latest->intent.generation == generation, "install journal unknown pending intent");
        const auto result = install::make_receipt(state.latest->bytes, readback, child_quiesced, recovered);
        need(result.has_value(), "install journal readback unresolved");
        if (state.latest->receipt) {
            need(state.latest->receipt == result, "install journal receipt conflict");
            confirm_record({generation,Kind::receipt});
            sync();
            return *result;
        }
        need(state.durable_entries() < max_entries, "install journal receipt capacity");
        const auto bytes = install::encode_receipt(*result);
        const Leaf leaf{generation, Kind::receipt};
        publish(leaf, bytes, state, [&](std::string_view staging) { return replaceable_staging(leaf, bytes, staging, state, readback); });
        return *result;
    }

private:
    struct CloseDirectory {
        void operator()(DIR* dir) const { (void)::closedir(dir); }
    };

    static void check_directory_lease(int directory_fd,int lease_fd,unsigned uid,unsigned gid) {
        const auto directory = files::stat(directory_fd);
        const auto lease = files::stat(lease_fd);
        struct stat named{};
        need(S_ISDIR(directory.st_mode) && directory.st_uid == uid && directory.st_gid == gid &&
             (directory.st_mode & 07777) == 0700 &&
             !::fstatat(directory_fd, "owner.lock", &named, AT_SYMLINK_NOFOLLOW) && files::same(lease, named) &&
             S_ISREG(lease.st_mode) && lease.st_uid == uid && lease.st_gid == gid &&
             lease.st_nlink == 1 && (lease.st_mode & 07777) == 0600 && lease.st_size == 0 &&
             !::flock(lease_fd, LOCK_EX | LOCK_NB), "install journal owner lease");
    }
    void check_lease() const {
        check_directory_lease(directory_.get(),lease_.get(),uid_,gid_);
        if(publication_&&publication_->logical_storage()){publication_->check_owner(directory_.get(),lease_.get(),uid_,gid_);}
    }
    static bool dispatch_absent(int directory,const std::string& name) {
        struct stat value{};if(!::fstatat(directory,name.c_str(),&value,AT_SYMLINK_NOFOLLOW)){return false;}
        need(errno==ENOENT,"dispatch recovery lookup");return true;
    }
    std::string dispatch_manifest(const ActivationEntry& entry,int directory,int lease,int file) const {
        const auto node=[](const struct stat& value){return install::Json::array({static_cast<std::uint64_t>(value.st_dev),static_cast<std::uint64_t>(value.st_ino)});};
        return install::Json{{"format","sbk.edge.qemu.activation-capacity"},{"version",1},{"generation",entry.intent.generation},{"operation",entry.intent.operation},
            {"intent_sha256",install::record::sha(entry.bytes)},{"capacity",install::max_record_bytes},{"file",node(files::stat(file))},
            {"resource_root",node(files::stat(directory))},{"resource_lock",node(files::stat(lease))},
            {"journal_root",node(files::stat(directory_.get()))},{"journal_lock",node(files::stat(lease_.get()))}}.dump()+'\n';
    }
    void check_owned_file(int directory,const std::string& name,int descriptor,std::size_t limit) const {
        const auto stamp=files::stat(descriptor);struct stat named{};
        need(S_ISREG(stamp.st_mode)&&stamp.st_uid==uid_&&stamp.st_gid==gid_&&(stamp.st_mode&07777)==0600&&stamp.st_nlink==1&&
            stamp.st_size>=0&&static_cast<std::uint64_t>(stamp.st_size)<=limit&&
            !::fstatat(directory,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)&&files::same(stamp,named),"dispatch file protection/identity");
    }
    void check_dispatch_identity(const DispatchReservation& capacity,std::string_view intent,const std::string& name) const {
        need(capacity.intent_==intent&&files::same(files::stat(capacity.journal_.get()),files::stat(directory_.get()))&&
            files::same(files::stat(capacity.journal_lease_.get()),files::stat(lease_.get())),"dispatch capacity owner/intent changed");
        check_directory_lease(capacity.directory_.get(),capacity.lease_.get(),uid_,gid_);
        need(read_dispatch_bytes(capacity.directory_.get(),capacity.manifest_name_)==capacity.manifest_,"dispatch capacity manifest changed");
        check_owned_file(directory_.get(),name,capacity.file_.get(),install::max_record_bytes);const auto actual=files::stat(capacity.file_.get());
        need(actual.st_dev==capacity.identity_.st_dev&&actual.st_ino==capacity.identity_.st_ino,"dispatch consumed inode changed");
    }
    std::string read_dispatch_bytes(int directory,const std::string& name) const {
        Fd file(::openat(directory,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));check_owned_file(directory,name,file.get(),install::max_record_bytes);
        const auto before=files::stat(file.get());std::string bytes(static_cast<std::size_t>(before.st_size),'\0');std::size_t offset=0;unsigned interrupted=0;
        while(offset<bytes.size()){
            const auto count=::pread(file.get(),bytes.data()+offset,bytes.size()-offset,static_cast<off_t>(offset));
            if(count<0&&errno==EINTR&&++interrupted<32){continue;}need(count>0&&static_cast<std::size_t>(count)<=bytes.size()-offset,"dispatch read");
            offset+=static_cast<std::size_t>(count);interrupted=0;
        }
        need(files::same(before,files::stat(file.get())),"dispatch bytes changed");check_owned_file(directory,name,file.get(),install::max_record_bytes);
        need(!::close(file.release()),"dispatch read checked close");return bytes;
    }
    static void dispatch_write(int descriptor,std::string_view bytes) {
        unsigned interrupted=0;while(!bytes.empty()){
            const auto count=::write(descriptor,bytes.data(),bytes.size());if(count<0&&errno==EINTR&&++interrupted<32){continue;}
            need(count>0&&static_cast<std::size_t>(count)<=bytes.size(),"dispatch bounded write");bytes.remove_prefix(static_cast<std::size_t>(count));interrupted=0;
        }
    }
    static bool dispatch_extent(const struct stat& value) {
        return value.st_blocks>=0&&static_cast<std::uint64_t>(value.st_blocks)>=(install::max_record_bytes+511U)/512U;
    }
    static void validate_marker_prefix(std::string_view bytes,std::string_view marker) {
        const auto zero=bytes.find('\0');const auto prefix=bytes.substr(0,zero);
        need(marker.starts_with(prefix)&&(zero==bytes.npos||std::all_of(bytes.begin()+static_cast<std::ptrdiff_t>(zero),bytes.end(),[](char c){return c=='\0';})),"dispatch foreign unpublished payload");
    }
    std::set<std::string> dispatch_resources(int directory) const {
        const int descriptor=::openat(directory,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);need(descriptor>=0,"dispatch resource scan");
        std::unique_ptr<DIR,CloseDirectory> stream(::fdopendir(descriptor));if(!stream){(void)::close(descriptor);need(false,"dispatch resource stream");}
        std::set<std::string> operations;std::size_t entries=0;
        for(;;){errno=0;const auto* entry=::readdir(stream.get());if(!entry){need(errno==0,"dispatch resource readdir");break;}
            const std::string name(entry->d_name);if(name=="."||name==".."){continue;}
            need(++entries<=dispatch_capacity_limit*3+1,"dispatch resource entry limit");
            if(name!="owner.lock"){
                need(name.starts_with("dispatch-")&&name.size()>41&&install::record::hex(std::string_view(name).substr(9,32),32)&&
                    (name.substr(41)==".reserve"||name.substr(41)==".json"||name.substr(41)==".next"),"dispatch unknown resource name");
                operations.insert(name.substr(9,32));need(operations.size()<=dispatch_capacity_limit,"dispatch resource job limit");
            }
            Fd file(::openat(directory,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));check_owned_file(directory,name,file.get(),install::max_record_bytes);
        }return operations;
    }

    std::string read(const std::string& name, bool staging = false) const {
        if(auto mapped=rauc_record_publication::logical_read(publication_,directory_.get(),name)){return *mapped;}
        return read_physical(name,staging);
    }
    std::string read_physical(const std::string& name,bool staging=false) const {
        const auto fd = files::open_file(directory_.get(), name.c_str());
        const auto stamp = files::stat(fd.get());
        need(S_ISREG(stamp.st_mode) && stamp.st_uid == uid_ && stamp.st_gid == gid_ && stamp.st_nlink == 1 &&
             (stamp.st_mode & 07777) == 0600 && stamp.st_size >= (staging ? 0 : 1) &&
             static_cast<std::uint64_t>(stamp.st_size) <= install::max_record_bytes, "install journal file protection");
        std::string bytes(static_cast<std::size_t>(stamp.st_size), '\0');
        struct stat named{};
        need(files::read_at(fd.get(), 0, {reinterpret_cast<unsigned char*>(bytes.data()), bytes.size()}) &&
             files::same(stamp, files::stat(fd.get())) &&
             !::fstatat(directory_.get(), name.c_str(), &named, AT_SYMLINK_NOFOLLOW) && files::same(stamp, named),
             "install journal read changed");
        return bytes;
    }

    State scan() const {
        check_lease();
        const int descriptor = ::openat(directory_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        need(descriptor >= 0, "install journal directory scan");
        std::unique_ptr<DIR, CloseDirectory> stream(::fdopendir(descriptor));
        if (!stream) { (void)::close(descriptor); need(false, "install journal directory stream"); }
        HistoryIndex index(disarm_, fallback_);std::vector<std::string> names;
        for (;;) {
            errno = 0;
            const auto* entry = ::readdir(stream.get());
            if (!entry) { need(errno == 0, "install journal directory read"); break; }
            const std::string_view name(entry->d_name);
            if (name == "." || name == "..") { continue; }
            need(names.size()<max_entries,"install journal physical scan cap");names.emplace_back(name);
        }
        // One owned logical view for this serial scan. Re-reading the entire
        // pool for every cross-reference made one history scan quadratic.
        const auto logical=publication_&&publication_->logical_storage()?publication_->logical_records():rauc_record_publication::Records{};
        std::optional<rauc_record_publication::HealthCheckpointView> health;
        if(publication_){
            const auto committed=publication_->committed_health_checkpoint();
            if(committed){health.emplace(*committed);}
        }
        if(health){
            need(publication_->logical_storage(),"health checkpoint requires logical storage");
            for(const auto& [name,bytes]:health->boundary.witnesses()){
                need(logical.contains(name)&&logical.at(name)==bytes,"health checkpoint journal witness changed");
            }
        }
        for(const auto& name:names){need(!logical.contains(name),"duplicate logical/physical install record");index.add(name);}
        for(const auto& [name,bytes]:logical){(void)bytes;if(!health||!health->boundary.witnesses().contains(name)){index.add(name);}}
        const auto lookup = [&](const std::string& name) {
            const auto found=logical.find(name);return found!=logical.end()?found->second:read_physical(name);
        };
        const auto checkpoint = publication_ ? publication_->committed_checkpoint() : std::nullopt;
        if(health){
            need(!checkpoint||health->boundary.state().latest->intent.generation>checkpoint->generation,
                 "health checkpoint overlaps retired lineage");
            return index.verify_after_health_checkpoint(health->boundary,lookup);
        }
        return checkpoint ? index.verify_after_checkpoint(checkpoint->boundary, lookup) : index.verify(lookup);
    }

    bool exists(const std::string& name) const {
        if(rauc_record_publication::logical_read(publication_,directory_.get(),name)){return true;}
        struct stat named{};if(!::fstatat(directory_.get(),name.c_str(),&named,AT_SYMLINK_NOFOLLOW)){return true;}
        need(errno==ENOENT,"install journal lookup");return false;
    }
    void confirm_record(const Leaf& leaf,const std::string& bytes) const {
        if(publication_&&publication_->logical_storage()){
            (void)publication_->publish(leaf.name(),bytes,[](std::string_view){return false;},{});
        }
    }
    void confirm_record(const Leaf& leaf) const {
        if(publication_&&publication_->logical_storage()){confirm_record(leaf,read(leaf.name()));}
    }

    void sync() const { need(!::fsync(directory_.get()), "install journal directory sync"); }
    void point(PublishStep step) const { if (cut_) { cut_(step); } }

    // Protocol2 keeps the named witness present until the terminal rename.
    // In-place writes are allowed only for staging, never committed records.
    void publish_activation_receipt(const Leaf& leaf,const std::string& bytes,const DispatchReservation* capacity=nullptr,bool preserve=false) const {
        need(!publication_||!publication_->logical_storage(),"mapped protocol2 witness is not composed");
        check_lease();const auto stage=leaf.name(true),target=leaf.name();
        Fd file(::openat(directory_.get(),stage.c_str(),(preserve?O_RDONLY:O_RDWR)|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW));
        need(file.get()>=0,"activation witness open");const auto stamp=files::stat(file.get());struct stat named{};
        need(S_ISREG(stamp.st_mode)&&stamp.st_uid==uid_&&stamp.st_gid==gid_&&stamp.st_nlink==1&&(stamp.st_mode&07777)==0600&&
            stamp.st_size>=0&&static_cast<std::uint64_t>(stamp.st_size)<=install::max_record_bytes&&
            !::fstatat(directory_.get(),stage.c_str(),&named,AT_SYMLINK_NOFOLLOW)&&files::same(stamp,named),"activation witness protection");
        need(bytes.size()<=install::max_record_bytes,"activation receipt capacity limit");point(PublishStep::created);
        if(preserve){need(read(stage,true)==bytes,"activation complete staged receipt changed");}
        else{
            dispatch_write(file.get(),bytes);
            if(files::stat(file.get()).st_size>static_cast<off_t>(bytes.size())){need(!::ftruncate(file.get(),static_cast<off_t>(bytes.size())),"activation receipt final size");}
        }
        if(capacity){capacity->consumed_=true;}point(PublishStep::written);
        need(!::fsync(file.get()),"activation receipt stage sync");point(PublishStep::file_synced);check_lease();
        check_owned_file(directory_.get(),stage,file.get(),install::max_record_bytes);
        need(read(stage,true)==bytes,"activation receipt staged bytes changed");
        need(!::syscall(SYS_renameat2,directory_.get(),stage.c_str(),directory_.get(),target.c_str(),RENAME_NOREPLACE),"activation receipt no-replace publish");
        point(PublishStep::renamed);sync();point(PublishStep::directory_synced);
        check_owned_file(directory_.get(),target,file.get(),install::max_record_bytes);
        need(read(target)==bytes,"activation receipt committed bytes changed");
    }

    bool replaceable_staging(const Leaf& leaf, std::string_view bytes, std::string_view staging, const State& state,
                             const install::Observation& observed) const {
        if (bytes.starts_with(staging)) { return true; }
        if (leaf.kind == Kind::receipt) {
            const auto previous = install::decode_receipt(staging);
            const auto current = install::decode_receipt(bytes);
            return previous && current && state.latest && current->recovered && previous->outcome == current->outcome &&
                install::matches(state.latest->bytes, *previous);
        }
        auto previous = install::decode_intent(staging);
        const auto current = install::decode_intent(bytes);
        if (!previous || !current || install::classify(*previous, observed, true) != install::Readback::unchanged) {
            return false;
        }
        // Only a freshly admitted write can replace an unpublished intent.
        // Compare all immutable bindings after accounting for the new witness.
        previous->boot = current->boot;
        previous->nor_before = current->nor_before;
        previous->inventory_sha256 = current->inventory_sha256;
        return *previous == *current;
    }

    template<class CanReplaceStage>
    void publish(const Leaf& leaf, const std::string& bytes, const State& state, CanReplaceStage can_replace_stage) const {
        check_lease();
        need(!bytes.empty() && bytes.size() <= install::max_record_bytes, "install journal publish bounds");
        const auto stage = leaf.name(true), target = leaf.name();
        if(publication_){
            if(state.staging){need(*state.staging==leaf&&can_replace_stage(read(stage,true)),"reserved install staging disagrees");}
            publication_->check_owner(directory_.get(),lease_.get(),uid_,gid_);
            (void)publication_->publish(target,bytes,can_replace_stage,cut_);check_lease();return;
        }
        if (state.staging) {
            need(*state.staging == leaf && can_replace_stage(read(stage, true)),
                 "install journal staging disagrees");
            need(!::unlinkat(directory_.get(), stage.c_str(), 0), "install journal remove own staging");
            sync();
        }
        Fd file(::openat(directory_.get(), stage.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
        need(file.get() >= 0 && !::fchmod(file.get(), 0600), "install journal create staging");
        point(PublishStep::created);
        boot_effect_lab::write_all(file.get(), bytes);
        point(PublishStep::written);
        need(!::fsync(file.get()), "install journal file sync");
        point(PublishStep::file_synced);
        check_lease();
        need(!::syscall(SYS_renameat2, directory_.get(), stage.c_str(), directory_.get(), target.c_str(), RENAME_NOREPLACE),
             "install journal no-replace publish");
        point(PublishStep::renamed);
        sync();
        point(PublishStep::directory_synced);
    }

    Fd directory_, lease_;
    unsigned uid_, gid_;
    DisarmPolicy disarm_;
    Cut cut_;
    FallbackPolicy fallback_;
    rauc_record_publication::Publisher* publication_{};
    std::shared_ptr<rauc_record_publication::Publisher> publication_owner_;
};

}  // namespace sbk::edge::rauc_install_journal
