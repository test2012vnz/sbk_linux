#pragma once

#include "rauc_health_plan_record.hpp"
#include "rauc_install_journal.hpp"

#include <chrono>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::rauc_health_plan_journal {
namespace plans = rauc_health_plan_record;
namespace install = rauc_install_journal;
namespace record = boot_effect_record;
namespace files = root_reader_source;
namespace publication = rauc_record_publication;
using boot_effect_lab::Fd;
using boot_effect_lab::need;
using plans::Json;

inline std::string name(std::string_view operation, bool staging = false) {
    need(record::hex(operation, 32), "health plan operation");
    return "health-plan-" + std::string(operation) + (staging ? ".next" : ".json");
}

enum class IntentStagePolicy { discard_legacy,preserve_reserved };
class Journal {
public:
    using Cut = std::function<void(install::PublishStep)>;
    Journal(int directory, int lease, unsigned uid = 0, unsigned gid = 0, Cut cut = {},
            install::FallbackPolicy fallback = install::FallbackPolicy::reject,rauc_record_publication::Publisher* publication=nullptr)
        : directory_(::fcntl(directory, F_DUPFD_CLOEXEC, 3)), lease_(::fcntl(lease, F_DUPFD_CLOEXEC, 3)),
          uid_(uid), gid_(gid), cut_(std::move(cut)), fallback_(fallback),publication_(publication) { check_lease(); }

    std::string intent_bytes(std::string_view operation) const { check_lease(); return read(prefix(operation) + "intent.json"); }
    std::optional<Json> receipt(std::string_view operation) const { return terminal(operation, record::Kind::receipt); }
    std::optional<Json> outcome(std::string_view operation) const { return terminal(operation, record::Kind::no_effect); }

    install::Begin publish_intent(const Json& intent) const {
        return with_read_phase([&](const Journal& scoped) { return scoped.publish_intent_impl(intent); });
    }
    install::Begin publish_receipt(const Json& value) const {
        return with_read_phase([&](const Journal& scoped) { return scoped.publish_receipt_impl(value); });
    }
    install::Begin prepare_native(const Json& intent, const plans::NorStamp& before,
                                   const plans::NorStamp& after, plans::Slot running) const {
        return with_read_phase([&](const Journal& scoped) { return scoped.prepare_native_impl(intent,before,after,running); });
    }

private:
    class NativePlanDiagnostic final {
    public:
        explicit NativePlanDiagnostic(bool rolling) noexcept :rolling_(rolling) {}
        void checking(const char* phase) noexcept { phase_=phase; }
        ~NativePlanDiagnostic() noexcept {
            if(!rolling_ || std::uncaught_exceptions()<=exceptions_ || failures_>=16U){return;}
            ++failures_;
            const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started_).count();
            (void)std::fprintf(stderr,"rolling health plan failed phase=%s elapsed_us=%lld\n",phase_,static_cast<long long>(elapsed));
        }
    private:
        const bool rolling_;
        const int exceptions_=std::uncaught_exceptions();
        const std::chrono::steady_clock::time_point started_=std::chrono::steady_clock::now();
        const char* phase_="intent_read";
        inline static thread_local unsigned failures_{};
    };

    install::Begin publish_intent_impl(const Json& intent) const {
        need(record::parse(intent.dump(), record::Kind::intent) && intent.at("version") == 5, "planned health intent version");
        const auto operation = intent.at("operation").get<std::string>();
        need(!receipt(operation) && !outcome(operation), "health intent already terminal");
        return publish(prefix(operation) + "intent", intent.dump() + '\n');
    }

    install::Begin publish_receipt_impl(const Json& value) const {
        need(record::parse(value.dump(), record::Kind::receipt) && value.at("version") == 5, "planned health receipt version");
        const auto operation = value.at("operation").get<std::string>();
        const auto plan = load(operation);
        need(plan && !outcome(operation) && record::sha(value.dump() + '\n') == plan->expected.health_receipt_sha256,
             "planned health receipt exact binding");
        return publish(prefix(operation) + "receipt", value.dump() + '\n');
    }

    install::Begin prepare_native_impl(const Json& intent, const plans::NorStamp& before,
                                   const plans::NorStamp& after, plans::Slot running) const {
        NativePlanDiagnostic diagnostic(publication_&&publication_->health_window_storage());
        const auto operation = intent.at("operation").get<std::string>();
        const auto raw_intent = intent_bytes(operation);
        diagnostic.checking("intent_binding");
        need(intent.at("version") == 5 && raw_intent == intent.dump() + '\n', "prepared native exact intent");
        diagnostic.checking("journal_history");
        const auto owner = history_owner();
        const auto history = owner.snapshot();
        const auto& installed = history.latest; const auto& active = history.latest_activation; const auto& previous = history.latest_good;
        need(installed && active && (!previous || previous->value.revision < UINT32_MAX), "prepared native generation");
        diagnostic.checking("install_receipt");
        const auto installed_receipt = read(install::Leaf{installed->intent.generation, install::Kind::receipt}.name());
        diagnostic.checking("plan_binding");
        const auto plan = plans::make({installed->bytes, installed_receipt, active->bytes, raw_intent, {}}, running, before, after,
            previous ? previous->value.revision + 1U : 1U, previous ? record::sha(previous->bytes) : "");
        diagnostic.checking("plan_publish");
        return prepare(plan, history);
    }

public:
    Json recover(std::string_view operation, const plans::Observation& actual, bool child_quiesced) const {
        check_lease();
        const auto raw_intent = intent_bytes(operation);
        const auto intent = record::parse(raw_intent, record::Kind::intent);
        need(intent && intent->at("version") == 5 && intent->at("operation") == operation, "recover planned health scope");
        const auto plan = load(operation);
        if (const auto done = outcome(operation)) {
            need(!receipt(operation) && plans::matches_no_effect(raw_intent, plan, *done), "planned health existing outcome");
            return {{"phase", done->at("outcome")}, {"record", *done}};
        }
        const auto state = plan ? plans::classify(*plan, actual, child_quiesced) : plans::Readback::unresolved;
        if (state == plans::Readback::confirmed || state == plans::Readback::historical_confirmed) {
            const auto owner = history_owner();
            const auto history = owner.snapshot();
            const auto& installed = history.latest; const auto& active = history.latest_activation;
            need(installed && active, "health recovery generation");
            const auto installed_receipt = read(install::Leaf{installed->intent.generation, install::Kind::receipt}.name());
            const auto existing = receipt(operation);
            const auto receipt_bytes = existing ? read(prefix(operation) + "receipt.json") : std::string{};
            const auto resolved = plans::resolve(*plan, {installed->bytes, installed_receipt, active->bytes, raw_intent, receipt_bytes}, actual, child_quiesced);
            need(resolved.has_value(), "planned health unresolved confirmation");
            (void)publish_receipt(Json::parse(resolved->receipt));
            const auto proof = owner.record_good(plan->expected.generation, plan->expected.boot, plan->expected.running,
                plan->expected.operation, plan->expected.nor);
            need(plans::matches_completed(*plan, proof.value), "planned health recovered proof mismatch");
            return {{"phase", state == plans::Readback::historical_confirmed ? "historical_confirmed" : "confirmed"},
                    {"record", Json::parse(resolved->receipt)}, {"last_good_sha256", record::sha(proof.bytes)}};
        }
        need(!receipt(operation) && !exists(prefix(operation) + "receipt.next"), "planned health conflicting receipt");
        const auto value = plans::no_effect(raw_intent, plan, actual, child_quiesced);
        if (!plan && exists(name(operation, true))) {
            const auto stage = read(name(operation, true), true);
            const auto decoded = plans::decode(stage);
            need(decoded ? decoded->expected.operation == operation && bound_to_files(*decoded) : Json::parse(stage, nullptr, false).is_discarded(),
                 "ungranted plan staging scope");
            need(!publication_,"reserved health plan staging requires cancellation");remove(name(operation, true));
        }
        auto bytes = value.dump() + '\n';
        const auto stage = prefix(operation) + "outcome.next";
        if (exists(stage)) {
            const auto old = read(stage, true);
            const auto decoded = record::parse(old, record::Kind::no_effect);
            if (decoded) { need(plans::matches_no_effect(raw_intent, plan, *decoded), "planned outcome staged scope"); bytes = old; }
            else { need(Json::parse(old, nullptr, false).is_discarded(), "unknown complete outcome staging");if(!publication_){remove(stage);} }
        }
        (void)publish(prefix(operation) + "outcome", bytes,true);
        return {{"phase", value.at("outcome")}, {"record", Json::parse(bytes)}};
    }

    unsigned discard_ungranted_intent_stages(IntentStagePolicy policy=IntentStagePolicy::discard_legacy) const {
        check_lease(); unsigned removed{};
        for (const auto& leaf : names()) {
            if (!leaf.starts_with("healthy-") || !leaf.ends_with("-intent.next")) { continue; }
            const auto operation = leaf.substr(8, 32);
            need(leaf == prefix(operation) + "intent.next" && !exists(prefix(operation) + "intent.json") &&
                !exists(name(operation)) && !exists(name(operation, true)) && !receipt(operation) && !outcome(operation), "ungranted intent staging conflict");
            const auto bytes = read(leaf, true); const auto decoded = record::parse(bytes, record::Kind::intent);
            need(decoded ? decoded->at("version") == 5 && decoded->at("operation") == operation : Json::parse(bytes, nullptr, false).is_discarded(),
                 "ungranted intent staging protocol");
            need(!publication_&&policy==IntentStagePolicy::discard_legacy,"reserved health intent staging requires cancellation");remove(leaf); ++removed;
        }
        return removed;
    }

    std::optional<plans::Plan> load(std::string_view operation) const {
        check_lease();
        const auto leaf = name(operation);
        if (!exists(leaf)) { return {}; }
        need(!exists(name(operation,true)), "health plan committed/staging conflict");
        const auto plan = plans::decode(read(leaf));
        need(plan && plan->expected.operation == operation && bound_to_files(*plan), "health plan file binding");
        return plan;
    }

    // A plan is a prerequisite for one original grant, never a fresh grant.
    install::Begin prepare(const plans::Plan& plan) const {
        return with_read_phase([&](const Journal& scoped) {
            scoped.check_lease();
            const auto owner = scoped.history_owner();
            return scoped.prepare(plan,owner.snapshot());
        });
    }

private:
    // Borrowed only for one serial journal call under the existing owner lease.
    // Reads share an immutable view; capacity and publication always revalidate
    // through the concrete publisher. A write invalidates the view on both paths.
    class ReadPhase final : public publication::Publisher {
    public:
        explicit ReadPhase(publication::Publisher& source) : source_(source) {}
        void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override { source_.check_owner(directory,lease,uid,gid); }
        void check_completion_capacity() const override { source_.check_completion_capacity(); }
        void check_health_completion_capacity(std::string_view operation) const override { source_.check_health_completion_capacity(operation); }
        bool logical_storage() const noexcept override { return source_.logical_storage(); }
        bool logical_dispatch() const noexcept override { return source_.logical_dispatch(); }
        bool fixed_health_storage() const noexcept override { return source_.fixed_health_storage(); }
        bool health_window_storage() const noexcept override { return source_.health_window_storage(); }
        void check_fixed_health_install() const override { source_.check_fixed_health_install(); }
        publication::Records logical_records() const override {
            if (!records_) { records_=source_.logical_records(); }
            return *records_;
        }
        std::optional<publication::CheckpointView> committed_checkpoint() const override { return source_.committed_checkpoint(); }
        std::optional<publication::HealthCheckpointView> committed_health_checkpoint() const override { return source_.committed_health_checkpoint(); }
        bool publish(const std::string& target,const std::string& bytes,const publication::CanReplace& replace,const publication::Cut& cut) override {
            struct Reset { std::optional<publication::Records>& view; ~Reset() { view.reset(); } } reset{records_};
            records_.reset();
            return source_.publish(target,bytes,replace,cut);
        }
        bool publish_health_plan(std::string_view operation,const std::string& target,const std::string& bytes,
                const publication::CanReplace& replace,const publication::Cut& cut) override {
            records_.reset();
            return source_.publish_health_plan(operation,target,bytes,replace,cut);
        }
    private:
        publication::Publisher& source_;
        mutable std::optional<publication::Records> records_;
    };
    template<class Operation>
    install::Begin with_read_phase(Operation&& operation) const {
        if (!publication_ || !publication_->logical_storage()) { return operation(*this); }
        ReadPhase view(*publication_);
        const Journal scoped(directory_.get(),lease_.get(),uid_,gid_,cut_,fallback_,&view);
        return operation(scoped);
    }

    // Only reuse the snapshot captured under this journal's owner lease in the
    // same call. It is never supplied by a caller or retained across operations.
    install::Begin prepare(const plans::Plan& plan, const install::State& history) const {
        check_lease();
        need(plans::valid(plan) && bound_to_files(plan, history), "health plan prepared binding");
        const auto leaf = name(plan.expected.operation), stage = name(plan.expected.operation, true);
        const auto bytes = plans::encode(plan);
        if (exists(leaf)) {
            need(!exists(stage) && read(leaf) == bytes, "health plan immutable or staging conflict");
            if(publication_){(void)publication_->publish(leaf,bytes,[](std::string_view){return false;},{});}
            sync();
            return install::Begin::already_recorded;
        }
        const auto& latest = history.latest; const auto& completed = history.latest_good;
        need(latest && latest->intent.generation==plan.expected.generation &&
             plan.expected.revision==(completed?static_cast<std::uint64_t>(completed->value.revision)+1U:1U),
             "health plan must prepare the next uncommitted revision");
        need(!history.fallback_pending || (completed && completed->value.running != plan.expected.running &&
             history.fallback_attempts && plan.before.source_attempts == *history.fallback_attempts),
             "health plan cannot bypass pending fallback or a newer source boot");
        const auto [entries, staged] = scan(stage);
        need(entries - (staged ? 1U : 0U) <= install::native_journal_entries - 3,
             "health plan must reserve receipt and last-good entries");
        if(publication_){
            publication_->check_owner(directory_.get(),lease_.get(),uid_,gid_);
            return publication_->publish_health_plan(plan.expected.operation,leaf,bytes,
                [&](std::string_view old){return bytes.starts_with(old);},cut_)?install::Begin::published:install::Begin::already_recorded;
        }
        if (staged) {
            need(bytes.starts_with(read(stage, true)), "health plan foreign staging");
            need(!::unlinkat(directory_.get(), stage.c_str(), 0), "health plan own staging removal");
            sync();
        }
        const Fd output(::openat(directory_.get(), stage.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        need(output.get() >= 0 && !::fchmod(output.get(), 0600), "health plan staging create");
        point(install::PublishStep::created);
        boot_effect_lab::write_all(output.get(), bytes);
        point(install::PublishStep::written);
        need(!::fsync(output.get()), "health plan file sync");
        point(install::PublishStep::file_synced);
        check_lease();
        need(!::syscall(SYS_renameat2, directory_.get(), stage.c_str(), directory_.get(), leaf.c_str(), RENAME_NOREPLACE),
             "health plan no-replace publish");
        point(install::PublishStep::renamed);
        sync();
        point(install::PublishStep::directory_synced);
        return install::Begin::published;
    }

private:
    static std::string prefix(std::string_view operation) { need(record::hex(operation, 32), "health operation"); return "healthy-" + std::string(operation) + '-'; }
    bool exists(const std::string& leaf) const {
        if(rauc_record_publication::logical_read(publication_,directory_.get(),leaf)){return true;}
        struct stat info{};
        if (!::fstatat(directory_.get(), leaf.c_str(), &info, AT_SYMLINK_NOFOLLOW)) { return true; }
        need(errno == ENOENT, "health plan file lookup"); return false;
    }
    std::optional<Json> terminal(std::string_view operation, record::Kind kind) const {
        check_lease(); const auto leaf = prefix(operation) + (kind == record::Kind::receipt ? "receipt.json" : "outcome.json");
        if (!exists(leaf)) { return {}; }
        const auto value = record::parse(read(leaf), kind);
        need(value && value->at("operation") == operation, "planned health terminal decode"); return value;
    }
    std::vector<std::string> names() const {
        const int descriptor = ::openat(directory_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC); need(descriptor >= 0, "health records scan");
        struct Close { void operator()(DIR* value) const { (void)::closedir(value); } };
        const std::unique_ptr<DIR, Close> stream(::fdopendir(descriptor));
        if (!stream) { (void)::close(descriptor); need(false, "health records stream"); }
        std::vector<std::string> out;
        for (;;) {
            errno = 0; const auto* entry = ::readdir(stream.get()); if (!entry) { need(errno == 0, "health records read"); break; }
            const std::string leaf(entry->d_name); if (leaf == "." || leaf == "..") { continue; }
            need(out.size() < install::native_journal_entries, "health records quota"); out.push_back(leaf);
        }
        return rauc_record_publication::merge_names(std::move(out),publication_,install::native_journal_entries);
    }
    void remove(const std::string& leaf) const { need(!::unlinkat(directory_.get(), leaf.c_str(), 0), "health own staging removal"); sync(); }
    install::Begin publish(const std::string& stem, const std::string& bytes,bool recovery=false) const {
        check_lease(); need(!bytes.empty() && bytes.size() <= rauc_install_record::max_record_bytes, "health record bound");
        const auto target = stem + ".json", stage = stem + ".next";
        if (exists(target)) { need(!exists(stage) && read(target) == bytes, "immutable health record");
            if(publication_){(void)publication_->publish(target,bytes,[](std::string_view){return false;},{});}
            sync(); return install::Begin::already_recorded; }
        const auto [entries, staged] = scan(stage);
        need(entries - (staged ? 1U : 0U) < install::native_journal_entries, "health record publish quota");
        if(publication_){
            publication_->check_owner(directory_.get(),lease_.get(),uid_,gid_);
            return publication_->publish(target,bytes,[&](std::string_view old){return bytes.starts_with(old)||(recovery&&Json::parse(old,nullptr,false).is_discarded());},cut_)?install::Begin::published:install::Begin::already_recorded;
        }
        if (staged) { need(bytes.starts_with(read(stage, true)), "health record staging conflict"); remove(stage); }
        const Fd output(::openat(directory_.get(), stage.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        need(output.get() >= 0 && !::fchmod(output.get(), 0600), "health record stage"); point(install::PublishStep::created);
        boot_effect_lab::write_all(output.get(), bytes); point(install::PublishStep::written);
        need(!::fsync(output.get()), "health record sync"); point(install::PublishStep::file_synced); check_lease();
        need(!::syscall(SYS_renameat2, directory_.get(), stage.c_str(), directory_.get(), target.c_str(), RENAME_NOREPLACE), "health record no-replace");
        point(install::PublishStep::renamed); sync(); point(install::PublishStep::directory_synced); return install::Begin::published;
    }
    void check_lease() const {
        // Share the same device-independent, protected-directory/lease check
        // used by the generation owner. No NOR or slot write is performed.
        const auto checked = history_owner();
    }

    install::Journal history_owner() const {
        return {directory_.get(), lease_.get(), install::DisarmPolicy::required, uid_, gid_, {}, fallback_,publication_};
    }

    std::string read(const std::string& leaf, bool staging = false) const {
        if(auto mapped=rauc_record_publication::logical_read(publication_,directory_.get(),leaf)){return *mapped;}
        const auto file = files::open_file(directory_.get(), leaf.c_str());
        const auto before = files::stat(file.get());
        need(S_ISREG(before.st_mode) && before.st_uid == uid_ && before.st_gid == gid_ && before.st_nlink == 1 &&
             (before.st_mode & 07777) == 0600 && before.st_size >= (staging ? 0 : 1) &&
             static_cast<std::uint64_t>(before.st_size) <= rauc_install_record::max_record_bytes, "health plan protected file");
        std::string bytes(static_cast<std::size_t>(before.st_size), '\0');
        struct stat named{};
        need(files::read_at(file.get(), 0, {reinterpret_cast<unsigned char*>(bytes.data()), bytes.size()}) &&
             files::same(before, files::stat(file.get())) && !::fstatat(directory_.get(), leaf.c_str(), &named, AT_SYMLINK_NOFOLLOW) &&
             files::same(before, named), "health plan file changed");
        return bytes;
    }

    bool bound_to_files(const plans::Plan& plan) const {
        const auto owner = history_owner();
        return bound_to_files(plan, owner.snapshot());
    }

    bool bound_to_files(const plans::Plan& plan, const install::State& history) const {
        const auto& latest = history.latest;
        const auto generation = plan.expected.generation;
        if (!latest || generation>latest->intent.generation) { return false; }
        const auto installed=read(install::Leaf{generation,install::Kind::intent}.name());
        const auto installed_receipt = read(install::Leaf{generation, install::Kind::receipt}.name());
        const auto active=read(install::Leaf{generation,install::Kind::activation_intent}.name());
        const auto active_receipt=rauc_activation_record::decode_receipt(read(install::Leaf{generation,install::Kind::activation_receipt}.name()));
        const auto completed_install=rauc_install_record::decode_receipt(installed_receipt);
        if (!completed_install || completed_install->recovered || completed_install->outcome!=rauc_install_record::Readback::installed ||
            !active_receipt || active_receipt->outcome!=rauc_activation_record::Readback::activated ||
            !rauc_activation_record::matches(active,*active_receipt)) { return false; }
        const auto health_intent = read("healthy-" + plan.expected.operation + "-intent.json");
        const auto health=publication_?publication_->committed_health_checkpoint():std::nullopt;
        const bool anchored=health&&health->boundary.witnesses().contains(name(plan.expected.operation));
        if(anchored&&(!plans::matches_completed(plan,health->boundary.state().latest_good->value)||
            health->boundary.witnesses().at(name(plan.expected.operation))!=plans::encode(plan))){return false;}
        if (plan.expected.revision > 1 && !anchored) {
            const auto previous_bytes = read(install::Leaf{generation, install::Kind::last_good, plan.expected.revision - 1U}.name());
            if (fallback_ == install::FallbackPolicy::supported) {
                const auto leaf = rauc_fallback_record::name(generation, plan.expected.boot);
                if (exists(leaf)) {
                    const auto observation = rauc_fallback_record::decode(read(leaf));
                    if (!observation) { return false; }
                    const auto reference = install::fallback_reference(*observation, [this](const std::string& file) { return read(file); });
                    if (!plans::follows(plan, previous_bytes, health_intent, observation, reference.evidence())) { return false; }
                } else if (!plans::follows(plan, previous_bytes, health_intent)) { return false; }
            } else if (!plans::follows(plan, previous_bytes, health_intent)) { return false; }
        }
        return plans::bound(plan, {installed, installed_receipt, active, health_intent, {}});
    }

    std::pair<std::size_t, bool> scan(const std::string& own_stage) const {
        std::size_t entries{};
        bool staged{};
        for (const auto& leaf:names()) {
            need(++entries <= install::native_journal_entries &&
                 (!leaf.ends_with(".next") || leaf == own_stage) && leaf != "health-gc.json" && leaf != "health-gc.next.json",
                 "health plan cannot overtake staging or GC");
            staged = staged || leaf == own_stage;
        }
        return {entries, staged};
    }

    void sync() const { need(!::fsync(directory_.get()), "health plan directory sync"); }
    void point(install::PublishStep step) const { if (cut_) { cut_(step); } }
    Fd directory_, lease_;
    unsigned uid_, gid_;
    Cut cut_;
    install::FallbackPolicy fallback_;
    rauc_record_publication::Publisher* publication_{};
};
}  // namespace sbk::edge::rauc_health_plan_journal
