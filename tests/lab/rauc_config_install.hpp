#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_config_installed_reference.hpp"
#include "rauc_health_window.hpp"
#include "rauc_install_guard.hpp"

namespace sbk::edge::rauc_config_install {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace launch = rauc_config_branch_writer;
namespace development = update::development;
namespace install = rauc_install_record;
namespace journal = rauc_install_journal;
namespace mc = ipc::manager_config;

class Job final {
public:
    Job(std::string_view filename, const native::NorBootPolicy& nor, const install::Intent& intent, Clock& clock,
        const rauc_config_slot_mount::MountNamespace* namespace_scope, const std::optional<std::string>& expected_checkpoint,
        const std::optional<std::filesystem::path>& expected_health_window_root)
        : nor_(nor), clock_(clock), operation_(begin(clock, 30000)), deadline_(launch::SteadyClock::now()+30s),
          namespace_scope_(namespace_scope) {
        using development::root_branch_number;
        using development::root_branch_path;
        need(!::getuid() && !::getgid() && !::geteuid() && !::getegid(), "COW installer Root identity");
        policy_ = launch::pin_policy(root_branch_path(Json(filename)), operation_);
        const auto config = launch::read_policy(policy_->bytes(), "sbk.edge.rauc-config-install",
            {"format", "version", "scope", "installed_trust", "candidate", "metadata", "records", "manager"});
        const auto& scope = config.at("scope");
        install::record::exact(scope, {"plan_path", "actor_id", "trace_id", "registry_revision"});
        plan_ = development::read_root_branch_plan(scope.at("plan_path"), operation_);
        actor_ = scope.at("actor_id").get<std::string>();
        trace_ = scope.at("trace_id").get<std::string>();
        revision_ = root_branch_number<std::uint64_t>(scope.at("registry_revision"));
        need(revision_ > 1 && install::record::hex(actor_,32) && install::record::hex(trace_,32), "COW install hold identity");

        const auto trust = development::load_installed_bootstrap(root_branch_path(config.at("installed_trust")), operation_);
        need(trust.bootstrap != nullptr,"COW install protected trust");
        trust_ = trust.bootstrap;
        const auto& archives = trust_->settings();
        const auto candidate = development::parse_installed_request(config.at("candidate").get<std::string>());
        need(candidate && hs(candidate->job)==intent.job && hs(candidate->sha256)==intent.bundle_sha256, "COW install bundle scope");
        candidate_ = launch::authenticate_archive(archives,archives.candidate_stage,*candidate,operation_);
        need(hs(candidate_->document().sha256())==intent.release_sha256 && intent.release_sha256==plan_.plan.target_release_sha256,
            "COW install signed manifest");
        resources_ = launch::reopen_job(config,nor_,plan_.plan,operation_,deadline_);
        need(resources_.health_window_root == expected_health_window_root && (!expected_health_window_root || archives.slots),
            "COW install health window preflight changed or trust is below v2");
        const auto& job=resources_.session->request().scope;
        need(!resources_.reservation->metadata_complete() && job.generation==intent.generation && job.job_id==intent.job &&
            job.installation_operation==intent.job && job.release_sha256==intent.release_sha256 &&
            job.source_slot==install::slot_name(intent.source) && job.target_slot==install::slot_name(intent.target),
            "COW install exact reserved job");
        const storage::FileOperation work{deadline_,operation_.stop};
        checkpoint_ = launch::open_job_checkpoint(resources_.checkpoint_root,*resources_.publisher,operation_,work);
        const auto active_checkpoint = checkpoint_ ? checkpoint_->checked_view() : std::nullopt;
        need(expected_checkpoint.has_value() == active_checkpoint.has_value() &&
            (!expected_checkpoint || *expected_checkpoint == active_checkpoint->sha256), "COW install checkpoint changed after preflight");
        const auto metadata=resources_.publisher->inspect(work,update::RootMetadataRead::read_only);
        if (archives.slots) {
            const auto boot = native::capture_linux_nor_boot(nor_, operation_);
            need(boot.boot && boot.boot->facts().current_slot == resources_.reservation->request().source_slot &&
                 boot.boot->facts().current_bootname == job.source_slot, "COW install inactive slot scope");
            inactive_ = rauc_config_slot_mount::open(archives, nor_, *boot.boot, operation_, namespace_scope_);
        }
        authenticated_=launch::authenticate_installed_archives(*trust_,metadata.context.get(),
            resources_.reservation->request().source_slot,operation_);
        boot_id_=intent.boot;
        std::erase(boot_id_,'-');
        auto [prepared,source]=launch::manager_readers(config.at("manager"));
        prepared_=std::make_unique<update::PreparedBranchClient>(std::move(prepared));
        source_=std::make_unique<update::SourceMaintenanceClient>(std::move(source));
    }

    void begin_effect() {
        need(!released_, "COW install retained pair already released");
        check_effect();
    }

    void prepare_reference() {
        if(!trust_->settings().slots){return;}
        need(readers_!=nullptr,"COW installed reference missing retained reader");
        rauc_config_installed_reference::prepare(*trust_,rauc_config_installed_reference::target(resources_.reservation->request().target),
            *candidate_,readers_->current().reference().reference().files,operation_);
        begin_effect();
    }

    [[nodiscard]] bool manages_target_mount() const noexcept { return inactive_ != nullptr; }

    void release_target_for_install() {
        need(inactive_ && readers_ && !released_, "COW install inactive slot not prepared");
        check_effect();
        const auto& fallback = readers_->fallback();
        released_ = ReleasedTarget{readers_->retain_current(), hs(fallback.reference().reference().manifest)};
        readers_.reset();
        inactive_->release();
    }

    void publish_reference(const install::Intent& intent,const install::Receipt& receipt) const {
        if(!trust_->settings().slots){return;}
        // Readback is already durably complete and the installer is quiescent.
        // Publication has its own bounded verification phase; it does not
        // renew any permission to write a block device.
        auto publication=begin(clock_,30000);
        publication.stop=operation_.stop;
        const auto publication_deadline=launch::SteadyClock::now()+30s;
        const auto policy_error=policy_->check(publication);
        const auto plan_error=plan_.input->check(publication);
        if(policy_error!=native::ReleaseFilesError::none||plan_error!=native::ReleaseFilesError::none){
            throw std::runtime_error("COW install publication inputs_"+std::to_string(static_cast<unsigned>(policy_error))+"_"+
                std::to_string(static_cast<unsigned>(plan_error)));
        }
        need(resources_.session->check({publication_deadline,publication.stop}).ok(),"COW install publication record session changed");
        need(resources_.reservation->valid(),"COW install publication reservation changed");
        rauc_config_installed_reference::publish(*trust_,rauc_config_installed_reference::target(resources_.reservation->request().target),
            intent,receipt,nor_,publication,namespace_scope_);
    }

    void check_effect() {
        using NativeError=native::ReleaseFilesError;
        // Slow descriptor/IPC checks have their own bounded work window. The
        // final grant still uses a new 500 ms boot proof below.
        const auto window=begin(clock_,5000);
        if (reserved_health_window_) { reserved_health_window_->check_virgin(operation_); }
        if (checkpoint_) { checkpoint_->check(window); }
        // Negotiate both authenticated sessions before capturing the immutable
        // 500 ms file proof. Discard these warm-up observations; exact fresh
        // observations below remain mandatory for every grant.
        const auto warmed_target=prepared_->capture(plan_.plan,launch::SteadyClock::now()+2s);
        const auto warmed_source=source_->capture(plan_.plan,launch::SteadyClock::now()+2s);
        need(warmed_target.observation&&warmed_source.observation,"COW install Manager preflight absent");
        if(!released_){
            const auto verified=authenticated_.verify(window);
            need(verified.pair!=nullptr,"COW install authenticated retained pair");
            readers_=verified.pair;
        }else{
            // The old inactive tree was deliberately unmounted by this Job.
            // Its reader measurement is historical transition evidence, not a
            // revived file proof. Source files are freshly hashed and verified;
            // the exclusive unclaimed target and signed fallback remain bound.
            inactive_->require_unclaimed();
            const auto current=native::verify_release_files(authenticated_.current_files,authenticated_.current,window);
            need(current.files!=nullptr,"COW install fresh source reader");
            released_->current=current.files;
        }
        const auto until=launch::SteadyClock::now()+2s;
        auto reader_error=NativeError::none;
        const auto check_readers = [&](const update::UpdateWindow& work) {
            if (readers_) { reader_error=readers_->check(work);return reader_error==NativeError::none; }
            const auto now = clock_.now();
            if(!released_||!now||!operation_.contains(*now)){reader_error=NativeError::window_closed;return false;}
            if(authenticated_.fallback->check(work)!=native::ReleaseVerifyError::none){reader_error=NativeError::signature_unavailable;return false;}
            reader_error=released_->current->check(work);
            return reader_error==NativeError::none;
        };
        need(operation_.live()&&check_readers(window)&&policy_->check(window)==NativeError::none&&
             plan_.input->check(window)==NativeError::none&&trust_->check(window)==NativeError::none&&
             candidate_->check(window)==native::ReleaseVerifyError::none,"COW install retained proof expired");
        storage::FileOperation work;
        work.deadline=until;
        const auto metadata=resources_.publisher->inspect(work,update::RootMetadataRead::read_only);
        need(metadata.reservation==resources_.reservation&&metadata.phase==update::RootConfigPublicationPhase::complete&&
             !resources_.reservation->metadata_complete()&&metadata.selection&&metadata.context&&
             resources_.session->check(work).ok(),"COW install reservation changed");
        const auto& req=resources_.reservation->request();
        const auto& scope=resources_.session->request().scope;
        const auto sector=environment();
        const auto boot=native::capture_linux_nor_boot(nor_,window);
        need(boot.boot&&hs(boot.boot->facts().boot)==boot_id_&&boot.boot->facts().current_slot==req.source_slot&&
            boot.boot->facts().current_bootname==scope.source_slot&&boot.boot->facts().attempts.size()==2,"COW install current native slot");
        const auto& selections=metadata.selection->selections().slots;
        const auto source_row=std::ranges::find(selections,req.source_slot,&storage::ConfigBranchSlotSelection::slot);
        need(source_row!=selections.end()&&source_row->branch_id==plan_.plan.source_branch_id,"COW install source selection");
        const auto check_selection = [&](std::string_view slot, std::string_view release) {
            const auto row = std::ranges::find(selections, slot, &storage::ConfigBranchSlotSelection::slot);
            need(row != selections.end() && row->release_sha256 == release && row->reset_epoch == scope.reset_epoch &&
                 row->reset_generation == scope.reset_generation, "COW install retained selection changed");
        };
        std::vector<std::pair<std::string,native::ConfigBranchSlotDevice>> measured_slots;
        const auto check_slot = [&](const native::VerifiedReleaseFiles& files, std::string_view slot) {
            const auto& reference = files.reference().reference();
            const auto reader = files.config_branch_slot_reader(window);
            need(reference.slot==slot,"COW install retained reader slot changed");
            if(!reader.device){throw std::runtime_error("COW install retained slot reader_"+
                std::to_string(static_cast<unsigned>(reader.error)));}
            // ELF/filesystem verification may outlive a boot sample. Retain
            // these DTOs under the pinned reader lifetime; bind them only to
            // the final newly captured native boot below.
            measured_slots.emplace_back(std::string(slot),*reader.device);
            check_selection(slot, hs(reference.manifest));
        };
        check_slot(readers_ ? readers_->current() : *released_->current, req.source_slot);
        if (readers_) {
            check_slot(readers_->fallback(), req.target.slot);
        } else {
            check_selection(req.target.slot, released_->fallback_manifest);
            inactive_->require_unclaimed();
        }
        const auto prepared=prepared_->capture(plan_.plan,until);
        const auto held=source_->capture(plan_.plan,until);
        need(prepared.observation&&held.observation&&prepared.observation->valid()&&held.observation->valid(),"COW install Manager proof absent");
        const auto& branch=prepared.observation->reply();
        const auto& maintenance=held.observation->reply();
        need(maintenance.maintenance.has_value(),"COW install missing durable source hold");
        const auto& h=*maintenance.maintenance;
        need(branch.record&&branch.producer==maintenance.producer&&branch.plan_sha256==maintenance.plan_sha256,
            "COW install Manager producer or plan changed");
        need(prepared.observation->boot()==boot.boot->facts().boot&&held.observation->boot()==boot.boot->facts().boot,
            "COW install Manager boot identity changed");
        need(maintenance.registry_revision==revision_,"COW install Manager registry revision changed");
        need(h.source==mc::BranchChangeSource::service&&hs(h.actor)==actor_&&hs(h.trace)==trace_&&h.trace==branch.record->trace,
            "COW install Manager actor or trace changed");
        need(hs(h.reset_epoch)==scope.reset_epoch&&
            h.reset_epoch==branch.record->reset_epoch&&h.reset_generation==scope.reset_generation&&
            h.reset_generation==branch.record->reset_generation,"COW install Manager reset namespace changed");
        if(!check_readers(window)){throw std::runtime_error("COW install retained reader recheck_"+
            std::to_string(static_cast<unsigned>(reader_error)));}
        const auto final_window=begin(clock_,500);
        const auto measured_boot=reobserve_boot(nor_,*boot.boot,sector,final_window);
        for(const auto& [slot,device]:measured_slots){
            need(measured_boot->check_slot_device(slot,device,final_window)==NativeError::none,
                "COW install final retained slot device changed");
        }
        need(prepared.observation->valid()&&held.observation->valid()&&check_readers(final_window)&&
             measured_boot->check(final_window)==NativeError::none,"COW install final admission expired");
        const auto reader_until = readers_ ? readers_->valid_until_ms() : released_->current->valid_until_ms();
        grant_until_=std::min({operation_.deadline_ms,final_window.deadline_ms,measured_boot->valid_until_ms(),reader_until,
            held.observation->valid_until_ns()/1'000'000,prepared.observation->valid_until_ns()/1'000'000});
        require_grant_window();
    }

    std::shared_ptr<rauc_journal_slots::Publisher> bind(int directory,int lease,const install::Intent& final_intent) {
        const auto history=rauc_journal_slots::Retained::open(*resources_.records,resources_.session->request().scope.reservation_id,
            directory,lease,{deadline_,operation_.stop},0,0,checkpoint_,resources_.retained_health_windows);
        const auto inventory=root_reader_inventory::capture(directory,lease,{},0,0,root_reader_inventory::FormatSet::fallback_install,history.get());
        need(inventory.sha256==final_intent.inventory_sha256,"COW install predecessor inventory changed");
        const auto current=resources_.session->read("journal-binding");
        need(current.ok(),"COW install journal binding unreadable");
        if (resources_.health_window_root) {
            using Store = rauc_health_window::Store;
            // The disarm guard supplies the exact proposed NOR postimage here,
            // before it can record a disarm intent or grant a physical effect.
            need(!reserved_health_window_, "COW install health window already bound");
            reserved_health_window_ = Store::create(*resources_.health_window_root, final_intent, operation_, {},
                Store::Reservation::allow_virgin_retry);
            reserved_health_window_->check_virgin(operation_);
        }
        const bool fresh=current.state==update::RootJobRecordState::unused_bytes;
        return std::make_shared<rauc_journal_slots::Publisher>(resources_.session,directory,lease,final_intent,fresh,0,0,
            rauc_journal_slots::Publisher::Profile::fixed_health,history);
    }

    std::int64_t deadline_ms() const noexcept { return grant_until_; }
    void require_grant_window() const {
        const auto sample=clock_.now();
        need(sample&&sample->monotonic_ms<grant_until_&&operation_.contains(*sample),"COW install grant deadline");
    }

private:
    struct ReleasedTarget {
        std::shared_ptr<const native::VerifiedReleaseFiles> current;
        std::string fallback_manifest;
    };

    static update::UpdateWindow begin(const Clock& clock,std::int64_t lifetime_ms) {
        const auto sample=clock.now();need(sample.has_value(),"COW install clock");
        return {clock,*sample,sample->monotonic_ms+lifetime_ms,5,{}};
    }

    const native::NorBootPolicy& nor_;
    Clock& clock_;
    const update::UpdateWindow operation_;
    const launch::SteadyClock::time_point deadline_;
    const rauc_config_slot_mount::MountNamespace* const namespace_scope_;
    std::shared_ptr<const native::PinnedConfiguration> policy_;
    development::PinnedRootBranchPlan plan_;
    std::shared_ptr<const development::InstalledBootstrap> trust_;
    launch::AuthenticatedInstalledArchives authenticated_;
    std::shared_ptr<const native::SignatureVerifiedRelease> candidate_;
    std::unique_ptr<rauc_config_slot_mount::View> inactive_;
    std::shared_ptr<const native::VerifiedInstalledPair> readers_;
    std::optional<ReleasedTarget> released_;
    launch::HeldJob resources_;
    std::unique_ptr<rauc_health_window::Store> reserved_health_window_;
    std::shared_ptr<const rauc_lineage_checkpoint::Reader> checkpoint_;
    std::unique_ptr<update::PreparedBranchClient> prepared_;
    std::unique_ptr<update::SourceMaintenanceClient> source_;
    std::string actor_,trace_,boot_id_;
    std::uint64_t revision_{};
    std::int64_t grant_until_{};
};
} // namespace sbk::edge::rauc_config_install
