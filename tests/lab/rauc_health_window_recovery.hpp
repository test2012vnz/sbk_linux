#pragma once

#include "rauc_config_branch_writer.hpp"
#include "rauc_health_native.hpp"
#include "rauc_health_window.hpp"
#include <sbk_edge/platform/linux/process_support.hpp>

#include <array>
#include <cstdio>
#include <exception>
#include <iostream>

namespace sbk::edge::rauc_health_window_recovery {
namespace writer = rauc_config_branch_writer;
namespace native = platform::linux;
namespace development = update::development;
using namespace boot_effect_lab;

class ForegroundDiagnostic final {
public:
    ForegroundDiagnostic(const update::UpdateWindow& operation,writer::ReleaseBoot role,unsigned& failures,
            rauc_health_window::ForegroundTimings* timings = nullptr) noexcept
        :operation_(operation),role_(role),failures_(failures),timings_(timings) {}
    void checking(const char* phase) noexcept {
        last_passed_=phase_;
        phase_=phase;
        if (timings_) { timings_->mark(phase); }
    }
    void require(bool valid,const char* message,native::ReleaseFilesError code=native::ReleaseFilesError::none) {
        code_=code;
        need(valid,message);
    }
    ~ForegroundDiagnostic() noexcept {
        if(std::uncaught_exceptions()<=exceptions_||failures_>=16U){return;}
        ++failures_;
        const auto sample=operation_.clock.now();
        (void)std::fprintf(stderr,"rolling foreground failed phase=%s code=%u sample_ok=%u remaining_ms=%lld open=%u stop=%u "
            "role=%s last_passed=%s\n",phase_,static_cast<unsigned>(code_),unsigned(sample.has_value()),
            static_cast<long long>(sample?operation_.deadline_ms-sample->monotonic_ms:0),unsigned(sample&&operation_.contains(*sample)),
            unsigned(operation_.stop.stop_requested()),role_==writer::ReleaseBoot::fallback?"fallback":"target",last_passed_);
    }
private:
    const update::UpdateWindow& operation_;
    const writer::ReleaseBoot role_;
    unsigned& failures_;
    rauc_health_window::ForegroundTimings* const timings_;
    const int exceptions_=std::uncaught_exceptions();
    const char* phase_="enter";
    const char* last_passed_="none";
    native::ReleaseFilesError code_=native::ReleaseFilesError::none;
};

class Actor final {
public:
    enum class Mode { inspect, bootstrap, serve_target, serve_fallback };
    struct Running {
        Clock& clock;
        const native::NorBootPolicy& nor;
        update::UpdateWindow startup;
        int directory, lease;
        std::shared_ptr<const native::PinnedConfiguration> policy;
        Json identity;
        std::unique_ptr<rauc_health_lab::NativeSource> source;
        std::shared_ptr<rauc_health_window::Publisher> publication;
        std::optional<update::Digest> fallback_source_plan;
    };
    using Serve = std::function<void(Running)>;
    static int run(std::string_view filename, Mode mode, const Serve& serve={});
};

inline int Actor::run(std::string_view filename, Mode mode, const Serve& serve) {
    need(!::getuid() && !::getgid() && !::geteuid() && !::getegid(), "health window recovery Root identity");
    const auto mount_namespace = rauc_config_slot_mount::enter_for_policy(filename);
    need(mount_namespace != nullptr, "health window recovery requires installed trust v2");
    native::ProcessSignalBridge startup_signals;
    const auto clock = std::make_shared<Clock>();
    const auto start = clock->now();
    need(start.has_value(), "health window recovery clock");
    constexpr auto budget = std::chrono::seconds(30);
    constexpr auto budget_ms = std::chrono::duration_cast<std::chrono::milliseconds>(budget).count();
    const update::UpdateWindow operation{*clock, *start, start->monotonic_ms + budget_ms, 5, startup_signals.cancellation()};
    const storage::FileOperation work{writer::SteadyClock::now() + budget, operation.stop,
        [](const void* raw) noexcept { return static_cast<const update::UpdateWindow*>(raw)->live(); }, &operation};
    const rauc_record_publication::Work journal_work{work.deadline, work.stop, work.admitted, work.admission_context};

    const bool foreground = mode==Mode::serve_target || mode==Mode::serve_fallback;
    need(foreground==static_cast<bool>(serve), "health window foreground actor entry");
    const auto policy = writer::pin_policy(development::root_branch_path(Json(filename)), operation);
    const auto config = foreground ? writer::read_policy(policy->bytes(), "sbk.edge.qemu.health-window-owner",
        {"format", "version", "catalog", "plan_path", "metadata", "records", "installed_trust", "health_window_root", "identity", "mount_namespace"}, {}, 2) :
        writer::read_policy(policy->bytes(), "sbk.edge.qemu.health-window-owner",
        {"format", "version", "catalog", "plan_path", "metadata", "records", "installed_trust", "health_window_root", "mount_namespace"});
    const auto plan = development::read_root_branch_plan(config.at("plan_path"), operation);
    const auto trust = development::load_installed_bootstrap(development::root_branch_path(config.at("installed_trust")), operation);
    need(trust.bootstrap && trust.bootstrap->settings().slots, "health window recovery installed trust v2");
    const auto nor = load_policy("/etc/sbk-boot-source.json");
    auto catalog = development::parse_storage_catalog_settings(config.at("catalog").dump());
    need(catalog && catalog->metadata.schema_version == 3, "health window recovery startup catalog");

    const Fd directory(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    need(directory.get() >= 0, "health window recovery journal");
    const auto lease = owner_lease(directory.get(), true);
    auto job = writer::open_job_storage(config);
    const auto window_root = development::root_branch_path(config.at("health_window_root"));
    need(!job.health_window_root || *job.health_window_root == window_root, "health window recovery mismatched storage root");
    const bool bootstrap = mode == Mode::bootstrap;
    need((!bootstrap&&!foreground) || job.health_window_root == window_root, "health window write requires the installer reservation path");
    const auto request = job.publisher->read_committed_job(job.metadata_id, work);
    need(request && request->target.install_operation_id == request->target.job_id, "health window recovery committed metadata");
    writer::require_plan_binding(plan.plan, request->target);
    const auto retained_checkpoint = writer::open_job_checkpoint(job.checkpoint_root, *job.publisher, operation, work);
    const auto records = job.records->open(writer::fixed_health_request(job, nor, *request), work, update::RootJobRecordSpace::reserved_only);
    need(records.session != nullptr, "health window recovery committed records");
    const auto retained = rauc_journal_slots::Retained::open(*job.records, job.record_id, directory.get(), lease.get(),
        journal_work, 0, 0, retained_checkpoint,job.retained_health_windows);
    const auto activation = rauc_journal_slots::Publisher::open_installed(records.session, directory.get(), lease.get(),
        journal_work, 0, 0, retained);
    const rauc_install_journal::Journal installation(directory.get(), lease.get(), rauc_install_journal::DisarmPolicy::required,
        0, 0, {}, rauc_install_journal::FallbackPolicy::supported, activation);
    const auto installed = installation.snapshot();
    need(installed.latest && installed.latest_activation && installed.latest_activation->intent.version == 2 &&
        !installed.staging && !installed.fallback_pending, "health window recovery activation ledger");
    const auto generation = rauc_generation_source::bind(*installed.latest, *installed.latest_activation);
    const auto activation_source = foreground ?
        activation->pin_activation_source(operation, journal_work, mode==Mode::serve_fallback) : nullptr;
    const auto activation_records = activation_source ? activation_source->records() : activation->logical_records();
    auto store = std::make_unique<rauc_health_window::Store>(window_root, generation.installed, operation);
    const auto selected = store->selected(operation);
    std::shared_ptr<rauc_record_publication::Publisher> view = activation;
    std::shared_ptr<rauc_health_window::Publisher> window_view;
    need(!bootstrap||!selected,"health window bootstrap cannot replace an existing head");
    const bool initialize=bootstrap||(foreground&&!selected);
    if (!initialize) {
        need(selected != nullptr, "health window recovery requires a committed head");
        window_view = rauc_health_window::Publisher::open_read_only(directory.get(), lease.get(), std::move(store),
            generation.installed, activation_records);
        view=window_view;
    }

    // Claim the inactive slot before NativeSource opens paired read-only
    // readers for both raw slot devices. Keep this configured view alive for
    // the full health owner lifetime.
    const auto boot = native::capture_linux_nor_boot(nor, operation);
    need(boot.boot != nullptr, "health window recovery native boot");
    const auto inactive = rauc_config_slot_mount::open(trust.bootstrap->settings(), nor, *boot.boot, operation, mount_namespace.get());
    // NativeSource binds actual NOR, raw slot images, reader ELF and startup.
    const bool fallback_context = (mode==Mode::serve_fallback || mode==Mode::inspect) &&
        boot.boot->facts().current_slot==request->source_slot;
    const auto fallback_plan = fallback_context ?
        std::optional{rauc_health_lab::unhex<update::Digest>(request->target.prepared->plan_sha256)} : std::nullopt;
    auto native_source=std::make_unique<rauc_health_lab::NativeSource>(std::move(*catalog),nor,*clock,directory.get(),
        lease.get(),true,false,view,fallback_plan);
    const auto& source=*native_source;
    need(boot.boot->facts().boot == source.boot(), "health window recovery native boot scope");
    need(!initialize || (!source.recovery_only() && (source.running_install_target() || source.running_proven_fallback())),
        "health window bootstrap requires a fresh proven target or fallback boot");
    const auto readers = (bootstrap||foreground) ? source.readers().pin_health_window() : nullptr;
    const auto role = source.running_install_target() ? writer::ReleaseBoot::target : writer::ReleaseBoot::fallback;
    need((mode!=Mode::serve_target || source.running_install_target())&&
        (mode!=Mode::serve_fallback || source.running_proven_fallback()),"health window foreground boot role");
    need(writer::release_metadata_slots_match(nor, *request, records.session->request().scope, boot.boot->facts(), role),
        "health window recovery metadata slot binding");
    const auto metadata = job.publisher->inspect(work, update::RootMetadataRead::read_only);
    need(metadata.phase == update::RootConfigPublicationPhase::complete && metadata.context && metadata.selection,
        "health window recovery Root metadata");
    const auto archives = writer::authenticate_installed_archives(*trust.bootstrap, metadata.context.get(), boot.boot->facts().current_slot, operation);
    const auto& target = role == writer::ReleaseBoot::target ? archives.current : archives.fallback;
    need(hs(target->document().sha256()) == generation.installed.release_sha256 &&
        hs(target->artifact()->identity().sha256) == generation.installed.bundle_sha256, "health window recovery signed target identity");

    // Complete the strict record capture before taking the short-lived native
    // proofs. The global journal lease pins the activation source, and the
    // bootstrap lease rechecks it before writing and at the durability cuts.
    need(job.publisher->read_committed_job(job.metadata_id, work) == request &&
        activation->logical_records() == activation_records && (initialize || view->logical_records() == selected->records()) &&
        operation.live(), "health window recovery metadata or activation changed");
    const auto check_policy = [&](const update::UpdateWindow& current) {
        need(policy->check(current) == native::ReleaseFilesError::none &&
            plan.input->check(current) == native::ReleaseFilesError::none &&
            trust.bootstrap->check(current) == native::ReleaseFilesError::none, "health window recovery policy inputs changed");
    };
    const auto nor_before = environment();
    const auto capture_signed = [&] {
        need(writer::SteadyClock::now() < work.deadline && operation.live(),
            "health window startup expired before signed measurement");
        const auto pair = archives.verify(operation);
        need(pair.pair != nullptr, "health window recovery installed signed pair");
        std::array<native::BootSlotDevice, 2> devices;
        const std::array slots{&pair.pair->current(), &pair.pair->fallback()};
        for (std::size_t i = 0; i != slots.size(); ++i) {
            const auto reader = slots[i]->config_branch_slot_reader(operation);
            need(reader.device.has_value(), "health window recovery signed slot reader");
            devices[i] = {slots[i]->reference().reference().slot, *reader.device};
        }
        source.check_signed_applications(pair.pair->current(), operation);
        const auto running = source.capture(operation);
        check_policy(operation);
        need(environment() == nor_before && running.boot->check_slot_devices(devices, operation) == native::ReleaseFilesError::none &&
            pair.pair->check(operation) == native::ReleaseFilesError::none && operation.live(), "health window recovery inputs changed");
        return std::tuple{running.boot, pair.pair, std::move(devices)};
    };
    const auto [initial_boot, initial_pair, devices] = capture_signed();
    std::shared_ptr<update::RootConfigPublisher> owner(std::move(job.publisher));
    std::uint64_t storage_revision = selected ? selected->payload().revision : 0;
    if (initialize) {
        using Lease = rauc_health_window_owner::Lease;
        const auto check_protected = [&](const update::UpdateWindow& current) {
            check_policy(current);
            const storage::FileOperation check_work{work.deadline, current.stop,
                [](const void* value) noexcept { return static_cast<const update::UpdateWindow*>(value)->live(); }, &current};
            const auto observed = owner->inspect(check_work, update::RootMetadataRead::read_only);
            need(observed.phase == update::RootConfigPublicationPhase::complete && observed.context && observed.selection &&
                *observed.context == *metadata.context && observed.selection->sha256() == metadata.selection->sha256() &&
                environment() == nor_before && current.live(), "health window bootstrap context/selection/NOR changed");
        };
        const auto check_preparation = [&](const update::UpdateWindow& current) {
            check_protected(current);
            const auto observed = native::capture_linux_nor_boot(nor, current);
            need(observed.boot && observed.boot->facts().boot == initial_boot->facts().boot &&
                observed.boot->facts().current_slot == initial_boot->facts().current_slot &&
                observed.boot->check_slot_devices(devices, current) == native::ReleaseFilesError::none &&
                archives.current->check(current) == native::ReleaseVerifyError::none &&
                archives.fallback->check(current) == native::ReleaseVerifyError::none && current.live(),
                "health window preparation boot/slot or archive changed");
        };
        const auto preparation = Lease::acquire_preparation(owner, records.session, readers, clock, operation, work.deadline,
            {job.metadata_id,*request,generation.installed,initial_boot,initial_pair,policy,devices,check_preparation});
        const auto fresh_authority = [&] {
            const auto [fresh_boot, fresh_pair, fresh_devices] = capture_signed();
            need(fresh_pair->current().reference().sha256() == initial_pair->current().reference().sha256() &&
                fresh_pair->fallback().reference().sha256() == initial_pair->fallback().reference().sha256(),
                "health window bootstrap signed reference changed during preparation");
            for (std::size_t i = 0; i != devices.size(); ++i) {
                need(fresh_devices[i].slot == devices[i].slot && fresh_devices[i].device == devices[i].device,
                    "health window bootstrap fresh slot mapping changed");
            }
            return Lease::acquire_bootstrap(owner, records.session, readers, clock, operation, work.deadline, *preparation,
                {job.metadata_id,*request,generation.installed,fresh_boot,fresh_pair,policy,fresh_devices,check_protected});
        };
        class StartupClock final : public update::UpdateClock {
        public:
            StartupClock(const Clock& clock, writer::SteadyClock::time_point end) : clock_(clock), end_(end) {}
            std::optional<update::ClockPair> now() const noexcept override {
                return writer::SteadyClock::now() < end_ ? clock_.now() : std::nullopt;
            }
        private:
            const Clock& clock_;
            writer::SteadyClock::time_point end_;
        } startup_clock(*clock, work.deadline);
        const update::UpdateWindow startup{startup_clock, operation.issued, operation.deadline_ms, operation.suspend_ms, operation.stop};
        rauc_health_window::Publisher::commit_initial(preparation, directory.get(), lease.get(), *store,
            generation.installed, *activation, startup, fresh_authority);
        storage_revision = store->head()->revision;
        if (foreground) {
            window_view = rauc_health_window::Publisher::open_read_only(directory.get(), lease.get(), std::move(store),
                generation.installed, activation_records);
            native_source->adopt_initialized_window(directory.get(), lease.get(), window_view);
        }
    }
    if(foreground){
        const auto failure_count = std::make_shared<unsigned>(0);
        const auto pinned_inputs = [session=records.session,policy,plan_input=plan.input,trust_input=trust.bootstrap]
                (const update::UpdateWindow& write,ForegroundDiagnostic& diagnostic) {
            constexpr auto changed = "health window foreground protected inputs changed";
            diagnostic.checking("protected_window");
            diagnostic.require(write.live(),changed);
            diagnostic.checking("protected_session");
            diagnostic.require(session->valid(),changed);
            const auto check = [&](const auto& pin, const char* phase) {
                diagnostic.checking(phase);
                const auto error = pin->check(write);
                diagnostic.require(error==native::ReleaseFilesError::none,changed,error);
            };
            check(policy,"protected_policy");
            check(plan_input,"protected_plan");
            check(trust_input,"protected_trust");
        };
        // Inactive staging keeps the protected pins and deadline. Full source
        // authorization applies before staging and immediately before exchange.
        window_view->bind_foreground([pinned_inputs,role,failure_count](const update::UpdateWindow& write){
            ForegroundDiagnostic diagnostic(write,role,*failure_count);
            pinned_inputs(write,diagnostic);
        }, [owner,pinned_inputs,role,failure_count,readers,metadata_id=job.metadata_id,
                request,activation,activation_source,nor,boot_id=source.boot(),slot=source.slot(),devices]
                (const update::UpdateWindow& write,rauc_health_window::ForegroundTimings* timings,
                 rauc_health_window::Publisher::ForegroundUse use){
            ForegroundDiagnostic diagnostic(write,role,*failure_count,timings);
            pinned_inputs(write,diagnostic);
            const storage::FileOperation bounded{writer::SteadyClock::now()+std::chrono::seconds(1),write.stop,
                [](const void* raw) noexcept{return static_cast<const update::UpdateWindow*>(raw)->live();},&write};
            diagnostic.checking("readers");
            readers->check();
            constexpr auto changed = "health window foreground activation or reset changed";
            diagnostic.checking("metadata");
            diagnostic.require(owner->read_committed_job(metadata_id,bounded)==request,changed);
            diagnostic.checking("activation");
            if (use == rauc_health_window::Publisher::ForegroundUse::settlement) {
                diagnostic.require(activation->logical_records() == activation_source->records(), changed);
            } else {
                activation->check_activation_source(*activation_source, write,
                    {bounded.deadline, bounded.stop, bounded.admitted, bounded.admission_context}, timings);
            }
            diagnostic.checking("boot_capture");
            const auto boot_now=native::capture_linux_nor_boot(nor,write);
            constexpr auto boot_changed = "health window foreground boot or slot device changed";
            diagnostic.require(boot_now.boot!=nullptr,boot_changed,boot_now.error);
            diagnostic.checking("boot_identity");
            diagnostic.require(boot_now.boot->facts().boot==boot_id&&boot_now.boot->facts().current_bootname==slot,boot_changed);
            diagnostic.checking("slot_device");
            const auto device_error=boot_now.boot->check_slot_devices(devices,write);
            diagnostic.require(device_error==native::ReleaseFilesError::none,boot_changed,device_error);
            diagnostic.checking("slot_window");
            diagnostic.require(write.live(),boot_changed);
        }, role == writer::ReleaseBoot::fallback ? "fallback" : "target");
        need(startup_signals.finish() && !operation.stop.stop_requested(), "health window startup cancelled before foreground handoff");
        serve({*clock,nor,operation,directory.get(),lease.get(),policy,config.at("identity"),
            std::move(native_source),std::move(window_view),fallback_plan});
        return 0;
    }
    need(startup_signals.finish() && !operation.stop.stop_requested(), "health window startup cancelled before reporting");
    std::cout << Json{{"event", bootstrap ? "uboot_health_window_bootstrapped" : "uboot_health_window_inspected"},
        {"version", 1}, {"generation", generation.installed.generation}, {"boot", hs(source.boot())},
        {"slot", source.slot()}, {"storage_revision", storage_revision},
        {"health_revision", selected && selected->state().latest_good ? selected->state().latest_good->value.revision : 0},
        {"pending", bootstrap || selected->inventory().install->pending}, {"recovery_only", source.recovery_only()},
        {"effect_dispatches", 0}, {"production_admission", false}}.dump() << '\n';
    return 0;
}
}  // namespace sbk::edge::rauc_health_window_recovery
