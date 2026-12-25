#pragma once

#include "rauc_generation_source.hpp"
#include "rauc_health_window.hpp"
#include "rauc_install_guard.hpp"
#include "rauc_journal_slot_adapter.hpp"
#include <sbk_edge/update/root_job_broker.hpp>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace sbk::edge::rauc_config_branch_writer {
using namespace boot_effect_lab;
namespace release_install=rauc_install_record;
namespace release_journal=rauc_install_journal;
namespace release_slots=rauc_install_support;
using ReleaseBoot=update::RootBranchReleaseBoot;

inline void release_timing(const char* phase, std::chrono::steady_clock::time_point started,
        const update::UpdateWindow& window, std::int64_t boot_until=0, std::int64_t pair_until=0,
        unsigned code=0) noexcept {
    const auto now=window.clock.now();
    const auto remaining=[&](std::int64_t until) { return now&&until ? until-now->monotonic_ms : 0; };
    const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started);
    (void)std::fprintf(stderr,"cow source release phase=%s elapsed_us=%lld clock=%u open=%u stop=%u root_ms=%lld boot_ms=%lld pair_ms=%lld code=%u\n",
        phase,static_cast<long long>(elapsed.count()),unsigned(now.has_value()),unsigned(now&&window.contains(*now)),
        unsigned(window.stop.stop_requested()),static_cast<long long>(remaining(window.deadline_ms)),
        static_cast<long long>(remaining(boot_until)),static_cast<long long>(remaining(pair_until)),code);
}

inline rauc_record_publication::Work release_journal_work(const update::UpdateWindow& window) {
    const auto sample = window.sample();
    need(sample.has_value(), "source release journal window expired");
    return {std::chrono::steady_clock::now()+std::chrono::milliseconds(window.deadline_ms-sample->monotonic_ms),
        window.stop, [](const void* context) noexcept {
            return static_cast<const update::UpdateWindow*>(context)->live();
        }, &window};
}

// Logical slot IDs and bootloader names have different namespaces. This
// compares their policy binding only; it cannot attest native boot or grant.
inline bool release_metadata_slots_match(const platform::linux::NorBootPolicy& policy,
        const update::RootConfigPublicationRequest& metadata,const update::RootJobRecordScope& records,
        const platform::linux::LinuxBootFacts& boot,ReleaseBoot role) {
    const auto source=std::ranges::find(policy.slots,metadata.source_slot,&platform::linux::BootRootSlot::id);
    const auto target=std::ranges::find(policy.slots,metadata.target.slot,&platform::linux::BootRootSlot::id);
    if(source==policy.slots.end()||target==policy.slots.end()||source==target||
       source->bootname!=records.source_slot||target->bootname!=records.target_slot){return false;}
    const auto& running=role==ReleaseBoot::fallback?*source:*target;
    return boot.current_slot==running.id&&boot.current_bootname==running.bootname;
}

struct ReleaseReadback {
    release_install::Slot running;
    std::uint64_t image_bytes;
    std::string boot, sector, running_image_sha256, other_image_sha256;
};
struct ReleaseConfirmation {
    std::string boot, operation;
    std::uint32_t generation;
};

inline std::string verified_release_health(const release_journal::State& state,const ReleaseReadback& actual,
        const update::RootJobRecordScope& scope,std::string_view bundle_sha256,ReleaseBoot role=ReleaseBoot::target) {
    need(state.latest&&state.latest_activation&&state.latest_good&&!state.staging&&!state.fallback_pending,
         "source release requires a completed current health record");
    const auto view=rauc_generation_source::bind(*state.latest,*state.latest_activation);
    const auto& install=view.installed;
    const auto& good=state.latest_good->value;
    const auto variables_now=variables(actual.sector);
    const bool fallback=role==ReleaseBoot::fallback;
    const auto running=fallback?install.source:install.target;
    need(state.latest_activation->intent.version==2&&install.generation==scope.generation&&install.job==scope.job_id&&
         install.job==scope.installation_operation&&install.release_sha256==scope.release_sha256&&install.bundle_sha256==bundle_sha256&&
         release_install::slot_name(install.source)==scope.source_slot&&release_install::slot_name(install.target)==scope.target_slot&&
         running==actual.running&&install.boot!=actual.boot&&install.image_bytes==actual.image_bytes&&
         (fallback?install.source_sha256:install.candidate_sha256)==actual.running_image_sha256&&
         (fallback?install.candidate_sha256:install.source_sha256)==actual.other_image_sha256,
         "source release installed configuration slot scope");
    need(good.generation==install.generation&&good.install_sha256==view.install_sha256&&good.activation_sha256==view.activation_sha256&&
         good.running==running&&good.boot==actual.boot&&good.source_sha256==actual.running_image_sha256&&
         good.other_sha256==actual.other_image_sha256&&good.nor==rauc_install_nor::stamp(actual.sector,{actual.running})&&
         rauc_generation_source::matches_markers(view,variables_now)&&variables_now.at("SBK_HEALTH_BOOT")==good.boot&&
         variables_now.at("SBK_HEALTH_OP")==good.operation,"source release needs last-good of this boot and slot");
    return release_install::record::sha(state.latest_good->bytes);
}

inline std::string verify_release_journal(int directory,int lease,const ReleaseReadback& actual,
        const update::RootJobRecordScope& scope,std::string_view bundle_sha256,
        const std::shared_ptr<rauc_record_publication::Publisher>& publication,
        const std::optional<ReleaseConfirmation>& confirmation,unsigned uid=0,unsigned gid=0) {
    const release_journal::Journal journal(directory,lease,release_journal::DisarmPolicy::required,
        uid,gid,{},release_journal::FallbackPolicy::supported,publication);
    if (publication && publication->health_window_storage()) {
        const auto inventory = root_reader_inventory::capture(directory, lease, {}, uid, gid,
            root_reader_inventory::FormatSet::fallback_install, publication.get());
        need(inventory.install && !inventory.install->pending, "source release requires a closed health window");
    }
    const auto state=journal.snapshot();
    const auto retained=verified_release_health(state,actual,scope,bundle_sha256,confirmation?ReleaseBoot::fallback:ReleaseBoot::target);
    if(confirmation){
        const auto& good=state.latest_good->value;
        auto compact=good.boot;
        std::erase(compact,'-');
        need(confirmation->boot==compact&&confirmation->generation==good.generation&&
             confirmation->operation==good.operation&&good.nor.target_attempts==0,"fallback release health handoff changed");
        const auto view=rauc_generation_source::capture_sector(directory,lease,actual.boot,actual.running,actual.sector,uid,gid,publication);
        need(!view.recovery_only&&view.proves_source_fallback(actual.running),"fallback release lacks exhausted trial proof");
    }
    return retained;
}

// Preparation pins the verified journal and its expected last-good hash. It
// carries no boot/lease authority. Each grant/dispatch still reads the journal
// afresh; a later window can only narrow the original Root operation.
class PreparedReleaseProof final {
public:
    bool journal_unchanged(const update::UpdateWindow& window) const noexcept {
        try {
            return within_window(window)&&records_->valid()&&recheck_(window)&&within_window(window);
        }catch(...){return false;}
    }
private:
    friend class ReleaseProofIssuer;
    PreparedReleaseProof(std::shared_ptr<update::RootJobRecordSession> records,
            std::shared_ptr<const ReleaseReadback> actual,ReleaseBoot role,
            std::function<bool(const update::UpdateWindow&)> recheck,const update::UpdateWindow& window)
        :records_(std::move(records)),actual_(std::move(actual)),role_(role),recheck_(std::move(recheck)),
         clock_(&window.clock),issued_(window.issued),deadline_ms_(window.deadline_ms),
         suspend_ms_(window.suspend_ms),stop_(window.stop){}
    bool within_window(const update::UpdateWindow& window) const noexcept {
        if(&window.clock!=clock_||window.issued.monotonic_ms<issued_.monotonic_ms||
           window.deadline_ms>deadline_ms_||window.suspend_ms>suspend_ms_){return false;}
        const update::UpdateWindow original{window.clock,issued_,deadline_ms_,suspend_ms_,stop_};
        return original.live()&&window.live();
    }
    const std::shared_ptr<update::RootJobRecordSession> records_;
    const std::shared_ptr<const ReleaseReadback> actual_;
    const ReleaseBoot role_;
    const std::function<bool(const update::UpdateWindow&)> recheck_;
    const update::UpdateClock* const clock_; // Compared only; the call supplies the live clock.
    const update::ClockPair issued_;
    const std::int64_t deadline_ms_,suspend_ms_;
    const std::stop_token stop_;
};

class ReleaseProofIssuer final {
public:
    static ReleaseReadback measure(const platform::linux::NorBootPolicy& policy,const update::UpdateWindow& window) {
        const auto captured=platform::linux::capture_linux_nor_boot(policy,window);
        need(captured.boot!=nullptr,"source release native boot");
        const auto running=release_slots::roles(captured.boot->facts().current_bootname);
        const auto boot=read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
        need(running&&rauc_install_guard::boot_matches(captured.boot->facts(),*running,boot)&&
             release_slots::matches_root(captured.boot->facts(),policy,*running,
                 release_slots::identity(running->source()),release_slots::identity(running->target())),
             "source release boot devices");
        // The generation installer admits only the version 4 slot geometry.
        ReleaseReadback readback{running->running,release_install::large_slot_bytes,boot,environment(),
            release_slots::device_hash(running->source().device,release_install::large_slot_bytes),
            release_slots::device_hash(running->target().device,release_install::large_slot_bytes)};
        (void)reobserve_boot(policy,*captured.boot,readback.sector,window);
        return readback;
    }

    static std::shared_ptr<const PreparedReleaseProof> prepare(int directory,int lease,ReleaseReadback actual,
            const std::shared_ptr<update::RootJobRecordSession>& records,
            std::string bundle_sha256,const update::UpdateWindow& window,std::shared_ptr<const rauc_journal_slots::Retained> history,
            std::optional<ReleaseConfirmation> confirmation={},unsigned uid=0,unsigned gid=0,
            const std::optional<std::filesystem::path>& health_window_root={},bool trace=false) {
        const auto role=confirmation?ReleaseBoot::fallback:ReleaseBoot::target;
        need(records&&records->valid()&&window.live(),"source release preparation window and records");
        const auto directory_pin=std::make_shared<const Fd>(::fcntl(directory,F_DUPFD_CLOEXEC,3));
        const auto lease_pin=std::make_shared<const Fd>(::fcntl(lease,F_DUPFD_CLOEXEC,3));
        need(directory_pin->get()>=0&&lease_pin->get()>=0,"source release journal descriptor pin");
        const auto activation=rauc_journal_slots::Publisher::open_installed(records,directory,lease,{},uid,gid,std::move(history));
        std::shared_ptr<rauc_record_publication::Publisher> publication=activation;
        std::shared_ptr<const root_reader_source::HealthWindowFloor> window_readers;
        std::shared_ptr<const rauc_health_window::Publisher> rolling;
        std::shared_ptr<const rauc_health_window::Publisher::ReleaseSourcePin> rolling_pin;
        std::shared_ptr<const rauc_journal_slots::Publisher::ActivationSource> activation_pin;
        const auto checkpoint=activation->committed_checkpoint();
        if (health_window_root || checkpoint) {
            const auto roles = release_slots::SlotRoles{actual.running};
            const auto current = root_reader_source::readonly_slot(roles.current_index());
            const auto other = root_reader_source::readonly_slot(1U-roles.current_index());
            if (checkpoint) {
                const root_reader_source::FileView a(current.get(),0,0), b(other.get(),0,0);
                need(a.lineage_checkpoint_supported(checkpoint->version)&&b.lineage_checkpoint_supported(checkpoint->version),
                     "source release checkpoint reader floor");
                a.check();b.check();
            }
            if (health_window_root) {
                window_readers = std::make_shared<root_reader_source::HealthWindowFloor>(current.get(), other.get());
                activation_pin = activation->pin_activation_source(window, release_journal_work(window));
                const auto& source = activation_pin->records();
                const auto generation = static_cast<std::uint32_t>(records->request().scope.generation);
                const auto intent = release_install::decode_intent(source.at(release_journal::Leaf{generation, release_journal::Kind::intent}.name()));
                need(intent.has_value(), "source release health window install intent");
                auto store = std::make_unique<rauc_health_window::Store>(*health_window_root, *intent, window);
                auto view=rauc_health_window::Publisher::open_read_only(directory,lease,std::move(store),*intent,source,uid,gid);
                rolling_pin=view->pin_release_source(window);
                publication=view;
                rolling=std::move(view);
            }
        }
        const auto measured=std::make_shared<const ReleaseReadback>(std::move(actual));
        const auto retained=verify_release_journal(directory,lease,*measured,records->request().scope,bundle_sha256,
            publication,confirmation,uid,gid);
        const auto trace_count=trace ? std::make_shared<std::atomic_uint>(0) : nullptr;
        auto recheck=[directory_pin,lease_pin,publication,activation,window_readers,rolling,rolling_pin,
                activation_pin=std::move(activation_pin),measured,scope=records->request().scope,
                retained,confirmation=std::move(confirmation),bundle_sha256=std::move(bundle_sha256),uid,gid,trace_count](const update::UpdateWindow& original){
            const auto started=std::chrono::steady_clock::now();
            const bool report=trace_count&&trace_count->fetch_add(1)<4U;
            if(report){release_timing("recheck_enter",started,original);}
            if (rolling) {
                window_readers->check();
                activation->check_owner(directory_pin->get(),lease_pin->get(),uid,gid);
                activation->check_activation_source(*activation_pin,original,release_journal_work(original));
                if(report){release_timing("recheck_readers_and_activation",started,original);}
                rolling->check_release_source(*rolling_pin,original);
                if(report){release_timing("recheck_rolling_source",started,original);}
                return original.live();
            }
            const auto matched=verify_release_journal(directory_pin->get(),lease_pin->get(),*measured,scope,bundle_sha256,
                publication,confirmation,uid,gid)==retained;
            if(report){release_timing("recheck_journal",started,original);}
            return matched&&original.live();
        };
        const auto prepared=std::shared_ptr<const PreparedReleaseProof>(
            new PreparedReleaseProof(records,measured,role,std::move(recheck),window));
        need(prepared->journal_unchanged(window),"source release prepared journal changed");
        return prepared;
    }

    static std::shared_ptr<const update::RootBranchReleaseProof> issue(std::shared_ptr<const PreparedReleaseProof> prepared,
            const std::shared_ptr<const update::RootConfigReservation>& metadata,
            const std::shared_ptr<const platform::linux::ObservedLinuxBoot>& boot,
            const platform::linux::NorBootPolicy& policy,const update::UpdateWindow& window,
            std::function<bool(const update::UpdateWindow&)> check_rolling_inputs={},bool trace=false) {
        using Error=platform::linux::ReleaseFilesError;
        need(prepared&&metadata&&metadata->metadata_complete()&&boot&&prepared->records_->valid()&&
             prepared->within_window(window),"source release native binding inputs");
        const auto& scope=prepared->records_->request().scope;
        const auto& target=metadata->request().target;
        const auto& actual=*prepared->actual_;
        const auto role=prepared->role_;
        need(release_metadata_slots_match(policy,metadata->request(),scope,boot->facts(),role)&&
             target.job_id==scope.job_id&&target.install_operation_id==scope.installation_operation&&
             target.install_generation==scope.generation&&target.release_sha256==scope.release_sha256&&
             target.reset_epoch==scope.reset_epoch&&target.reset_generation==scope.reset_generation&&
             rauc_install_guard::boot_matches(boot->facts(),{actual.running},actual.boot)&&
             boot->check(window)==Error::none&&environment()==actual.sector&&window.live(),
             "source release fresh metadata and boot binding");
        // All slow preparation preceded preflight completion. The broker's
        // check before reply and its check before dispatch still revalidate
        // the complete journal and exact physical preimage under this lease.
        const auto traces=trace ? std::make_shared<std::atomic_uint>(0) : nullptr;
        auto recheck=[prepared,boot,check_rolling_inputs=std::move(check_rolling_inputs),traces](const update::UpdateWindow& original){
            const auto started=std::chrono::steady_clock::now();
            const bool report=traces&&traces->fetch_add(1)<4U;
            const auto mark=[&](const char* phase,unsigned code=0){
                if(report){release_timing(phase,started,original,boot->valid_until_ms(),0,code);}
            };
            const char* phase="proof_boot";
            try {
                if(const auto error=boot->check(original);error!=Error::none){mark(phase,static_cast<unsigned>(error));return false;}
                phase="proof_nor_before";
                if(environment()!=prepared->actual_->sector){mark(phase);return false;}
                phase="proof_journal";
                if(!prepared->journal_unchanged(original)){mark(phase);return false;}
                phase="proof_rolling_inputs";
                if(check_rolling_inputs&&!check_rolling_inputs(original)){mark(phase);return false;}
                phase="proof_nor_after";
                if(environment()!=prepared->actual_->sector){mark(phase);return false;}
                phase="proof_window";
                if(!original.live()){mark(phase);return false;}
                mark("proof_complete");
                return true;
            } catch (...) {
                mark(phase);
                throw;
            }
        };
        return std::shared_ptr<const update::RootBranchReleaseProof>(
            new update::RootBranchReleaseProof(metadata,prepared->records_,boot,role,std::move(recheck)));
    }
};
} // namespace sbk::edge::rauc_config_branch_writer
