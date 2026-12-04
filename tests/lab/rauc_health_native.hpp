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
#include <sys/statvfs.h>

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
struct NativeSnapshot {
    std::shared_ptr<const native::ObservedLinuxSystem> system;
    std::shared_ptr<const channel::SupervisorStartupView> supervisor;
    std::shared_ptr<const native::ProtectedStartupFiles> startup;
    std::shared_ptr<const native::ObservedLinuxBoot> boot;
};
class NativeSource {
public:
    NativeSource(channel::StorageCatalogSettings settings, native::NorBootPolicy policy, Clock& clock,
                 int journal, int lease, bool generation,bool preinstalled_health=false)
        : settings_(std::move(settings)), policy_(std::move(policy)), clock_(clock) {
        need(!preinstalled_health||generation,"preinstalled health requires generation mode");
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
                read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36), rauc_install_record::read_slot(slot_));
            const auto images = generation_->images();
            installed_ = {{"version", 2}, {"image_bytes", generation_->installed.image_bytes},
                          {"active_sha256", images[0]}, {"candidate_sha256", images[1]}};
        } else { installed_ = rauc_install_support::installed_receipt(journal); }
        const auto bytes = installed_.at("image_bytes").get<std::uint64_t>();
        need(installed_.at("version") == 2 && rauc_install_support::device_hash("/dev/vdb", bytes) == installed_.at("active_sha256").get<std::string>() &&
            rauc_install_support::device_hash("/dev/vdc", bytes) == installed_.at("candidate_sha256").get<std::string>(), "native current/fallback full image proof");
        const auto boot_text = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
        paired_ = generation_ ? rauc_image_lab::verify_running_image(slot_, boot_text) :
                               rauc_image_lab::verify_paired_image(installed_, slot_, boot_text);
        readers_ = std::make_unique<root_reader_source::SlotPair>(slot_, installed_,
            generation_ ? std::string(rauc_install_record::slot_name(generation_->installed.target)) : "B");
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
        auto view = channel::capture_supervised_startup(*settings_.startup, out.system, w);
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
    const native::NorBootPolicy& policy() const { return policy_; }
    const std::string& slot() const { return slot_; }
    const update::Identity& boot() const { return boot_; }
    const Json& paired() const { return paired_; }
    const root_reader_source::SlotPair& readers() const { return *readers_; }
    std::string release() const { return installed_.at(slot_ == "B" ? "candidate_sha256" : "active_sha256").get<std::string>(); }
    bool generation_mode() const { return generation_.has_value(); }
    std::string health_capacity_sha256() const {return capacity_?capacity_->preallocation_sha256():std::string{};}
    rauc_confirmation_lab::HealthBootOrder health_boot_order() const {
        // Post-confirm observation or pre-confirm activation readback is
        // captured from native history/NOR; a requester cannot select policy.
        return generation_ && generation_->promotes_source() ?
            rauc_confirmation_lab::HealthBootOrder::promote_exhausted_fallback : rauc_confirmation_lab::HealthBootOrder::preserve;
    }
    bool recovery_only() const { return generation_ && generation_->recovery_only; }
    std::vector<Json> finalize_generation(int directory,int lease) {
        if (!generation_) { return {}; }
        const auto w=window(clock_); const auto native=capture(w); const auto sector=environment();
        const auto boot=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
        auto refreshed=rauc_generation_source::capture_sector(directory,lease,boot,rauc_install_record::read_slot(slot_),sector);
        need(!refreshed.recovery_only && refreshed.installed==generation_->installed && refreshed.images()==generation_->images() &&
             refreshed.install_sha256==generation_->install_sha256 && refreshed.receipt_sha256==generation_->receipt_sha256 &&
             refreshed.activation_sha256==generation_->activation_sha256,"native generation changed during recovery");
        readers_->check();
        const auto facts=root_reader_inventory::capture(directory,lease,{},0,0,root_reader_inventory::FormatSet::fallback_install);
        need(facts.install && !facts.install->staging &&
             root_journal_readers::permits_writes(readers_->current_support(),root_journal_readers::native_health_writes) &&
             root_journal_readers::assess(readers_->supports(),facts.facts).decision==root_journal_readers::Decision::compatible &&
             root_journal_readers::generation_readers_compatible(readers_->current_install_support(),readers_->other_install_support(),facts.install),
             "native fallback observation reader floor");
        need(environment()==sector && native.boot->check(w)==native::ReleaseFilesError::none && w.live(),"native fallback observation expired before publication");
        std::vector<Json> events;
        if (refreshed.fallback_observation) {
            const auto& observation=*refreshed.fallback_observation;
            const auto published=rauc_fallback_journal::Journal(directory,lease).publish(observation);
            const rauc_install_journal::Journal history(directory,lease,rauc_install_journal::DisarmPolicy::required,0,0,{},rauc_install_journal::FallbackPolicy::supported);
            const auto completed=history.latest_good();
            events.push_back({{"event","uboot_generation_fallback_observed"},{"generation",refreshed.installed.generation},
                {"boot",boot},{"slot",slot_},{"from_slot",rauc_install_record::slot_name(observation.from)},
                {"job",refreshed.installed.job},{"target_slot",rauc_install_record::slot_name(refreshed.installed.target)},
                {"target_release_sha256",refreshed.installed.release_sha256},{"target_image_sha256",refreshed.installed.candidate_sha256},
                {"running_image_sha256",release()},{"observation_sha256",boot_effect_record::sha(rauc_fallback_record::encode(observation))},
                {"observation_published",published==rauc_install_journal::Begin::published},
                {"current_boot_health_confirmed",completed && completed->value.boot==boot && completed->value.running==observation.running},
                {"install_job_history_changed",false},{"effect_dispatches",0},{"production_admission",false}});
        }
        readers_->check();
        need(environment()==sector && native.boot->check(w)==native::ReleaseFilesError::none && w.live(),"native fallback observation changed during publication");
        generation_=std::move(refreshed);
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
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,session.get());
        const auto result=intent?plans.publish_intent(value):plans.publish_receipt(value);
        if(intent&&result==rauc_install_journal::Begin::published){active_capacity_=std::move(session);}return result;
    }
    void check_health_capacity(const update::Identity& operation) const {
        if(!capacity_){return;}
        capacity_->revalidate_resources();
        if(active_capacity_){need(active_capacity_->operation()==hs(operation),"health capacity active operation changed");active_capacity_->check_completion_capacity();}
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
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,session.get());
        need(plans.prepare_native(intent,rauc_install_nor::health_preimage_stamp(before,{running}),
                                  rauc_install_nor::stamp(after,{running}),running)==rauc_install_journal::Begin::published,
             "native planned health requires a fresh durable plan");
        need(environment()==before && native.boot->check(w)==native::ReleaseFilesError::none && w.live(),"native plan expired before grant");
    }
    std::vector<Json> recover_generation(int directory, int lease) const {
        std::vector<Json> events;
        if (!generation_) { return events; }
        const rauc_health_plan_journal::Journal plans(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported);
        if(capacity_){capacity_->revalidate_resources();}
        const auto removed=plans.discard_ungranted_intent_stages(capacity_?rauc_health_plan_journal::IntentStagePolicy::preserve_reserved:
            rauc_health_plan_journal::IntentStagePolicy::discard_legacy);
        if (removed) { events.push_back({{"event","uboot_ungranted_intent_staging_removed"},{"count",removed},{"effect_dispatches",0}}); }
        unsigned entries{}; std::vector<std::string> intents;
        for (const auto& item:std::filesystem::directory_iterator("/state/nor-guard")) {
            need(++entries<=rauc_install_journal::native_journal_entries,"native recovery quota");
            const auto name=item.path().filename().string();
            if (name.starts_with("healthy-") && name.ends_with("-intent.json")) { intents.push_back(name); }
        }
        // Publishing receipts/proofs changes this directory. Freeze its
        // bounded input list before mutation so new files are not counted twice.
        for (const auto& name:intents) {
            const auto raw=read_record_bytes(directory,name); const auto intent=boot_effect_record::parse(raw,boot_effect_record::Kind::intent);
            need(intent.has_value(),"native recovery intent decode");
            if (intent->at("version")!=5) { continue; }
            const auto operation=intent->at("operation").get<std::string>();
            if (plans.outcome(operation)) { continue; }
            if (plans.receipt(operation)) {
                const auto plan=rauc_health_plan_record::decode(read_record_bytes(directory,rauc_health_plan_journal::name(operation)));
                need(plan.has_value(),"native recovery receipt plan");
                struct stat committed{};
                const auto proof=rauc_install_journal::Leaf{plan->expected.generation,rauc_install_journal::Kind::last_good,plan->expected.revision}.name();
                if (!::fstatat(directory,proof.c_str(),&committed,AT_SYMLINK_NOFOLLOW)) { continue; }
                need(errno==ENOENT,"native recovery proof lookup");
            }
            const auto w=window(clock_); const auto native=capture(w); const auto sector=environment();
            const auto actual=planned_observation(directory,*intent,native,sector);
            need(environment()==sector && native.boot->check(w)==native::ReleaseFilesError::none && w.live(),"native recovery observation expired");
            auto session=capacity_session(*intent,false);
            const rauc_health_plan_journal::Journal recovery(directory,lease,0,0,{},rauc_install_journal::FallbackPolicy::supported,session.get());
            const auto result=recovery.recover(operation,actual,true);
            const auto origin_slot=intent->at("action")=="rauc-healthy-A" ? "A" : "B";
            const bool confirmed=result.at("phase")=="confirmed" || result.at("phase")=="historical_confirmed";
            events.push_back({{"event","uboot_planned_health_recovered"},{"operation",operation},{"origin_boot",intent->at("boot")},
                {"origin_slot",origin_slot},{"actual_boot",actual.boot},{"actual_slot",slot_},{"phase",result.at("phase")},
                {"origin_boot_health_confirmed",confirmed},{"current_boot_health_confirmed",confirmed && actual.boot==intent->at("boot").get<std::string>() && slot_==origin_slot},
                {"effect_dispatches",0},{"production_admission",false}});
        }
        return events;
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
        const rauc_install_journal::Journal owner(directory, lease, rauc_install_journal::DisarmPolicy::required,0,0,{},rauc_install_journal::FallbackPolicy::supported,session.get());
        const auto proof=owner.record_good(generation_->installed.generation, boot, running, receipt.at("operation").get<std::string>(),
                                          rauc_install_nor::stamp(sector, {running}));
        if (!generation_->fallback_observation) { return {}; }
        const auto& observation=*generation_->fallback_observation;
        need(proof.value.boot==observation.boot && proof.value.running==observation.running,"recovery health event scope");
        return Json{{"event","uboot_generation_recovery_health_confirmed"},{"generation",generation_->installed.generation},
            {"boot",boot},{"slot",slot_},{"job",generation_->installed.job},{"target_slot",rauc_install_record::slot_name(generation_->installed.target)},
            {"target_release_sha256",generation_->installed.release_sha256},{"target_image_sha256",generation_->installed.candidate_sha256},
            {"running_image_sha256",release()},{"operation",receipt.at("operation")},
            {"observation_sha256",boot_effect_record::sha(rauc_fallback_record::encode(observation))},
            {"last_good_sha256",boot_effect_record::sha(proof.bytes)},{"current_boot_health_confirmed",true},
            {"install_job_history_changed",false},{"production_admission",false}};
    }
private:
    std::unique_ptr<rauc_health_capacity::Bank::Session> capacity_session(const Json& value,bool bind) const {
        if(!capacity_){return {};}
        capacity_->revalidate_resources();return bind?capacity_->bind(value):capacity_->find(value.at("operation").get<std::string>());
    }
    rauc_health_plan_record::Observation planned_observation(int directory,const Json& intent,const NativeSnapshot& actual,std::string_view sector) const {
        need(generation_ && intent.at("version")==5,"planned recovery source");
        const auto origin=intent.at("boot").get<std::string>();
        const auto role=intent.at("action")=="rauc-healthy-A"?rauc_install_record::Slot::a:rauc_install_record::Slot::b;
        need(rauc_generation_source::health_binding(*generation_,intent,origin,role,boot_effect_record::Kind::intent),"planned recovery generation binding");
        auto compact=origin; std::erase(compact,'-');
        // A fresh boot has a fresh native digest. Bind the old digest to its
        // protected admission, then compare the persistent context explicitly.
        const auto stored=Json::parse(read_record_bytes(directory,"health-admission-"+compact+".json"));
        boot_effect_record::exact(stored,{"format","version","native_sha256","admission"});
        need(stored.at("format")=="sbk.edge.native-health-admission" && stored.at("version")==1 &&
             stored.at("native_sha256")==intent.at("context").at("native_admission_sha256") &&
             stored.at("admission")==intent.at("context").at("admission"),"planned recovery original admission");
        const auto admitted=channel::decode_confirmation_response(stored.at("admission").get<std::string>());
        need(admitted && admitted->observation,"planned recovery admission schema");
        const auto& binding=admitted->observation->binding; const auto& context=actual.supervisor->startup().context;
        need(binding.hardware==context.hardware && binding.config==context.config && binding.data==context.data,"planned recovery persistent context changed");
        const auto images=generation_->images(); const auto index=role==rauc_install_record::Slot::a?0U:1U;
        rauc_health_plan_record::Observation out{read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36),
            rauc_install_record::read_slot(slot_),images[index],images[1U-index],rauc_install_nor::health_preimage_stamp(sector,{role}),{}};
        try { out.confirmed=rauc_install_nor::stamp(sector,{role}); } catch (const std::runtime_error&) {}
        const auto state=variables(sector);
        if (state.contains("SBK_HEALTH_OP")) { out.marker_operation=state.at("SBK_HEALTH_OP"); }
        if (state.contains("SBK_HEALTH_BOOT")) { out.marker_boot=state.at("SBK_HEALTH_BOOT"); }
        const auto leaf=rauc_health_plan_journal::name(intent.at("operation").get<std::string>()); struct stat stored_plan{};
        if (!::fstatat(directory,leaf.c_str(),&stored_plan,AT_SYMLINK_NOFOLLOW)) {
            const auto plan=rauc_health_plan_record::decode(read_record_bytes(directory,leaf));
            need(plan.has_value(),"native historical measurement plan");
            out.historical_confirmed=rauc_install_nor::historical_health_stamp(*plan,sector,out.boot,out.running);
        } else { need(errno==ENOENT,"native historical plan lookup"); }
        return out;
    }
    channel::StorageCatalogSettings settings_; native::NorBootPolicy policy_; Clock& clock_;
    std::string slot_; update::Identity boot_{}; update::Digest hardware_{}; Json installed_, paired_;
    std::map<std::string, native::ExecutableFileIdentity> images_;
    std::shared_ptr<const native::PinnedConfiguration> hardware_file_;
    std::unique_ptr<root_reader_source::SlotPair> readers_;
    std::optional<rauc_generation_source::View> generation_;
    std::unique_ptr<rauc_health_capacity::Bank> capacity_;
    mutable std::unique_ptr<rauc_health_capacity::Bank::Session> active_capacity_;
};
}
