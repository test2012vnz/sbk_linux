#pragma once

#include "rauc_reader_source.hpp"
#include "rauc_install_record.hpp"
#include <sbk_edge/update/root_job_broker.hpp>

namespace sbk::edge::rauc_health_window_recovery {class Actor;}
namespace sbk::edge::rauc_health_window_owner {
using boot_effect_lab::need;
using Clock=std::chrono::steady_clock;

// Resource/content I/O scope only. This lease does not attest to a native boot,
// signed image mapping, health sample, NOR effect or permission to replay one.
// The Root coordinator supplies those separate proofs before foreground use.
class Lease final {
public:
    Lease(const Lease&)=delete;
    Lease& operator=(const Lease&)=delete;
    Lease(Lease&&)=delete;
    Lease& operator=(Lease&&)=delete;
    static std::shared_ptr<const Lease> acquire(std::shared_ptr<update::RootConfigPublisher> owner,
            std::shared_ptr<const update::RootConfigReservation> metadata,std::shared_ptr<update::RootJobRecordSession> records,
            std::shared_ptr<const update::RootJobBrokerLease> broker,std::shared_ptr<const root_reader_source::HealthWindowFloor> readers,
            std::shared_ptr<const update::UpdateClock> clock,const update::UpdateWindow& original) {
        need(owner&&metadata&&records&&broker&&readers&&clock&& &original.clock==clock.get()&&original.live(),
             "health window Root I/O prerequisites");
        auto result=std::shared_ptr<const Lease>(new Lease(std::move(owner),std::move(metadata),std::move(records),
            std::move(broker),std::move(readers),std::move(clock),original));
        result->check();return result;
    }
    bool permits(const rauc_install_record::Intent& expected) const noexcept {
        return rauc_install_record::valid(expected)&&expected.generation==scope_.generation&&expected.job==scope_.job_id&&
            expected.release_sha256==scope_.release_sha256&&rauc_install_record::slot_name(expected.source)==scope_.source_slot&&
            rauc_install_record::slot_name(expected.target)==scope_.target_slot&&(!bootstrap_ || bootstrap_->intent==expected);
    }
    bool bootstrap_only() const noexcept {return bootstrap_.has_value();}
    bool preparation_only() const noexcept {return bootstrap_ && bootstrap_->preparation;}
    bool owns_records(const std::shared_ptr<update::RootJobRecordSession>& records) const noexcept {
        return records&&records==records_&&admitted();
    }
    const update::UpdateWindow& operation() const noexcept {return guarded_operation_;}
    std::chrono::steady_clock::time_point deadline() const noexcept {return deadline_;}
    bool admitted() const noexcept {
        return live_&&operation_.live()&&Clock::now()<deadline_&&records_->valid()&&
            (!broker_||(metadata_->valid()&&broker_->valid()));
    }
    storage::FileOperation file_operation() const noexcept {
        return {deadline_,operation_.stop,[](const void* self) noexcept{return static_cast<const Lease*>(self)->admitted();},this};
    }
    std::string timing() const {
        const auto sample = clock_->now();
        return " sample_ok=" + std::to_string(sample.has_value()) +
            " remaining_ms=" + std::to_string(sample ? operation_.deadline_ms - sample->monotonic_ms : 0) +
            " window_open=" + std::to_string(sample && operation_.contains(*sample)) +
            " steady_open=" + std::to_string(Clock::now() < deadline_) +
            " stop=" + std::to_string(operation_.stop.stop_requested()) +
            " session_valid=" + std::to_string(records_->valid());
    }
    void check() const {
        try{
            need(admitted(),"health window Root I/O lease revoked");
            if(broker_){
                need(broker_->check_connection()&&broker_->owns(*metadata_,*records_,plan_),"health window Root broker changed");
            }
            readers_->check();
            need(records_->request().scope==scope_&&(!metadata_||metadata_->request()==request_),"health window Root I/O scope changed");
            const auto committed=owner_->read_committed_job(metadata_id_,file_operation());
            if (!committed || *committed != request_ || (metadata_ && !metadata_->metadata_complete())) {
                throw std::runtime_error("health window committed metadata/reset unavailable" + timing());
            }
            const auto retained=records_->inspect_retention_binding(file_operation());
            if (!retained.ok() || !retained.binding) {
                throw std::runtime_error("health window record verification failed: record_error=" +
                    std::to_string(static_cast<int>(retained.error)) + " file_error=" +
                    std::to_string(static_cast<int>(retained.file_error)) + timing());
            }
            if (bootstrap_) {
                need(!retention_ || *retention_ == *retained.binding, "health window bootstrap retained records changed");
                retention_ = retained.binding;
            }
            need(admitted(), "health window Root I/O lease revoked after record verification");
            need(!broker_ || broker_->check_connection(), "health window Root broker changed after record verification");
            readers_->check();
            if(bootstrap_){
                const auto check_proof = [](std::string_view subject, platform::linux::ReleaseFilesError error) {
                    if (error != platform::linux::ReleaseFilesError::none) {
                        throw std::runtime_error("health window bootstrap " + std::string(subject) +
                            " proof failed: error=" + std::to_string(static_cast<int>(error)));
                    }
                };
                bootstrap_->check_inputs(operation_);
                if (!bootstrap_->preparation) {
                    check_proof("boot device", bootstrap_->boot->check_slot_devices(bootstrap_->devices, operation_));
                    check_proof("signed pair", bootstrap_->installed->check(operation_));
                }
                check_proof("policy", bootstrap_->policy->check(operation_));
            }
        }catch(...){live_=false;throw;}
    }
private:
    friend class sbk::edge::rauc_health_window_recovery::Actor;
    struct NativeBootstrap {
        std::string metadata_id;
        update::RootConfigPublicationRequest request;
        rauc_install_record::Intent intent;
        std::shared_ptr<const platform::linux::ObservedLinuxBoot> boot;
        std::shared_ptr<const platform::linux::VerifiedInstalledPair> installed;
        std::shared_ptr<const platform::linux::PinnedConfiguration> policy;
        std::array<platform::linux::BootSlotDevice,2> devices;
        std::function<void(const update::UpdateWindow&)> check_inputs;
        bool preparation{};
    };
    static std::shared_ptr<const Lease> acquire_preparation(std::shared_ptr<update::RootConfigPublisher> owner,
            std::shared_ptr<update::RootJobRecordSession> records,
            std::shared_ptr<const root_reader_source::HealthWindowFloor> readers,
            std::shared_ptr<const update::UpdateClock> clock, const update::UpdateWindow& original,
            Clock::time_point startup_deadline, NativeBootstrap proof) {
        const auto sampled = original.sample();
        need(owner && records && readers && clock && proof.boot && proof.installed && proof.policy && proof.check_inputs &&
            sampled && &original.clock == clock.get() && Clock::now() < startup_deadline,
            "health window bootstrap preparation prerequisites");
        using Error = platform::linux::ReleaseFilesError;
        need(proof.boot->check_slot_devices(proof.devices, original) == Error::none &&
            proof.installed->check(original) == Error::none && proof.policy->check(original) == Error::none,
            "health window bootstrap initial signed boot scope changed");
        constexpr auto maximum_preparation = std::chrono::seconds(5);
        constexpr auto budget_ms = std::chrono::duration_cast<std::chrono::milliseconds>(maximum_preparation).count();
        const auto deadline = sampled->monotonic_ms + std::min(budget_ms, original.deadline_ms - sampled->monotonic_ms);
        const update::UpdateWindow bounded{*clock, original.issued, deadline, original.suspend_ms, original.stop};
        proof.preparation = true;
        return std::shared_ptr<const Lease>(new Lease(std::move(owner), {}, std::move(records), {},
            std::move(readers), std::move(clock), bounded, std::move(proof),
            std::min(startup_deadline, Clock::now() + maximum_preparation)));
    }
    static std::shared_ptr<const Lease> acquire_bootstrap(std::shared_ptr<update::RootConfigPublisher> owner,
            std::shared_ptr<update::RootJobRecordSession> records,
            std::shared_ptr<const root_reader_source::HealthWindowFloor> readers,
            std::shared_ptr<const update::UpdateClock> clock,const update::UpdateWindow& original,
            Clock::time_point startup_deadline, const Lease& preparation, NativeBootstrap proof) {
        need(owner&&records&&readers&&clock&&proof.boot&&proof.installed&&proof.policy&&proof.check_inputs&&
            &original.clock==clock.get()&&original.live()&&Clock::now()<startup_deadline&&
            preparation.preparation_only()&&preparation.live_&&preparation.retention_&&
            preparation.owner_==owner&&preparation.records_==records&&preparation.readers_==readers&&
            preparation.clock_==clock&&preparation.metadata_id_==proof.metadata_id&&preparation.request_==proof.request&&
            preparation.bootstrap_->intent==proof.intent && preparation.bootstrap_->policy==proof.policy &&
            preparation.bootstrap_->boot->facts().boot==proof.boot->facts().boot &&
            preparation.bootstrap_->boot->facts().current_slot==proof.boot->facts().current_slot,
            "health window bootstrap exchange prerequisites");
        const auto deadline=std::min({original.deadline_ms,proof.boot->valid_until_ms(),proof.installed->valid_until_ms()});
        const update::UpdateWindow bounded{*clock,original.issued,deadline,original.suspend_ms,original.stop};
        need(bounded.live(), "health window bootstrap proof expired before exchange");
        auto result = std::shared_ptr<Lease>(new Lease(std::move(owner), {}, std::move(records), {},
            std::move(readers), std::move(clock), bounded, std::move(proof), startup_deadline));
        result->retention_ = preparation.retention_;
        return result;
    }
    class GuardedClock final:public update::UpdateClock {
    public:
        explicit GuardedClock(const Lease* owner):owner_(owner){}
        std::optional<update::ClockPair> now() const noexcept override {
            return owner_->admitted()?owner_->clock_->now():std::nullopt;
        }
    private:
        const Lease* owner_;
    };
    Lease(std::shared_ptr<update::RootConfigPublisher> owner,std::shared_ptr<const update::RootConfigReservation> metadata,
            std::shared_ptr<update::RootJobRecordSession> records,std::shared_ptr<const update::RootJobBrokerLease> broker,
            std::shared_ptr<const root_reader_source::HealthWindowFloor> readers,std::shared_ptr<const update::UpdateClock> clock,
            const update::UpdateWindow& original,std::optional<NativeBootstrap> bootstrap={},
            Clock::time_point bootstrap_deadline=Clock::time_point::max())
        :owner_(std::move(owner)),metadata_(std::move(metadata)),records_(std::move(records)),broker_(std::move(broker)),
         readers_(std::move(readers)),clock_(std::move(clock)),operation_(original),
         deadline_(broker_ ? broker_->deadline() : bootstrap_deadline),
         bootstrap_(std::move(bootstrap)),scope_(records_->request().scope),
         metadata_id_(metadata_?metadata_->id():bootstrap_->metadata_id),
         request_(metadata_?metadata_->request():bootstrap_->request),guarded_clock_(this),
         guarded_operation_{guarded_clock_,original.issued,original.deadline_ms,original.suspend_ms,original.stop} {
        need(request_.target.prepared&&request_.target.job_id&&request_.target.install_operation_id&&
             *request_.target.job_id==scope_.job_id&&*request_.target.install_operation_id==scope_.installation_operation&&
             request_.target.install_generation==scope_.generation&&request_.target.release_sha256==scope_.release_sha256&&
             request_.target.reset_epoch==scope_.reset_epoch&&request_.target.reset_generation==scope_.reset_generation,
             "health window metadata record reset binding");
        plan_=request_.target.prepared->plan_sha256;
    }
    const std::shared_ptr<update::RootConfigPublisher> owner_;
    const std::shared_ptr<const update::RootConfigReservation> metadata_;
    const std::shared_ptr<update::RootJobRecordSession> records_;
    const std::shared_ptr<const update::RootJobBrokerLease> broker_;
    const std::shared_ptr<const root_reader_source::HealthWindowFloor> readers_;
    const std::shared_ptr<const update::UpdateClock> clock_;
    const update::UpdateWindow operation_;
    const Clock::time_point deadline_;
    const std::optional<NativeBootstrap> bootstrap_;
    const update::RootJobRecordScope scope_;
    const std::string metadata_id_;
    const update::RootConfigPublicationRequest request_;
    std::string plan_;
    mutable std::optional<update::RootJobRecordRetentionBinding> retention_;
    mutable bool live_{true}; // One serial Root I/O owner.
    const GuardedClock guarded_clock_;
    const update::UpdateWindow guarded_operation_;
};
} // namespace sbk::edge::rauc_health_window_owner
