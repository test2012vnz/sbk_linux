#pragma once
#include "rauc_effect_instance.hpp"
#include "rauc_image_support.hpp"
#include "rauc_reader_source.hpp"
#include "rauc_generation_source.hpp"
#include "rauc_atomic_file.hpp"
#include "rauc_fallback_journal.hpp"
#include "rauc_reader_inventory.hpp"
#include "rauc_health_capacity.hpp"
#include <sbk_edge/update/development/source_catalog.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <tuple>
#include <sys/statvfs.h>

namespace sbk::edge::rauc_health_window_recovery { class Actor; }
namespace sbk::edge::rauc_health_lab {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace channel = update::development;
template<class Bytes> Bytes unhex(const std::string& text) {
    Bytes out{}; need(boot_effect_record::hex(text, 2 * out.size()), "native digest identity");
    const auto digit = [](char c) { return c <= '9' ? static_cast<unsigned>(c - '0') : static_cast<unsigned>(c - 'a' + 10); };
    for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<unsigned char>(16 * digit(text[2*i]) + digit(text[2*i+1])); }
    return out;
}
inline native::ExecutableFileIdentity stamp(int fd) {
    struct stat s{}; need(!::fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_size > 0, "actual executable stamp");
    return {s.st_dev, s.st_ino, static_cast<std::uint64_t>(s.st_size), s.st_uid, s.st_gid, s.st_mode,
        static_cast<std::uint32_t>(s.st_nlink), s.st_mtim.tv_sec, s.st_ctim.tv_sec,
        static_cast<std::uint32_t>(s.st_mtim.tv_nsec), static_cast<std::uint32_t>(s.st_ctim.tv_nsec)};
}
inline void match_process(std::uint32_t pid, const native::ExecutableFileIdentity& expected) {
    // Intentional kernel magic link, never an API-provided file path.
    Fd exe(::open(("/proc/" + std::to_string(pid) + "/exe").c_str(), O_RDONLY | O_CLOEXEC));
    need(exe.get() >= 0 && stamp(exe.get()) == expected, "running executable differs from signed slot file");
}
inline void protected_write(int directory, const std::string& name, const std::string& bytes) {
    rauc_atomic_file::publish(directory,name,bytes);
}
// A fresh inspect can complete one missing record. Its selected view must be
// validated by the caller and discarded before either publication.
inline std::optional<rauc_install_journal::LastGoodEntry> publish_rolling_completion_record(
        const rauc_health_plan_journal::Journal& plans, const rauc_install_journal::Journal& owner,
        const rauc_health_plan_record::Plan& plan, const rauc_health_plan_record::Observation& actual,
        const std::string& receipt_bytes, const std::optional<std::string>& committed_receipt,
        const std::optional<std::string>& committed_good) {
    need(actual.confirmed && rauc_health_plan_record::classify(plan, actual, true) == rauc_health_plan_record::Readback::confirmed &&
        boot_effect_record::sha(receipt_bytes) == plan.expected.health_receipt_sha256,
        "rolling health completion exact plan and observation");
    if (!committed_receipt) {
        need(!committed_good && plans.publish_receipt(Json::parse(receipt_bytes)) == rauc_install_journal::Begin::published,
            "rolling health completion receipt publication changed");
        return {};
    }
    need(*committed_receipt == receipt_bytes, "rolling health completion exact receipt changed");
    const auto expected_good = rauc_last_good_record::encode(plan.expected);
    if (committed_good) {
        need(*committed_good == expected_good, "rolling health completion exact last-good changed");
        return rauc_install_journal::LastGoodEntry{*committed_good,plan.expected};
    }
    auto good = owner.record_good(plan.expected.generation,actual.boot,actual.running,plan.expected.operation,*actual.confirmed);
    need(good.value == plan.expected && good.bytes == expected_good, "rolling health completion last-good publication changed");
    return good;
}
struct NativeSnapshot {
    std::shared_ptr<const native::ObservedLinuxSystem> system;
    std::shared_ptr<const channel::SupervisorStartupView> supervisor;
    std::shared_ptr<const native::ProtectedStartupFiles> startup;
    std::shared_ptr<const native::ObservedLinuxBoot> boot;
};
class NativeSource {
public:
    NativeSource(channel::StorageCatalogSettings settings, native::NorBootPolicy policy, Clock& clock,
                 int journal, int lease, bool generation, bool preinstalled_health=false,
                 std::shared_ptr<rauc_record_publication::Publisher> publication = {},
                 std::optional<update::Digest> fallback_source_plan = {})
        : settings_(std::move(settings)), policy_(std::move(policy)), clock_(clock), publication_(std::move(publication)),
          fallback_source_plan_(fallback_source_plan) {
        need(!preinstalled_health||generation,"preinstalled health requires generation mode");
        need(!publication_ || (generation && !preinstalled_health && publication_->fixed_health_storage()),
             "native mapped health requires Profile3");
        need(settings_.startup && settings_.startup->supervisor, "protected supervisor required");
        const auto w = window(clock_);
        const auto captured = native::capture_linux_nor_boot(policy_, w); need(captured.boot != nullptr, "native owner boot");
        slot_ = captured.boot->facts().current_bootname; boot_ = captured.boot->facts().boot;
        need(slot_ == "A" || slot_ == "B", "closed slot");
        if (generation) {
            const auto roles = rauc_install_support::roles(slot_);
            need(roles && rauc_install_support::matches_root(captured.boot->facts(), policy_, *roles,
                rauc_install_support::identity(roles->source()), rauc_install_support::identity(roles->target())),
                "generation health root device scope");
            generation_ = rauc_generation_source::capture(journal, lease,
                read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36), rauc_install_record::read_slot(slot_), publication_);
            const auto images = generation_->images();
            installed_ = {{"version", 2}, {"image_bytes", generation_->installed.image_bytes},
                          {"active_sha256", images[0]}, {"candidate_sha256", images[1]}};
        } else { installed_ = rauc_install_support::installed_receipt(journal); }
        need(!fallback_source_plan_ || running_proven_fallback(), "held source health requires a proven fallback boot");
        const auto bytes = installed_.at("image_bytes").get<std::uint64_t>();
        need(installed_.at("version") == 2 && rauc_install_support::device_hash("/dev/vdb", bytes) == installed_.at("active_sha256").get<std::string>() &&
            rauc_install_support::device_hash("/dev/vdc", bytes) == installed_.at("candidate_sha256").get<std::string>(), "native current/fallback full image proof");
        const auto boot_text = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
        paired_ = generation_ ? rauc_image_lab::verify_running_image(slot_, boot_text) :
                               rauc_image_lab::verify_paired_image(installed_, slot_, boot_text);
        readers_ = std::make_unique<root_reader_source::SlotPair>(slot_, installed_,
            generation_ ? std::string(rauc_install_record::slot_name(generation_->installed.target)) : "B");
        readers_->check();
        need(!publication_ || readers_->fixed_health_supported(), "native Profile3 requires both fixed-health readers");
        need(!publication_||(!publication_->health_window_storage()&&!publication_->committed_health_checkpoint())||readers_->health_window_supported(),
             "native health window requires both retained window readers");
        if (const auto checkpoint=publication_?publication_->committed_checkpoint():std::nullopt) {
            need(readers_->lineage_checkpoint_supported(checkpoint->version),"native Profile3 requires both checkpoint readers");
        }
        match_process(static_cast<std::uint32_t>(::getpid()),stamp(readers_->current_helper_fd()));
        for (const auto& app : paired_.at("application_files")) {
            const auto id = app.at("id").get<std::string>(), path = '/' + app.at("path").get<std::string>();
            Fd file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)); need(file.get() >= 0, "slot application file");
            const auto identity = stamp(file.get()); need(identity.uid == 0 && !(identity.mode & 0022U) && identity.links == 1, "protected slot application");
            need(images_.emplace(id, identity).second, "unique slot application");
        }
        need(images_.size() == 4 && images_.contains("updater"), "four expected applications");
        const auto profile = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(settings_.hardware);
        need(profile.valid() && profile.profile->inventory().environment == domain::Environment::lab, "native LAB hardware profile");
        hardware_ = unhex<update::Digest>(profile.profile->sha256());
        auto pinned = native::read_pinned_configuration({settings_.hardware.parent_path(), settings_.hardware.filename().string(), 0}, window(clock_));
        need(pinned.configuration != nullptr, "protected hardware input"); hardware_file_ = std::move(pinned.configuration);
        if(preinstalled_health){
            const rauc_install_journal::Journal owner(journal,lease,rauc_install_journal::DisarmPolicy::required,0,0,{},rauc_install_journal::FallbackPolicy::supported);
            const Fd state(::open("/state",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
            capacity_=rauc_health_capacity::Bank::open_preinstalled(owner,state.get(),generation_->installed.generation);
        }
    }
    NativeSnapshot capture(const update::UpdateWindow& w) const {
        need(hardware_file_->check(w) == native::ReleaseFilesError::none, "hardware input changed");
        struct statvfs root{}; need(!::statvfs("/", &root) && (root.f_flag & ST_RDONLY), "running rootfs must be readonly");
        NativeSnapshot out;
        auto system = native::capture_linux_system(w); need(system.system != nullptr, "native system source"); out.system = std::move(system.system);
        need(out.system->facts().kernel_machine == "aarch64" && out.system->facts().memory.total_kib >= 196608 &&
            out.system->facts().memory.total_kib <= 262144, "explicit ARM64 256MiB LAB target");
        auto view = channel::capture_supervised_startup(*settings_.startup, out.system, w, fallback_source_plan_);
        need(view.view != nullptr, "supervised native process source"); out.supervisor = std::move(view.view);
        need(out.supervisor->startup().context.hardware == hardware_, "applied hardware differs from protected profile");
        std::vector<native::StartupFileBinding> files;
        for (std::size_t i = 0; i < out.supervisor->startup().services.size(); ++i) {
            const auto& source = out.supervisor->startup().services[i];
            files.push_back({source.component, settings_.startup->files[i], unhex<update::Digest>(source.metadata.sha256)});
        }
        auto startup = native::capture_startup_files(settings_.startup->root, 0, files, w);
        need(startup.files != nullptr, "persisted startup differs from applied receipts"); out.startup = std::move(startup.files);
        for (const auto& process : out.supervisor->processes()) {
            match_process(process.birth.pid, images_.at(process.component));
            Fd pidfd(static_cast<int>(::syscall(SYS_pidfd_open, process.birth.pid, 0)));
            rauc_confirmation_lab::check_requester(pidfd.get(), Json{{"pid", process.birth.pid}, {"birth", process.birth.start_ticks}, {"uid", process.uid}, {"gid", process.gid}});
        }
        auto boot = native::capture_linux_nor_boot(policy_, w); need(boot.boot != nullptr, "native boot recapture"); out.boot = std::move(boot.boot);
        if (generation_) {
            need(rauc_generation_source::matches_markers(*generation_, variables(environment())) &&
                 out.boot->check(w) == native::ReleaseFilesError::none, "native generation markers changed");
        }
        need(out.boot->facts().boot == boot_ && out.boot->facts().current_bootname == slot_ && out.supervisor->check(w) == native::ReleaseFilesError::none &&
            out.startup->check(w) == native::ReleaseFilesError::none && w.live(), "native grant context expired");
        return out;
    }
    std::shared_ptr<const native::ProtectedPublication> publication(const update::UpdateWindow& w) const {
        return native::read_protected_publication({settings_.startup->supervisor->root, settings_.startup->supervisor->path, 0}, w).publication;
    }
    update::Digest digest(const channel::ServiceContext& c) const {
        Json value{{"format", "sbk.edge.qemu.native-health-admission"}, {"version", 1}, {"boot", hs(boot_)}, {"slot", slot_},
            {"active_sha256", installed_.at("active_sha256")}, {"candidate_sha256", installed_.at("candidate_sha256")},
            {"paired", paired_}, {"hardware", hs(c.hardware)}, {"config", hs(c.config)}, {"data", hs(c.data)}};
        if (generation_) { value["generation"] = generation_->binding(); }
        const auto text = value.dump();
        return hash(text.data(), text.size());
    }
    void check_main(int pidfd, const Json& requester, const update::UpdateWindow& w) const {
        rauc_confirmation_lab::check_requester(pidfd, requester); match_process(requester.at("pid").get<std::uint32_t>(), images_.at("updater")); need(w.live(), "main check expired");
    }
    void check_signed_applications(const native::VerifiedReleaseFiles& current, const update::UpdateWindow& w) const {
        for (const auto& [component, identity] : images_) {
            const auto release_component = rauc_image_lab::release_component_id_for_application(component);
            const auto error = current.match_executable(release_component, identity, w);
            need(error == native::ReleaseFilesError::none,
                "native application differs from signed current release " + component + " error=" +
                    std::to_string(static_cast<unsigned>(error)));
        }
    }
    const native::NorBootPolicy& policy() const { return policy_; }
    const std::string& slot() const { return slot_; }
    const update::Identity& boot() const { return boot_; }
    const Json& paired() const { return paired_; }
    const root_reader_source::SlotPair& readers() const { return *readers_; }
    std::string release() const { return installed_.at(slot_ == "B" ? "candidate_sha256" : "active_sha256").get<std::string>(); }
    bool generation_mode() const { return generation_.has_value(); }
    bool running_install_target() const {
        return generation_ && slot_==rauc_install_record::slot_name(generation_->installed.target);
    }
    bool running_proven_fallback() const {
        return generation_ && generation_->proves_source_fallback(rauc_install_record::read_slot(slot_));
    }
    rauc_record_publication::Publisher* journal_publication() const { return publication_.get(); }
    std::string health_capacity_sha256() const {return capacity_?capacity_->preallocation_sha256():std::string{};}
    rauc_confirmation_lab::HealthBootOrder health_boot_order() const {
        // Post-confirm observation or pre-confirm activation readback is
        // captured from native history/NOR; a requester cannot select policy.
        return generation_ && generation_->promotes_source() ?
            rauc_confirmation_lab::HealthBootOrder::promote_exhausted_fallback : rauc_confirmation_lab::HealthBootOrder::preserve;
    }
    bool recovery_only() const { return generation_ && generation_->recovery_only; }
    std::vector<Json> finalize_generation(int directory,int lease,bool require_fallback=false) {
        if (!generation_) { return {}; }
        const auto began=std::chrono::steady_clock::now();
        const auto initial=clock_.now(); need(initial.has_value(),"native generation preparation clock");
        constexpr auto preparation_budget=std::chrono::seconds(30);
        const update::UpdateWindow preparation{clock_,*initial,initial->monotonic_ms+
            std::chrono::duration_cast<std::chrono::milliseconds>(preparation_budget).count(),5,{}};
        const auto sector=environment();
        const auto boot=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
        auto refreshed=rauc_generation_source::capture_sector(directory,lease,boot,rauc_install_record::read_slot(slot_),sector,0,0,publication_);
        need(!refreshed.recovery_only && refreshed.installed==generation_->installed && refreshed.images()==generation_->images() &&
             refreshed.install_sha256==generation_->install_sha256 && refreshed.receipt_sha256==generation_->receipt_sha256 &&
             refreshed.activation_sha256==generation_->activation_sha256,"native generation changed during recovery");
        need(!require_fallback || refreshed.proves_source_fallback(rauc_install_record::read_slot(slot_)),
             "Profile3 fallback proof changed during recovery");
        readers_->check();
        const auto facts=root_reader_inventory::capture(directory,lease,{},0,0,root_reader_inventory::FormatSet::fallback_install,publication_.get());
        need(facts.install && !facts.install->staging &&
             root_journal_readers::permits_writes(readers_->current_support(),root_journal_readers::native_health_writes) &&
             root_journal_readers::assess(readers_->supports(),facts.facts).decision==root_journal_readers::Decision::compatible &&
             root_journal_readers::generation_readers_compatible(readers_->current_install_support(),readers_->other_install_support(),facts.install),
             "native fallback observation reader floor");
        // Publishing an observation cannot add a health receipt or last-good.
        // Read the diagnostic flag under this same owner lease, before the
        // native window, rather than inspecting the full history after write.
        bool current_boot_health_confirmed=false;
        if(refreshed.fallback_observation){
            const rauc_install_journal::Journal history(directory,lease,rauc_install_journal::DisarmPolicy::required,0,0,{},rauc_install_journal::FallbackPolicy::supported,publication_);
            const auto completed=history.latest_good();
            current_boot_health_confirmed=completed && completed->value.boot==boot &&
                completed->value.running==refreshed.fallback_observation->running;
        }
        // Journal/history inspection is read-only preparation under the one
        // owner lease. Sample the live system/boot after it, so these reads
        // cannot consume the native 500ms validation/publication window.
        // This window is issued once; no request or earlier grant is renewed.
        const auto prepared=std::chrono::steady_clock::now();
        need(preparation.live(),"native generation preparation expired");
        auto w=window(clock_); w.deadline_ms=std::min(w.deadline_ms,preparation.deadline_ms);
        const auto native=capture(w);
        need(environment()==sector && native.boot->check(w)==native::ReleaseFilesError::none && w.live() && preparation.live(),"native fallback observation expired before publication");
        const auto captured=std::chrono::steady_clock::now();
        std::vector<Json> events;
        if (refreshed.fallback_observation) {
            const auto& observation=*refreshed.fallback_observation;
            const auto published=rauc_fallback_journal::Journal(directory,lease,0,0,{},publication_.get()).publish(observation);
            events.push_back({{"event","uboot_generation_fallback_observed"},{"generation",refreshed.installed.generation},
                {"boot",boot},{"slot",slot_},{"from_slot",rauc_install_record::slot_name(observation.from)},
                {"job",refreshed.installed.job},{"target_slot",rauc_install_record::slot_name(refreshed.installed.target)},
                {"target_release_sha256",refreshed.installed.release_sha256},{"target_image_sha256",refreshed.installed.candidate_sha256},
                {"running_image_sha256",release()},{"observation_sha256",boot_effect_record::sha(rauc_fallback_record::encode(observation))},
                {"observation_published",published==rauc_install_journal::Begin::published},
                {"current_boot_health_confirmed",current_boot_health_confirmed},
                {"install_job_history_changed",false},{"effect_dispatches",0},{"production_admission",false}});
        }
        const auto published=std::chrono::steady_clock::now();
        readers_->check();
        const auto checked_readers=std::chrono::steady_clock::now();
        const bool same_environment=environment()==sector;
        const auto boot_error=native.boot->check(w);
        const bool native_live=w.live(),preparation_live=preparation.live();
        const auto validated=std::chrono::steady_clock::now();
        (void)std::fprintf(stderr,"Root generation finalization_check env_unchanged=%u boot_error=%u window_live=%u preparation_live=%u fallback=%u capture_us=%lld publication_us=%lld readers_us=%lld native_total_us=%lld native_window_ms=%lld effect_dispatches=0 production_admission=false\n",
            static_cast<unsigned>(same_environment),static_cast<unsigned>(boot_error),static_cast<unsigned>(native_live),
            static_cast<unsigned>(preparation_live),static_cast<unsigned>(refreshed.fallback_observation.has_value()),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(captured-prepared).count()),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(published-captured).count()),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(checked_readers-published).count()),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(validated-prepared).count()),
            static_cast<long long>(w.deadline_ms-w.issued.monotonic_ms));
        need(same_environment && boot_error==native::ReleaseFilesError::none && native_live && preparation_live,"native fallback observation changed during publication");
        generation_=std::move(refreshed);
        const auto finished=std::chrono::steady_clock::now();
        // stderr survives the supervisor's stdout phase filter. This bounded
        // best-effort diagnostic is never a terminal result or authority.
        (void)std::fprintf(stderr,"Root generation finalize preparation_us=%lld native_publication_us=%lld native_window_ms=%lld effect_dispatches=0 production_admission=false\n",
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(prepared-began).count()),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(finished-prepared).count()),
            static_cast<long long>(w.deadline_ms-w.issued.monotonic_ms));
        return events;
    }
    Json generation_binding() const {
        need(generation_.has_value(), "generation health source absent");
        return generation_->binding();
    }
    std::optional<update::Identity> job() const {
        return generation_ ? std::optional(unhex<update::Identity>(generation_->installed.job)) : std::nullopt;
    }
    rauc_install_journal::Begin persist_health(int directory,int lease,const Json& value) const {
        need(generation_&&value.at("version")==5,"native health persistence generation");
        const bool intent=value.at("format")=="sbk.edge.nor-guard-lab-intent";
        const auto kind=intent?boot_effect_record::Kind::intent:boot_effect_record::Kind::receipt;
        need(rauc_generation_source::health_binding(*generation_,value,read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36),
            rauc_install_record::read_slot(slot_),kind),"native persisted health scope");
        auto session=capacity_session(value,intent);
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,
            session ? session.get() : publication_.get());
        const auto result=intent?plans.publish_intent(value):plans.publish_receipt(value);
        if(intent&&result==rauc_install_journal::Begin::published){active_capacity_=std::move(session);}return result;
    }
    void check_health_capacity(const update::Identity& operation) const {
        if (publication_) { publication_->check_health_completion_capacity(hs(operation)); }
        if(!capacity_){return;}
        capacity_->revalidate_resources();
        if(active_capacity_){need(active_capacity_->operation()==hs(operation),"health capacity active operation changed");active_capacity_->check_completion_capacity();}
    }
    void check_rolling_grant_source(const rauc_record_publication::Publisher& publisher) const {
        need(generation_ && publication_.get() == &publisher && publisher.health_window_storage() && !capacity_ && !active_capacity_,
            "rolling health prepared grant storage changed");
    }
    void prepare_health(int directory, int lease, const Json& intent, std::string_view before, std::string_view after) const {
        need(generation_ && intent.at("version")==5, "native planned health mode");
        const auto boot=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
        const auto running=rauc_install_record::read_slot(slot_);
        need(rauc_generation_source::health_binding(*generation_,intent,boot,running,boot_effect_record::Kind::intent),"native planned health scope");
        const auto w=window(clock_); const auto native=capture(w);
        need(before.size()==SBK_LAB_ERASE_BYTES && after.size()==before.size() && environment()==before &&
             before.substr(SBK_LAB_ENV_BYTES)==after.substr(SBK_LAB_ENV_BYTES),"native planned sector binding");
        auto expected=rauc_confirmation_lab::healthy_boot_state(variables(before),slot_,health_boot_order());
        expected["SBK_HEALTH_OP"]=intent.at("operation").get<std::string>(); expected["SBK_HEALTH_BOOT"]=boot;
        need(variables(after)==expected,"native planned NOR scope");
        auto session=capacity_session(intent,false);
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,
            session ? session.get() : publication_.get());
        need(plans.prepare_native(intent,rauc_install_nor::health_preimage_stamp(before,{running}),
                                  rauc_install_nor::stamp(after,{running}),running)==rauc_install_journal::Begin::published,
             "native planned health requires a fresh durable plan");
        need(environment()==before && native.boot->check(w)==native::ReleaseFilesError::none && w.live(),"native plan expired before grant");
    }
    std::vector<Json> recover_generation(int directory, int lease, bool fallback_health=false) const {
        std::vector<Json> events;
        if (!generation_) { return events; }
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,publication_.get());
        if(capacity_){capacity_->revalidate_resources();}
        const auto removed=plans.discard_ungranted_intent_stages((capacity_||publication_)?rauc_health_plan_journal::IntentStagePolicy::preserve_reserved:
            rauc_health_plan_journal::IntentStagePolicy::discard_legacy);
        if (removed) { events.push_back({{"event","uboot_ungranted_intent_staging_removed"},{"count",removed},{"effect_dispatches",0}}); }
        // Publishing receipts/proofs changes this directory. Freeze its
        // bounded input list before mutation so new files are not counted twice.
        const auto names=journal_names(directory,rauc_install_journal::native_journal_entries,publication_.get());
        for (const auto& name:names) {
            if (!name.starts_with("healthy-") || !name.ends_with("-intent.json")) { continue; }
            const auto intent=load_record(directory,name,boot_effect_record::Kind::intent,publication_.get());
            if (intent.at("version")!=5) { continue; }
            const auto operation=intent.at("operation").get<std::string>();
            if (plans.outcome(operation)) { continue; }
            if (plans.receipt(operation)) {
                const auto plan=rauc_health_plan_record::decode(read_record_bytes(directory,rauc_health_plan_journal::name(operation),publication_.get()));
                need(plan.has_value(),"native recovery receipt plan");
                const auto proof=rauc_install_journal::Leaf{plan->expected.generation,rauc_install_journal::Kind::last_good,plan->expected.revision}.name();
                if (record_exists(directory,proof,publication_.get())) { continue; }
            }
            const auto w=window(clock_); const auto native=capture(w); const auto sector=environment();
            const auto actual=planned_observation(directory,intent,native,sector,fallback_health);
            need(environment()==sector && native.boot->check(w)==native::ReleaseFilesError::none && w.live(),"native recovery observation expired");
            auto session=capacity_session(intent,false);
            const rauc_health_plan_journal::Journal recovery(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,
                session ? session.get() : publication_.get());
            const auto result=recovery.recover(operation,actual,true);
            const auto origin_slot=intent.at("action")=="rauc-healthy-A" ? "A" : "B";
            const bool confirmed=result.at("phase")=="confirmed" || result.at("phase")=="historical_confirmed";
            events.push_back({{"event","uboot_planned_health_recovered"},{"operation",operation},{"origin_boot",intent.at("boot")},
                {"origin_slot",origin_slot},{"actual_boot",actual.boot},{"actual_slot",slot_},{"phase",result.at("phase")},
                {"origin_boot_health_confirmed",confirmed},{"current_boot_health_confirmed",confirmed && actual.boot==intent.at("boot").get<std::string>() && slot_==origin_slot},
                {"effect_dispatches",0},{"production_admission",false}});
        }
        return events;
    }
    struct RollingSettlementResult { std::optional<Json> receipt, event; };
    RollingSettlementResult settle_rolling_readback(int directory, int lease, const NativeSnapshot& native,
            const update::UpdateWindow& operation, const boot_effect_lab::RollingNorReadback& observed,
            std::string_view exact_intent) const {
        need(generation_ && publication_ && publication_->health_window_storage() && !capacity_ && operation.live(),
            "rolling health settlement native scope");
        const auto parsed = boot_effect_record::parse(exact_intent, boot_effect_record::Kind::intent);
        need(parsed && parsed->at("operation") == observed.operation && parsed->at("boot") == observed.boot &&
            parsed->at("action") == observed.action && parsed->at("before") == observed.before_sha256 &&
            parsed->at("after") == observed.after_sha256, "rolling health settlement exact intent");
        const auto prefix = "healthy-" + observed.operation + '-';
        const auto sector = environment();
        need(boot_effect_record::sha(sector) == observed.after_sha256, "rolling health settlement NOR changed");
        const auto [plan, actual, receipt_pin, good_pin] = [&] {
            const auto records = publication_->logical_records();
            const auto stored_intent = records.find(prefix+"intent.json");
            const auto stored_plan = records.find(rauc_health_plan_journal::name(observed.operation));
            need(stored_intent!=records.end() && stored_intent->second==exact_intent && stored_plan!=records.end(),
                "rolling health settlement committed intent and plan");
            const auto plan = rauc_health_plan_record::decode(stored_plan->second);
            need(plan.has_value(), "rolling health settlement committed plan malformed");
            const auto actual = planned_observation(directory, *parsed, native, sector, false, &records);
            const auto bytes = [&](const std::string& name) -> std::optional<std::string> {
                const auto found = records.find(name);
                return found == records.end() ? std::nullopt : std::optional(found->second);
            };
            const auto good_name = rauc_install_journal::Leaf{plan->expected.generation,rauc_install_journal::Kind::last_good,plan->expected.revision}.name();
            return std::tuple{*plan,actual,bytes(prefix+"receipt.json"),bytes(good_name)};
        }();
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,publication_.get());
        need(actual.boot == observed.boot && environment() == sector &&
            native.boot->check(operation) == native::ReleaseFilesError::none && operation.live(), "rolling health settlement observation changed");
        const auto receipt_bytes = rauc_health_plan_record::expected_receipt(exact_intent);
        const rauc_install_journal::Journal owner(directory, lease, rauc_install_journal::DisarmPolicy::required,0,0,{},
            rauc_install_journal::FallbackPolicy::supported,publication_.get());
        const auto good = publish_rolling_completion_record(plans,owner,plan,actual,receipt_bytes,receipt_pin,good_pin);
        if (!good) { return {}; }
        need(environment() == sector && operation.live(), "rolling health settlement terminal readback unavailable");
        const auto receipt = Json::parse(receipt_bytes);
        return {receipt, recovered_health_event(*good,receipt)};
    }
    std::optional<Json> persist_last_good(int directory, int lease, const Json& receipt) const {
        if (!generation_) { return {}; }
        const auto boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
        const auto running = rauc_install_record::read_slot(slot_);
        need(rauc_generation_source::health_binding(*generation_, receipt, boot, running), "last-good scoped health receipt");
        const auto operation = window(clock_);
        const auto native = capture(operation);
        const auto sector = environment();
        const auto state = variables(sector);
        need(state.at("SBK_HEALTH_BOOT") == boot && state.at("SBK_HEALTH_OP") == receipt.at("operation").get<std::string>() &&
             receipt.at("after") == boot_effect_record::sha(sector) && native.boot->check(operation) == native::ReleaseFilesError::none,
             "last-good native health readback");
        auto session=capacity_session(receipt,false);
        const rauc_install_journal::Journal owner(directory, lease, rauc_install_journal::DisarmPolicy::required,0,0,{},rauc_install_journal::FallbackPolicy::supported,
            session ? session.get() : publication_.get());
        const auto proof=owner.record_good(generation_->installed.generation, boot, running, receipt.at("operation").get<std::string>(),
                                          rauc_install_nor::stamp(sector, {running}));
        return recovered_health_event(proof, receipt);
    }
private:
    std::optional<Json> recovered_health_event(const rauc_install_journal::LastGoodEntry& proof, const Json& receipt) const {
        if (!generation_->fallback_observation) { return {}; }
        const auto& observation=*generation_->fallback_observation;
        need(proof.value.boot==observation.boot && proof.value.running==observation.running,"recovery health event scope");
        return Json{{"event","uboot_generation_recovery_health_confirmed"},{"generation",generation_->installed.generation},
            {"boot",proof.value.boot},{"slot",slot_},{"job",generation_->installed.job},{"target_slot",rauc_install_record::slot_name(generation_->installed.target)},
            {"target_release_sha256",generation_->installed.release_sha256},{"target_image_sha256",generation_->installed.candidate_sha256},
            {"running_image_sha256",release()},{"operation",receipt.at("operation")},
            {"observation_sha256",boot_effect_record::sha(rauc_fallback_record::encode(observation))},
            {"last_good_sha256",boot_effect_record::sha(proof.bytes)},{"current_boot_health_confirmed",true},
            {"install_job_history_changed",false},{"production_admission",false}};
    }
    friend class sbk::edge::rauc_health_window_recovery::Actor;
    void adopt_initialized_window(int directory,int lease,std::shared_ptr<rauc_record_publication::Publisher> next) {
        need(generation_&&publication_&&!publication_->health_window_storage()&&next&&next->health_window_storage()&&
            readers_->health_window_supported(),"native health window initial handoff");
        auto measured=rauc_generation_source::capture(directory,lease,
            read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36),rauc_install_record::read_slot(slot_),next);
        need(measured.installed==generation_->installed&&measured.binding()==generation_->binding(),
            "native health window initial boot binding changed");
        generation_=std::move(measured);
        publication_=std::move(next);
    }
    std::unique_ptr<rauc_health_capacity::Bank::Session> capacity_session(const Json& value,bool bind) const {
        if(!capacity_){return {};}
        capacity_->revalidate_resources();return bind?capacity_->bind(value):capacity_->find(value.at("operation").get<std::string>());
    }
    rauc_health_plan_record::Observation planned_observation(int directory,const Json& intent,const NativeSnapshot& actual,
            std::string_view sector,bool fallback_health,const rauc_record_publication::Records* pinned = nullptr) const {
        need(generation_ && intent.at("version")==5,"planned recovery source");
        const auto origin=intent.at("boot").get<std::string>();
        const auto role=intent.at("action")=="rauc-healthy-A"?rauc_install_record::Slot::a:rauc_install_record::Slot::b;
        need(rauc_generation_source::health_binding(*generation_,intent,origin,role,boot_effect_record::Kind::intent),"planned recovery generation binding");
        auto compact=origin; std::erase(compact,'-');
        // A fresh boot has a fresh native digest. Bind the old digest to its
        // protected admission, then compare the persistent context explicitly.
        const auto admission="health-admission-"+compact+".json";
        const auto stored=Json::parse(pinned?pinned->at(admission):read_record_bytes(directory,admission,publication_.get()));
        boot_effect_record::exact(stored,{"format","version","native_sha256","admission"});
        need(stored.at("format")=="sbk.edge.native-health-admission" && stored.at("version")==1 &&
             stored.at("native_sha256")==intent.at("context").at("native_admission_sha256") &&
             stored.at("admission")==intent.at("context").at("admission"),"planned recovery original admission");
        const auto admitted=channel::decode_confirmation_response(stored.at("admission").get<std::string>());
        need(admitted && admitted->observation,"planned recovery admission schema");
        const auto& binding=admitted->observation->binding; const auto& context=actual.supervisor->startup().context;
        need(binding.hardware==context.hardware,"planned recovery hardware changed");
        const auto images=generation_->images(); const auto index=role==rauc_install_record::Slot::a?0U:1U;
        rauc_health_plan_record::Observation out{read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36),
            rauc_install_record::read_slot(slot_),images[index],images[1U-index],rauc_install_nor::health_preimage_stamp(sector,{role}),{}};
        try { out.confirmed=rauc_install_nor::stamp(sector,{role}); } catch (const std::runtime_error&) {}
        const auto state=variables(sector);
        if (state.contains("SBK_HEALTH_OP")) { out.marker_operation=state.at("SBK_HEALTH_OP"); }
        if (state.contains("SBK_HEALTH_BOOT")) { out.marker_boot=state.at("SBK_HEALTH_BOOT"); }
        const auto leaf=rauc_health_plan_journal::name(intent.at("operation").get<std::string>());
        bool historical_target=false;
        if (!pinned && record_exists(directory,leaf,publication_.get())) {
            const auto plan=rauc_health_plan_record::decode(read_record_bytes(directory,leaf,publication_.get()));
            need(plan.has_value(),"native historical measurement plan");
            out.historical_confirmed=rauc_install_nor::historical_health_stamp(*plan,sector,out.boot,out.running);
            // On COW fallback, the signed source runs its own config/data. Only
            // resolving the protected plan of the old boot can use that context.
            historical_target=fallback_health && publication_ && generation_->historical_target_terminal(*plan,out);
        }
        need(historical_target || (binding.config==context.config && binding.data==context.data),
             "planned recovery persistent context changed");
        return out;
    }
    channel::StorageCatalogSettings settings_; native::NorBootPolicy policy_; Clock& clock_;
    std::shared_ptr<rauc_record_publication::Publisher> publication_;
    std::optional<update::Digest> fallback_source_plan_;
    std::string slot_; update::Identity boot_{}; update::Digest hardware_{}; Json installed_, paired_;
    std::map<std::string, native::ExecutableFileIdentity> images_;
    std::shared_ptr<const native::PinnedConfiguration> hardware_file_;
    std::unique_ptr<root_reader_source::SlotPair> readers_;
    std::optional<rauc_generation_source::View> generation_;
    std::unique_ptr<rauc_health_capacity::Bank> capacity_;
    mutable std::unique_ptr<rauc_health_capacity::Bank::Session> active_capacity_;
};
}
