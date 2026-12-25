#pragma once

#include "rauc_install_journal.hpp"
#include <sbk_edge/update/config_branch_activation.hpp>

namespace sbk::edge::rauc_config_activation {
namespace native = platform::linux;
namespace journal = rauc_install_journal;
namespace install = rauc_install_record;
namespace mc = ipc::manager_config;
using boot_effect_lab::hs;
using boot_effect_lab::need;

inline std::string logical_slot(const native::NorBootPolicy& policy, std::string_view bootname) {
    const auto slot = std::ranges::find(policy.slots, bootname, &native::BootRootSlot::bootname);
    need(slot != policy.slots.end(), "config activation logical slot binding");
    return slot->id;
}

struct Inputs {
    update::RootConfigPublisher& publisher;
    update::PreparedBranchClient& prepared;
    update::SourceMaintenanceClient& source;
    const storage::ConfigBranchForkPlan& plan;
    std::string hold_actor, hold_trace;
    std::uint64_t registry_revision{};
    native::ReleaseFilesPolicy current_files, target_files;
    std::shared_ptr<const native::SignatureVerifiedRelease> current_release, target_release;
};

class Lease final : public update::ConfigBranchActivationLease {
public:
    struct Issued {
        update::ConfigBranchActivationBinding binding;
        std::shared_ptr<const Lease> lease;
    };

    static Issued issue(const Inputs& inputs, const journal::Journal& owner, const native::NorBootPolicy& policy,
                        const update::ConfigBranchActivationRecords& resources, std::string_view expected_operation,
                        const update::UpdateWindow& window,const journal::Journal::DispatchReservation* dispatch=nullptr) {
        using update::BranchActivationError;
        const auto& [session, source_bootname, target_bootname, broker] = resources;
        need(session && broker && broker->check_connection() && inputs.current_release && inputs.target_release &&
             inputs.registry_revision && install::record::hex(inputs.hold_actor, 32) &&
             install::record::hex(inputs.hold_trace, 32), "native activation prerequisites");
        storage::FileOperation read;
        read.deadline = broker->deadline();
        read.stop = window.stop;
        const auto meta = inputs.publisher.inspect(read, update::RootMetadataRead::read_only);
        need(meta.context && meta.selection && meta.reservation, "native activation reservation metadata");
        const auto& expected = meta.reservation->request();
        const auto& job = session->request().scope;
        const auto plan = storage::encode_config_branch_plan(inputs.plan);
        need(plan && expected.target.prepared && expected.target.prepared->operation_id == inputs.plan.operation_id &&
             expected.target.prepared->plan_sha256 == install::record::sha(*plan) &&
             broker->owns(*meta.reservation, *session, expected.target.prepared->plan_sha256) &&
             expected.source_slot == logical_slot(policy, source_bootname) && expected.target.slot == logical_slot(policy, target_bootname) &&
             source_bootname == job.source_slot && target_bootname == job.target_slot &&
             expected.target.job_id == job.job_id && expected.target.install_operation_id == job.installation_operation &&
             expected.target.install_generation == job.generation && expected.target.release_sha256 == job.release_sha256 &&
             expected.target.reset_epoch == job.reset_epoch && expected.target.reset_generation == job.reset_generation &&
             expected.target.branch_id == inputs.plan.target_branch_id && job.job_id == inputs.plan.job_id &&
             job.release_sha256 == inputs.plan.target_release_sha256 &&
             storage::config_branch_target_version(inputs.plan, inputs.plan.expected_source.binding_id) == expected.target.initial_version,
             "native activation exact plan/reservations");

        const auto state = owner.snapshot();
        need(state.latest && state.latest->receipt && state.latest_activation && !state.latest_activation->receipt &&
             (!state.staging||dispatch),
             "native activation committed journal");
        if(dispatch){owner.check_pending_activation_dispatch(*dispatch,state);}
        const auto& [install_bytes, installed, receipt] = *state.latest;
        const auto& active = *state.latest_activation;
        const auto receipt_bytes = install::encode_receipt(*receipt);
        need(active.intent.version == 2 && active.intent.operation == expected_operation &&
             rauc_activation_record::bound(active.intent, install_bytes, receipt_bytes) && !receipt->recovered &&
             receipt->outcome == install::Readback::installed && installed.generation == job.generation &&
             installed.job == job.job_id && job.installation_operation == job.job_id && installed.release_sha256 == job.release_sha256 &&
             install::slot_name(installed.source) == source_bootname && install::slot_name(installed.target) == target_bootname &&
             hs(inputs.target_release->artifact()->identity().sha256) == installed.bundle_sha256 &&
             hs(inputs.target_release->document().sha256()) == expected.target.release_sha256,
             "native activation install receipt and candidate binding");

        const auto& selections = meta.selection->selections().slots;
        const auto source = std::ranges::find(selections, expected.source_slot, &storage::ConfigBranchSlotSelection::slot);
        need(source != selections.end() && source->branch_id == inputs.plan.source_branch_id && source->reset_epoch == job.reset_epoch &&
             source->reset_generation == job.reset_generation && source->release_sha256 == hs(inputs.current_release->document().sha256()),
             "native activation source release and reset lineage");

        const auto pair = native::verify_installed_pair(inputs.current_files, inputs.current_release, inputs.target_files, inputs.target_release, window);
        need(pair.pair && pair.pair->current().reference().reference().slot == expected.source_slot &&
             pair.pair->fallback().reference().reference().slot == expected.target.slot, "native activation signed slot pair");
        std::vector<native::BootSlotDevice> measured_slots;
        for(const auto* slot:{&pair.pair->current(),&pair.pair->fallback()}){
            const auto reader=slot->config_branch_slot_reader(window);
            need(reader.device.has_value(),"native activation signed slot reader");
            measured_slots.push_back({slot->reference().reference().slot,*reader.device});
        }
        const auto boot = native::capture_linux_nor_boot(policy, window);
        need(boot.boot && boot.boot->facts().attempts.size() == 2 && boot.boot->facts().current_slot == expected.source_slot &&
             boot.boot->facts().current_bootname == source_bootname, "native activation boot scope");
        const auto& boot_id = boot.boot->facts().boot;
        const auto boot_hex = hs(boot_id);
        auto expected_boot = installed.boot;
        std::erase(expected_boot, '-');
        const auto target_attempt = std::ranges::find(boot.boot->facts().attempts, target_bootname, &native::BootAttempt::bootname);
        need(expected_boot == boot_hex && target_attempt != boot.boot->facts().attempts.end() && target_attempt->remaining == 0,
             "native activation current boot and disabled target");
        update::ConfigBranchActivationBinding binding{boot_hex, expected.source_slot, expected.target.slot, active.intent.operation,
            installed.job, installed.release_sha256, installed.generation, install::record::sha(install_bytes),
            install::record::sha(receipt_bytes), install::record::sha(active.bytes), job.installation_operation};
        auto lease = std::shared_ptr<const Lease>(new Lease(owner, inputs, binding, meta.reservation, session, broker,
            pair.pair, boot.boot, std::move(measured_slots), window,dispatch));
        need(lease->recheck(window) == BranchActivationError::none, "native activation initial recheck");
        return {std::move(binding), std::move(lease)};
    }

    bool valid() const noexcept override {
        return live_ && reservation_->valid() && session_->valid() && broker_->valid() && window_.live() &&
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() < expiry_;
    }
    std::int64_t valid_until_ms() const noexcept override { return expiry_; }
    bool permits(const update::ConfigBranchActivationBinding& binding, const storage::ConfigBranchForkPlan& plan,
                 const update::PreparedBranchObservation&, const update::SourceMaintenanceObservation& source) const noexcept override {
        const auto& reply = source.reply();
        const auto& hold = reply.maintenance;
        return valid() && binding_ == binding && plan_ == plan && hold && source.boot() == boot_->facts().boot &&
            reply.registry_revision == registry_revision_ && hold->source == mc::BranchChangeSource::service &&
            hold->source_verified && !hold->release && hold->actor == actor_ && hold->trace == trace_ &&
            hold->reset_epoch == reset_epoch_ && hold->reset_generation == session_->request().scope.reset_generation;
    }
    update::BranchActivationError recheck(const update::UpdateWindow& window) const noexcept override {
        using Error = update::BranchActivationError;
        try {
            if (!valid() || !window.live()) { return Error::expired; }
            need(broker_->check_connection(), "native activation peer gone");
            const auto actual = owner_.snapshot();
            need(actual.latest && actual.latest->receipt && actual.latest_activation && !actual.latest_activation->receipt && (!actual.staging||dispatch_) &&
                 install::record::sha(actual.latest->bytes) == binding_.install_intent_sha256 &&
                 install::record::sha(install::encode_receipt(*actual.latest->receipt)) == binding_.install_receipt_sha256 &&
                 install::record::sha(actual.latest_activation->bytes) == binding_.activation_intent_sha256,
                 "native activation journal changed");
            if(dispatch_){owner_.check_pending_activation_dispatch(*dispatch_,actual);}
            const auto files=slots_->check(window);
            if(files==native::ReleaseFilesError::window_closed){return Error::expired;}
            need(files==native::ReleaseFilesError::none,"native activation pinned files changed");
            const auto devices=boot_->check_slot_devices(measured_slots_,window);
            if(devices==native::ReleaseFilesError::window_closed){return Error::expired;}
            need(devices==native::ReleaseFilesError::none,"native activation measured slot reader changed");
            return valid() && window.live() ? Error::none : Error::expired;
        } catch (...) {
            live_ = false;
            return Error::denied;
        }
    }

private:
    static ipc::Uuid wire_id(std::string_view hex) {
        need(install::record::hex(hex, 32), "native activation fixed ID");
        ipc::Uuid result{};
        const auto digit = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i] = static_cast<std::uint8_t>((digit(hex[2*i]) << 4) | digit(hex[2*i+1]));
        }
        return result;
    }

    Lease(const journal::Journal& owner, const Inputs& inputs, update::ConfigBranchActivationBinding binding,
          std::shared_ptr<const update::RootConfigReservation> reservation, std::shared_ptr<update::RootJobRecordSession> session,
          std::shared_ptr<const update::RootJobBrokerLease> broker, std::shared_ptr<const native::VerifiedInstalledPair> slots,
          std::shared_ptr<const native::ObservedLinuxBoot> boot,
          std::vector<native::BootSlotDevice> measured_slots,update::UpdateWindow window,const journal::Journal::DispatchReservation* dispatch)
        : owner_(owner), binding_(std::move(binding)), plan_(inputs.plan), actor_(wire_id(inputs.hold_actor)),
          trace_(wire_id(inputs.hold_trace)), reset_epoch_(wire_id(session->request().scope.reset_epoch)), registry_revision_(inputs.registry_revision),
          reservation_(std::move(reservation)), session_(std::move(session)), broker_(std::move(broker)), slots_(std::move(slots)),
          boot_(std::move(boot)), measured_slots_(std::move(measured_slots)),window_(window),
          expiry_(std::min({slots_->valid_until_ms(), boot_->valid_until_ms(), window.deadline_ms})),dispatch_(dispatch) {}

    const journal::Journal& owner_;
    const update::ConfigBranchActivationBinding binding_;
    const storage::ConfigBranchForkPlan plan_;
    const ipc::Uuid actor_, trace_, reset_epoch_;
    const std::uint64_t registry_revision_;
    const std::shared_ptr<const update::RootConfigReservation> reservation_;
    const std::shared_ptr<update::RootJobRecordSession> session_;
    const std::shared_ptr<const update::RootJobBrokerLease> broker_;
    const std::shared_ptr<const native::VerifiedInstalledPair> slots_;
    const std::shared_ptr<const native::ObservedLinuxBoot> boot_;
    const std::vector<native::BootSlotDevice> measured_slots_;
    const update::UpdateWindow window_;
    const std::int64_t expiry_;
    const journal::Journal::DispatchReservation* const dispatch_; // Borrowed under the same serial Root owner.
    mutable bool live_{true}; // Serial Root coordinator.
};
} // namespace sbk::edge::rauc_config_activation
