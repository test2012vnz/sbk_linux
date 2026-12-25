#include "rauc_health_native.hpp"
#include "rauc_health_retention.hpp"
#include "rauc_health_no_effect.hpp"
#include "rauc_journal_readers.hpp"
#include "rauc_reader_inventory.hpp"
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
#include "rauc_config_branch_writer.hpp"
#endif
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
#include "rauc_health_window_recovery.hpp"
#endif
#include <sbk_edge/platform/linux/process_support.hpp>
#include <array>
#include <charconv>
#include <chrono>
#include <exception>
#include <grp.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <vector>

namespace {
using namespace sbk::edge::rauc_health_lab;
namespace record = sbk::edge::boot_effect_record;
using namespace sbk::edge::update;
namespace scope = sbk::edge::rauc_confirmation_lab;
void emit(const Json& value) { const auto line = value.dump(); need(line.size() <= 16384, "owner output frame"); std::cout << line << '\n' << std::flush; }
// Diagnostic only: no output/allocation in mark(), no clock sample is used to
// authorize an effect, and unwinding must preserve the original failure.
class ConfirmationTrace {
public:
    explicit ConfirmationTrace(const channel::ConfirmationRequest& request) noexcept : request_(request) { mark("enter"); }
    void mark(const char* stage) noexcept {
        if (count_ == stamps_.size()) { truncated_ = true; return; }
        stamps_[count_++] = {stage, std::chrono::steady_clock::now()};
    }
    void grant_mark(const char* stage) noexcept {
        if (grant_count_ < grant_stamps_.size()) { grant_stamps_[grant_count_++] = {stage, std::chrono::steady_clock::now()}; }
    }
    ~ConfirmationTrace() noexcept {
        mark("leave");
        const auto finished = std::chrono::steady_clock::now();
        try {
            auto stages = Json::array();
            for (std::size_t i = 0; i < count_; ++i) {
                stages.push_back({{"stage", stamps_[i].stage}, {"elapsed_us", std::chrono::duration_cast<std::chrono::microseconds>(
                    stamps_[i].at - stamps_[0].at).count()}});
            }
            emit(Json{{"event", "uboot_confirmation_timing"}, {"version", 1}, {"operation", hs(request_.operation)},
                {"issued_ms", request_.issued.monotonic_ms}, {"deadline_ms", request_.deadline_ms},
                {"entered_monotonic_ms", std::chrono::duration_cast<std::chrono::milliseconds>(stamps_[0].at.time_since_epoch()).count()},
                {"total_elapsed_us", std::chrono::duration_cast<std::chrono::microseconds>(finished - stamps_[0].at).count()},
                {"unwinding", std::uncaught_exceptions() > 0}, {"truncated", truncated_}, {"stages", std::move(stages)},
                {"native_authority", false}});
            for (std::size_t i = 0; i < grant_count_; ++i) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(grant_stamps_[i].at - stamps_[0].at);
                (void)std::fprintf(stderr, "rolling prepared grant phase=%s elapsed_us=%lld\n",
                    grant_stamps_[i].stage, static_cast<long long>(elapsed.count()));
            }
        } catch (...) { /* Diagnostic failure cannot alter confirmation/recovery. */ }
    }
private:
    struct Stamp { const char* stage{}; std::chrono::steady_clock::time_point at{}; };
    const channel::ConfirmationRequest& request_;
    std::array<Stamp, 16> stamps_{};
    std::array<Stamp, 12> grant_stamps_{};
    std::size_t count_{};
    std::size_t grant_count_{};
    bool truncated_{};
};
void directory(const std::string& path, mode_t mode, unsigned uid = 0, unsigned gid = 0) {
    if (!::mkdir(path.c_str(), mode)) { need(!::chown(path.c_str(), uid, gid) && !::chmod(path.c_str(), mode), "owner directory protection"); }
    else { need(errno == EEXIST, "owner directory create"); }
    Fd fd(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)); struct stat s{};
    need(fd.get() >= 0 && !::fstat(fd.get(), &s) && s.st_uid == uid && s.st_gid == gid && (s.st_mode & 0777) == mode, "owner directory authority");
}
std::string runtime(const std::string& boot) { need(record::hex(boot, 32), "boot directory identity"); return "/run/sbk-root-confirmation/" + boot; }
int updater_role(int argc, char** argv) {
    need((argc >= 5 && argc <= 7) && ::geteuid() == 0 && record::hex(argv[2], 32), "updater role arguments");
    const bool generation_budget = argc >= 6;
    need(!generation_budget || std::string_view(argv[5]) == "--operation-budget-ms=1000", "fixed generation request budget");
    constexpr std::string_view fallback_option="--fallback-source-plan=";
    if(argc==7){
        const std::string_view argument(argv[6]);
        need(argument.starts_with(fallback_option)&&channel::decode_health_plan_digest(argument.substr(fallback_option.size())),
            "updater fallback source plan");
    }
    unsigned parent{}; const std::string_view input(argv[3]); const auto parsed = std::from_chars(input.data(), input.data() + input.size(), parent);
    need(parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size() && parent > 1 && parent <= INT32_MAX && ::getppid() == static_cast<pid_t>(parent), "updater role parent");
    pollfd live{9, POLLIN, 0}; need(::poll(&live, 1, 0) == 0, "updater parent pidfd");
    std::array<char, 64> parent_link{}; need(::readlink("/proc/self/fd/9", parent_link.data(), parent_link.size()) == 18 &&
        std::string_view(parent_link.data(), 18) == "anon_inode:[pidfd]", "updater parent descriptor");
    const auto root = runtime(argv[2]); const auto bytes = read_file((root + "/identity.json").c_str(), 1024);
    Fd identity_fd(::open((root + "/identity.json").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)); struct stat stamp{};
    need(identity_fd.get() >= 0 && !::fstat(identity_fd.get(), &stamp) && S_ISREG(stamp.st_mode) && stamp.st_uid == 0 && stamp.st_nlink == 1 && !(stamp.st_mode & 0022), "updater role identity authority");
    const auto identity = Json::parse(bytes); record::exact(identity, {"uid", "gid"});
    const auto uid = static_cast<unsigned>(record::integer(identity.at("uid"), INT32_MAX)), gid = static_cast<unsigned>(record::integer(identity.at("gid"), INT32_MAX));
    need(uid > 0 && gid > 0 && ::setsid() == ::getpid() && !::setgroups(0, nullptr) && !::setresgid(gid, gid, gid) && !::setresuid(uid, uid, uid), "drop updater privileges");
    need(!::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) && ::getppid() == static_cast<pid_t>(parent) && ::poll(&live, 1, 0) == 0 &&
        !::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) && !::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0), "updater parent/NNP");
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0}; std::array<__user_cap_data_struct, 2> caps{};
    need(!::syscall(SYS_capset, &header, caps.data()) && !::clearenv() && !::setenv("PATH", "/bin", 1) && !::setenv("LD_LIBRARY_PATH", "/lib", 1), "updater capabilities/environment");
    ::close(9); const auto journal = root + "/journal"; const std::string_view mode(argv[4]);
    if (mode == "enroll" || mode == "resume") {
        const char* executable="/bin/sbk-edge-update-lab";
        std::vector<const char*> args{executable,"--development-boot-confirmation","3",journal.c_str()};
        if(mode=="enroll"){args.push_back("--enroll");}
        if(generation_budget){args.insert(args.end(),{argv[5],"--require-full-confirm-window"});}
        if(argc==7){args.push_back(argv[6]);}
        args.push_back(nullptr);
        ::execv(executable,const_cast<char* const*>(args.data()));
    }
    throw std::runtime_error("updater exec");
}
enum class BootScope { either, target, fallback };
class Owner {
public:
    Owner(const char* config, bool fixed_health, BootScope scope)
        : policy_(load_policy("/etc/sbk-boot-source.json")), journal_(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)),
          lease_(journal_.get() >= 0 ? owner_lease(journal_.get(), fixed_health) : Fd{}) {
        need(journal_.get() >= 0, "owner persistent journal");
        const std::filesystem::path path(config); need(path.is_absolute() && path.lexically_normal() == path, "owner configuration path");
        auto pinned = native::read_pinned_configuration({path.parent_path(), path.filename().string(), 0}, window(clock_));
        need(pinned.configuration != nullptr, "owner protected configuration"); config_ = std::move(pinned.configuration);
        const auto settings = owner_settings(config_->bytes(), fixed_health);
        const auto version = record::integer(settings.at("version"), 6);
        if (fixed_health) {
            need(version == 6, "Profile3 health policy");
        } else if (version == 2 || version == 3) {
            record::exact(settings, {"format", "version", "catalog", "identity", "fault"});
            fault_ = settings.at("fault").get<std::string>();
            if (version == 2) {
                need(read_file("/etc/sbk-health-recovery",64) == "native-health-recovery-v1\n" && (fault_ == "after_readback" || fault_ == "lost_reply"), "explicit recovery LAB");
            } else { need(read_file("/etc/sbk-health-no-effect",64) == "native-health-no-effect-v1\n" && fault_ == "before_commit", "explicit no-effect LAB"); }
        } else { record::exact(settings, {"format", "version", "catalog", "identity"}); }
        need(settings.at("format") == "sbk.edge.qemu.health-owner" && version >= 1, "owner configuration format");
        identity_ = settings.at("identity");
        auto catalog = channel::parse_storage_catalog_settings(settings.at("catalog").dump()); need(catalog && catalog->metadata.schema_version == 3, "native catalog startup paths");
        std::shared_ptr<sbk::edge::rauc_record_publication::Publisher> publication;
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
        if (fixed_health) { publication = reopen_profile3(settings.at("cow_job")); }
#endif
        source_ = std::make_unique<NativeSource>(std::move(*catalog), policy_, clock_, journal_.get(), lease_.get(), version >= 4,
            version == 5, std::move(publication));
        start(fixed_health,scope);
    }
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
    Owner(sbk::edge::rauc_health_window_recovery::Actor::Running running,BootScope scope)
        :clock_(running.clock),policy_(running.nor),journal_(::fcntl(running.directory,F_DUPFD_CLOEXEC,3)),
         lease_(::fcntl(running.lease,F_DUPFD_CLOEXEC,3)),config_(std::move(running.policy)),
         rolling_(std::move(running.publication)),rolling_startup_(running.startup),
         source_(std::move(running.source)),identity_(std::move(running.identity)),fallback_source_plan_(running.fallback_source_plan) {
        need(journal_.get()>=0&&lease_.get()>=0&&rolling_&&source_,"health window foreground ownership");
        start(true,scope);
    }
#endif
private:
    template<class Body> decltype(auto) with_startup_write(Body&& body) {
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        auto storage_scope=rolling_?rolling_->scope_write(rolling_startup_window()):nullptr;
#endif
        return std::forward<Body>(body)();
    }
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
    UpdateWindow rolling_startup_window() const {
        auto startup=*rolling_startup_;
        startup.stop=signals_.cancellation();
        return startup;
    }
#endif
    void start(bool fixed_health,BootScope scope) {
        record::exact(identity_, {"uid", "gid"});
        need(record::integer(identity_.at("uid"), INT32_MAX) > 0 && record::integer(identity_.at("gid"), INT32_MAX) > 0, "owner unprivileged identity");
        need(scope!=BootScope::target || source_->running_install_target(), "Profile3 release health requires the running install target");
        need(scope!=BootScope::fallback || source_->running_proven_fallback(), "Profile3 fallback health requires a proven source boot");
        boot_ = hs(source_->boot()); const auto native = source_->capture(window(clock_)); context_ = native.supervisor->startup().context;
        if (!source_->recovery_only()) { native_digest_ = source_->digest(context_); }
        need(fault_ != "before_commit" || source_->slot() == "B", "B-only no-effect scenario");
        emit(source_->paired());
        const auto reader_inventory=readers_gate();
        emit(Json{{"event","uboot_root_reader_gate"},{"version",1},{"boot",boot_},{"slot",source_->slot()},{"decision","compatible"},
            {"readers",source_->readers().evidence()},{"inventory_sha256",reader_inventory.sha256},{"entries",reader_inventory.entries},
            {"before_journal_mutation",true},{"production_admission",false}});
        for (const auto& event:with_startup_write([&]{return source_->recover_generation(journal_.get(),lease_.get(),scope==BootScope::fallback);})) { emit(event); }
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        if(rolling_){
            const auto operation=rolling_startup_window();
            auto storage_scope=rolling_->scope_write(operation);
            (void)rolling_->compact_completed(operation);
        }
#endif
        (void)readers_gate();
        for (const auto& event:with_startup_write([&]{return source_->finalize_generation(journal_.get(),lease_.get(),scope==BootScope::fallback);})) { emit(event); }
        native_digest_=source_->digest(context_);
        if (source_->generation_mode()) {
            emit(Json{{"event", "uboot_generation_health_source"}, {"boot", boot_}, {"slot", source_->slot()},
                      {"binding", source_->generation_binding()}, {"native_admission_sha256", hs(native_digest_)},
                      {"preallocation_sha256",source_->health_capacity_sha256()},
                      {"production_admission", false}});
        }
        (void)readers_gate();
        if (!fixed_health) { recover_named_staging(); }
        const auto vars = variables(environment()); const auto canonical_boot = read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36);
        const bool marker = vars.contains("SBK_HEALTH_OP"); need(marker == vars.contains("SBK_HEALTH_BOOT"), "complete health marker");
        sbk::edge::rauc_health_retention::Result retained;
        if (source_->generation_mode()) {
            const auto checked = readers_gate();
            static_assert(sbk::edge::rauc_install_journal::native_health_ready_entries < sbk::edge::rauc_health_retention::ready_limit);
            auto* publication = source_->journal_publication();
            const bool resumed_admission = publication && record_exists(journal_.get(), "health-admission-" + boot_ + ".json", publication);
            need(checked.entries <= sbk::edge::rauc_install_journal::native_journal_entries && (checked.entries <= sbk::edge::rauc_install_journal::native_health_ready_entries ||
                 resumed_admission || (marker && vars.at("SBK_HEALTH_BOOT") == canonical_boot)), "generation health journal capacity");
            for (const auto* name : {"health-gc.json", "health-gc.next.json"}) {
                struct stat entry{};
                need(::fstatat(journal_.get(), name, &entry, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT,
                     "generation health cannot overtake pending GC");
            }
            retained.before = retained.after = checked.entries;
        } else {
            retained = sbk::edge::rauc_health_retention::Journal(journal_.get(),lease_.get(),0,0,[this](std::string_view point,std::size_t) {
                if (point == "manifest_synced") { const auto bytes = read_record_bytes(journal_.get(), "health-gc.json");
                    emit(Json{{"event","uboot_health_gc_manifest"},{"boot",boot_},{"sha256",record::sha(bytes)},{"transaction",Json::parse(bytes)}}); }
            }).collect(
                {canonical_boot,marker ? vars.at("SBK_HEALTH_BOOT") : "",marker ? vars.at("SBK_HEALTH_OP") : ""});
        }
        emit(Json{{"event","uboot_health_retention"},{"boot",boot_},{"before",retained.before},{"after",retained.after},
            {"removed",retained.removed},{"transactions",retained.transactions},{"recovered",retained.recovered},{"staging_removed",retained.staging_removed}});
        recover_pending();
        struct stat base{};
        if (!::lstat("/run/rauc-gate", &base)) { need(S_ISDIR(base.st_mode) && base.st_uid == 0 && !(base.st_mode & 0022) && !::chmod("/run/rauc-gate", 0711), "RAUC gate base"); }
        else { need(errno == ENOENT, "RAUC gate lookup"); directory("/run/rauc-gate", 0711); }
        rauc_ = std::make_unique<sbk::edge::rauc_effect_lab::Instance>(journal_.get(), lease_.get(), clock_, policy_,
            read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36), source_->slot() == "A" ? sbk::edge::rauc_effect_lab::Effect::healthy_a : sbk::edge::rauc_effect_lab::Effect::healthy_b);
        rauc_->start(); // Never paid from the original main RPC window.
        with_startup_write([&]{admission();});
        adapter_ = std::make_unique<channel::ServiceHealthAdapter>(admitted_.binding, admitted_.policy, fallback_source_plan_);
        gate_ = std::make_unique<TrialHealthGate>(admitted_.binding, admitted_.policy, admitted_.begin);
        launch();
    }
public:
    ~Owner() { try { stop(); } catch (...) {} }
    void run() {
        emit(Json{{"event", "uboot_health_owner_started"}, {"boot", boot_}, {"slot", source_->slot()}, {"updater_pid", updater_.pid}, {"native_admission_sha256", hs(native_digest_)}, {"job", hs(admitted_.binding.job)}});
        if (resumed_receipt_) {
            const auto& receipt = *resumed_receipt_;
            emit(Json{{"event","uboot_health_resume"},{"boot",boot_},{"slot",source_->slot()},{"updater_pid",updater_.pid},
                {"origin_updater_pid",receipt.at("context").at("requester").at("pid")},{"job",hs(admitted_.binding.job)},
                {"operation",hs(confirmed_)},{"journal_version",receipt.at("version")},{"readback_sha256",receipt.at("after")},
                {"reconciled",receipt.at("reconciled")},{"physical_dispatches_this_process",0},{"production_admission",false}});
        }
        if (not_applied_ != Identity{}) {
            const auto prefix = "healthy-" + hs(not_applied_) + '-';
            const auto* publication = source_->journal_publication();
            const auto intent = load_record(journal_.get(),prefix+"intent.json",record::Kind::intent,publication);
            const auto outcome = load_record(journal_.get(),prefix+"outcome.json",record::Kind::no_effect,publication);
            emit(Json{{"event","uboot_health_no_effect_resume"},{"boot",boot_},{"slot",source_->slot()},{"updater_pid",updater_.pid},
                {"origin_updater_pid",intent.at("context").at("requester").at("pid")},{"job",hs(admitted_.binding.job)},
                {"operation",hs(not_applied_)},{"journal_version",intent.at("version")},{"outcome_version",outcome.at("version")},{"response_version",2},
                {"intent_sha256",outcome.at("intent_sha256")},{"observed_sha256",outcome.at("observed_sha256")},
                {"physical_dispatches_this_process",0},{"no_regrant",true},{"production_admission",false}});
        }
        auto next = std::chrono::steady_clock::now(); bool quit{}; std::string command;
        while (!quit && !signals_.cancellation().stop_requested()) {
            signals_.wait_until(std::chrono::steady_clock::now());
            if (std::chrono::steady_clock::now() >= next) { refresh(window(clock_)); next = std::chrono::steady_clock::now() + 100ms; }
            pump_health(); drain_main();
            int status{}; const auto reaped = ::waitpid(updater_.pid, &status, WNOHANG);
            if (reaped == updater_.pid) { updater_.pid = -1; need(WIFEXITED(status) && WEXITSTATUS(status) == 0, "main updater exited unexpectedly"); break; }
            need(reaped == 0 || (reaped < 0 && errno == EINTR), "main updater wait");
            pollfd fds[]{{channel_.get(), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
            const auto ready = ::poll(fds, 2, 10); need(ready >= 0 || errno == EINTR, "owner poll");
            if (fds[0].revents & POLLIN) { serve(); }
            else if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) { quit = true; }
            if (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) { quit = true; }
            if (fds[1].revents & POLLIN) {
                std::array<char, 32> bytes{}; const auto count = ::read(STDIN_FILENO, bytes.data(), bytes.size());
                if (count <= 0) { quit = true; }
                else { command.append(bytes.data(), static_cast<std::size_t>(count)); need(command.size() <= 16, "owner command bound"); if (command == "quit\n") { quit = true; } }
            }
        }
        stop(); need(signals_.finish(), "owner signals cleanup");
    }
private:
    static Json owner_settings(std::string_view bytes, bool fixed_health) {
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
        if (fixed_health) {
            return sbk::edge::rauc_config_branch_writer::read_policy(bytes, "sbk.edge.qemu.health-owner",
                {"format", "version", "catalog", "identity", "cow_job"}, {}, 6);
        }
#endif
        need(!fixed_health, "Profile3 health unavailable");
        auto settings = Json::parse(bytes);
        (void)record::integer(settings.at("version"), 5);
        return settings;
    }
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
    std::shared_ptr<sbk::edge::rauc_record_publication::Publisher> reopen_profile3(const Json& config) {
        namespace writer = sbk::edge::rauc_config_branch_writer;
        record::exact(config, {"plan_path", "metadata", "records"});
        const auto start = clock_.now();
        need(start.has_value(), "Profile3 health startup clock");
        constexpr auto startup_budget = 30s;
        const auto deadline = std::chrono::steady_clock::now() + startup_budget;
        const UpdateWindow operation{clock_, *start, start->monotonic_ms +
            std::chrono::duration_cast<std::chrono::milliseconds>(startup_budget).count(), 5, {}};
        const auto plan = channel::read_root_branch_plan(config.at("plan_path"), operation);
        auto job = writer::open_job_storage(config);
        need(!job.health_window_root,"rolling health job requires the explicit window actor");
        const auto admitted = [](const void* raw) noexcept { return static_cast<const UpdateWindow*>(raw)->live(); };
        const auto request = job.publisher->read_committed_job(job.metadata_id, {deadline, {}, admitted, &operation});
        need(request && request->target.install_operation_id == request->target.job_id, "Profile3 committed install metadata");
        writer::require_plan_binding(plan.plan, request->target);
        const auto checkpoint = writer::open_job_checkpoint(job.checkpoint_root, *job.publisher, operation,
            {deadline, {}, admitted, &operation});
        auto records = job.records->open(writer::fixed_health_request(job, policy_, *request),
            {deadline, {}, admitted, &operation}, RootJobRecordSpace::reserved_only);
        need(records.session != nullptr, "Profile3 health reservation missing");
        const auto history = sbk::edge::rauc_journal_slots::Retained::open(*job.records,job.record_id,journal_.get(),lease_.get(),
            {deadline, {}, admitted, &operation},0,0,checkpoint,job.retained_health_windows);
        auto publication = sbk::edge::rauc_journal_slots::Publisher::open_installed(std::move(records.session),
            journal_.get(), lease_.get(), {deadline, {}, admitted, &operation},0,0,history);
        need(plan.input->check(operation) == native::ReleaseFilesError::none &&
            config_->check(operation) == native::ReleaseFilesError::none && operation.live(), "Profile3 protected health inputs changed");
        record_store_ = std::move(job.records);
        return publication;
    }
#endif
    void recover_named_staging() {
        outcomes_ = std::make_unique<sbk::edge::rauc_health_no_effect::Journal>(journal_.get(), lease_.get());
        for (const auto& name : journal_names(journal_.get(), sbk::edge::rauc_health_retention::scan_limit)) {
            if (name.starts_with("healthy-") && name.ends_with("-outcome.next")) {
                const auto prefix = name.substr(0, name.size() - std::string("outcome.next").size());
                recovery_scope(load_record(journal_.get(), prefix + "intent.json", record::Kind::intent));
            }
        }
        const auto before_gc = environment();
        (void)outcomes_->recover_staging(read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36), hs(hash(before_gc.data(),before_gc.size())),
            [this](std::string_view name) { return source_->generation_mode() &&
                (name.starts_with("install-") || name.starts_with("disarm-") || name.starts_with("activation-") || name.starts_with("last-good-") || name.starts_with("health-plan-") || name.starts_with("fallback-")); });
    }
    void recovery_scope(const Json& intent) const {
        need(intent.at("version") >= 4 && intent.at("boot") == read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36) &&
            intent.at("context").at("native_admission_sha256") == hs(native_digest_), "pending native scope changed");
        const auto stored = Json::parse(read_record_bytes(journal_.get(),"health-admission-"+boot_+".json",source_->journal_publication()));
        record::exact(stored,{"format","version","native_sha256","admission"});
        need(stored.at("format") == "sbk.edge.native-health-admission" && record::integer(stored.at("version"),1) == 1 &&
            stored.at("native_sha256") == hs(native_digest_) && stored.at("admission") == intent.at("context").at("admission"), "pending durable admission mismatch");
    }
    sbk::edge::root_reader_inventory::Snapshot readers_gate(const sbk::edge::root_reader_inventory::Snapshot* before_write=nullptr) const {
        source_->readers().check();
        need(sbk::edge::root_journal_readers::permits_writes(source_->readers().current_support(),sbk::edge::root_journal_readers::native_health_writes),"native health actual writer undeclared");
        const auto inventory=before_write?*before_write:sbk::edge::root_reader_inventory::capture(journal_.get(),lease_.get(),[this](const Json& intent) {
            need(!source_->journal_publication(), "Profile3 cannot reconcile named outcome staging");
            recovery_scope(intent);
            const auto sector=environment(); const auto digest=hs(hash(sector.data(),sector.size()));
            need(intent.at("before")==digest && intent.at("after")!=digest,"reader staging unchanged preimage");
        }, 0, 0, source_->generation_mode() ? sbk::edge::root_reader_inventory::FormatSet::fallback_install :
                                            sbk::edge::root_reader_inventory::FormatSet::legacy, source_->journal_publication());
        const auto result=sbk::edge::root_journal_readers::assess(source_->readers().supports(),inventory.facts);
        need(result.decision==sbk::edge::root_journal_readers::Decision::compatible,"Root journal reader incompatibility");
        need(!source_->journal_publication() || (inventory.install && !inventory.install->staging),
            "Profile3 requires a clean named journal");
        if (source_->generation_mode()) {
            need(inventory.install && (!inventory.install->staging || inventory.last_good_staging || inventory.health_staging) && inventory.install->present[4] && inventory.install->present[5] &&
                sbk::edge::root_journal_readers::generation_readers_compatible(source_->readers().current_install_support(),
                    source_->readers().other_install_support(), inventory.install), "generation health reader floor");
        }
        source_->readers().check(); return inventory;
    }
    void recover_pending() {
        auto* publication = source_->journal_publication();
        for (const auto& name : journal_names(journal_.get(), 128, publication)) {
            if (!name.starts_with("healthy-") || !name.ends_with("-intent.json")) { continue; }
            const auto intent = load_record(journal_.get(), name, record::Kind::intent, publication);
            if (intent.at("version")==5) {
                need(source_->generation_mode(),"planned health requires generation owner");
                const sbk::edge::rauc_health_plan_journal::Journal plans(journal_.get(),lease_.get(),0,0,{},
                    sbk::edge::rauc_install_journal::FallbackPolicy::supported,publication);
                const auto operation=intent.at("operation").get<std::string>();
                const auto receipt=plans.receipt(operation), outcome=plans.outcome(operation);
                need(receipt.has_value()!=outcome.has_value(),"planned health recovery remains unresolved");
                continue;
            }
            need(intent.at("version") == 4, "health record version");
            const auto prefix = name.substr(0, name.size() - std::string("intent.json").size()); struct stat s{};
            if (!::fstatat(journal_.get(), (prefix + "receipt.json").c_str(), &s, AT_SYMLINK_NOFOLLOW)) {
                need(record::same_operation(intent, load_record(journal_.get(), prefix + "receipt.json", record::Kind::receipt)), "past health record mismatch");
                need(::fstatat(journal_.get(), (prefix+"outcome.json").c_str(),&s,AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT,"conflicting terminal records");
            } else {
                need(errno == ENOENT,"health receipt lookup");
                if (!::fstatat(journal_.get(),(prefix+"outcome.json").c_str(),&s,AT_SYMLINK_NOFOLLOW)) {
                    need(record::same_no_effect(read_record_bytes(journal_.get(),name),load_record(journal_.get(),prefix+"outcome.json",record::Kind::no_effect)),"past outcome mismatch");
                } else {
                    need(errno == ENOENT && outcomes_,"legacy health outcome requires named recovery"); recovery_scope(intent);
                    const auto bytes = environment(); const auto digest = hs(hash(bytes.data(),bytes.size()));
                    if (intent.at("before") == digest) { (void)outcomes_->resolve(intent.at("operation").get<std::string>(),intent.at("boot").get<std::string>(),digest); }
                    else { (void)reconcile(journal_.get(),prefix,intent.at("boot").get<std::string>()); }
                }
            }
        }
    }
    void admission() {
        (void)readers_gate();
        const auto name = "health-admission-" + boot_ + ".json";
        auto* publication = source_->journal_publication();
        if (record_exists(journal_.get(), name, publication)) {
            const auto bytes=read_record_bytes(journal_.get(),name,publication);
            const auto stored = Json::parse(bytes); record::exact(stored, {"format", "version", "native_sha256", "admission"});
            need(stored.at("format") == "sbk.edge.native-health-admission" && record::integer(stored.at("version"), 1) == 1 && stored.at("native_sha256") == hs(native_digest_), "stored native admission changed");
            original_admission_ = stored.at("admission").get<std::string>(); const auto decoded = channel::decode_confirmation_response(original_admission_);
            need(decoded && decoded->observation && decoded->observation->phase == BackendPhase::trial, "stored native admission schema"); admitted_ = *decoded->observation;
            need(admitted_.binding.boot == source_->boot() && admitted_.binding.slot == source_->slot() && admitted_.binding.release == unhex<Digest>(source_->release()) &&
                admitted_.binding.hardware == context_.hardware && admitted_.binding.config == context_.config && admitted_.binding.data == context_.data &&
                (!source_->job() || admitted_.binding.job == *source_->job()), "stored native binding changed");
            if (publication) { need(!publication->publish(name,bytes,{},{}), "mapped admission resume changed"); }
            else { sbk::edge::rauc_atomic_file::synchronize(journal_.get(),name,bytes); }
        } else {
            const auto begin = clock_.now(); need(begin.has_value(), "admission clock"); Identity job{};
            if (source_->job()) { job = *source_->job(); }
            else { need(::RAND_bytes(job.data(), static_cast<int>(job.size())) == 1, "admission entropy"); }
            admitted_ = {{job, source_->boot(), unhex<Digest>(source_->release()), context_.hardware, context_.config, context_.data, 1, source_->slot()},
                {}, *begin, source_->boot(), {}, begin->monotonic_ms, 3, BackendPhase::trial, true, false};
            original_admission_ = channel::encode_confirmation_response({job, 1, channel::ConfirmationMethod::inspect, admitted_, {}});
            const auto bytes = Json{{"format", "sbk.edge.native-health-admission"}, {"version", 1},
                {"native_sha256", hs(native_digest_)}, {"admission", original_admission_}}.dump();
            if (publication) { need(publication->publish(name,bytes,{},{}), "fresh mapped admission required"); }
            else { protected_write(journal_.get(), name, bytes); }
        }
        // Same-boot process resume uses the durable exact binding/receipt.
        const auto vars = variables(environment());
        if (vars.contains("SBK_HEALTH_OP") && vars.at("SBK_HEALTH_BOOT") == read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36)) {
            const auto prefix = "healthy-" + vars.at("SBK_HEALTH_OP") + '-';
            const auto receipt = reconcile(journal_.get(), prefix, vars.at("SBK_HEALTH_BOOT"), publication);
            need(receipt.at("context").at("admission") == original_admission_ && receipt.at("context").at("native_admission_sha256") == hs(native_digest_), "resumed receipt native scope");
            if (const auto event=source_->persist_last_good(journal_.get(), lease_.get(), receipt)) { emit(*event); }
            confirmed_ = unhex<Identity>(vars.at("SBK_HEALTH_OP"));
            resumed_receipt_ = receipt;
        }
        for (const auto& name : journal_names(journal_.get(), 128, publication)) {
            if (!name.starts_with("healthy-") || !name.ends_with("-outcome.json")) { continue; }
            const auto outcome = load_record(journal_.get(),name,record::Kind::no_effect,publication);
            if (outcome.at("boot") != read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36)) { continue; }
            need(confirmed_ == Identity{} && not_applied_ == Identity{},"multiple terminal operations for admission");
            const auto prefix = name.substr(0,name.size()-std::string("outcome.json").size());
            const auto intent = load_record(journal_.get(),prefix+"intent.json",record::Kind::intent,publication); recovery_scope(intent);
            need(intent.at("context").at("admission") == original_admission_,"outcome admission changed");
            if (intent.at("version")==5) {
                need(outcome.at("version")==2 && record::same_no_effect(read_record_bytes(journal_.get(),prefix+"intent.json",publication),outcome),"planned same-boot outcome binding");
            } else {
                need(outcomes_ != nullptr, "legacy same-boot outcome requires named recovery");
                const auto bytes = environment();
                (void)outcomes_->resolve(outcome.at("operation").get<std::string>(),outcome.at("boot").get<std::string>(),hs(hash(bytes.data(),bytes.size())));
            }
            not_applied_ = unhex<Identity>(outcome.at("operation").get<std::string>());
        }
    }
    void launch() {
        // DurableFiles traverses each ancestor with O_RDONLY|O_DIRECTORY.
        // Only these non-secret parent names are public; files remain 0600
        // and the unprivileged journal itself remains updater-owned 0700.
        directory("/run/sbk-root-confirmation", 0755); const auto root = runtime(boot_); directory(root, 0755);
        struct stat s{}; const auto private_root = root + "/journal";
        if (::lstat(private_root.c_str(), &s)) { need(errno == ENOENT && !::mkdir(private_root.c_str(), 0700) && !::chown(private_root.c_str(), identity_.at("uid").get<unsigned>(), identity_.at("gid").get<unsigned>()) && !::chmod(private_root.c_str(), 0700), "main journal provision"); }
        directory(private_root, 0700, identity_.at("uid").get<unsigned>(), identity_.at("gid").get<unsigned>());
        Fd root_fd(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (::fstatat(root_fd.get(), "identity.json", &s, AT_SYMLINK_NOFOLLOW)) { need(errno == ENOENT, "identity lookup"); protected_write(root_fd.get(), "identity.json", identity_.dump()); }
        else {
            const auto bytes=read_file((root+"/identity.json").c_str(),1024);
            need(Json::parse(bytes)==identity_,"identity changed");
            sbk::edge::rauc_atomic_file::synchronize(root_fd.get(),"identity.json",bytes);
        }
        int sockets[2]; need(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sockets), "main socketpair"); channel_ = high(sockets[0]); auto child_channel = high(sockets[1]);
        int yes = 1, capacity = 8192; need(!::setsockopt(channel_.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)) &&
            !::setsockopt(channel_.get(), SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity)) &&
            !::setsockopt(channel_.get(), SOL_SOCKET, SO_RCVBUF, &capacity, sizeof(capacity)), "main credentials/buffer bounds");
        int health[2], output[2]; need(!::pipe2(health, O_CLOEXEC | O_NONBLOCK) && !::pipe2(output, O_CLOEXEC | O_NONBLOCK), "main pipes");
        auto input = high(health[0]); health_ = high(health[1]); main_output_ = high(output[0]); auto child_output = high(output[1]);
        auto parent = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0)));
        auto error = high(::open((root + "/main.err").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600)); SpawnActions actions;
        for (const auto& [from, to] : {std::pair{input.get(), 0}, {child_output.get(), 1}, {error.get(), 2}, {child_channel.get(), 3}, {parent.get(), 9}}) { need(!::posix_spawn_file_actions_adddup2(&actions.actions, from, to), "main spawn descriptors"); }
        for (int fd = 4; fd < 9; ++fd) { need(!::posix_spawn_file_actions_addclose(&actions.actions, fd), "main close privileged fd"); }
        need(!::posix_spawn_file_actions_addclosefrom_np(&actions.actions, 10), "main closefrom");
        const auto parent_text = std::to_string(::getpid());
        const auto* mode = ::lstat((private_root + "/trial-state.json").c_str(), &s) == 0 ? "resume" : "enroll";
        char exe[] = "rauc-health-owner-lab", role[] = "--updater", path[] = "PATH=/bin", libs[] = "LD_LIBRARY_PATH=/lib";
        char budget[] = "--operation-budget-ms=1000";
        std::vector<char*> argv{exe, role, boot_.data(), const_cast<char*>(parent_text.c_str()), const_cast<char*>(mode)};
        if (source_->generation_mode()) { argv.push_back(budget); }
        auto fallback_arg = fallback_source_plan_ ? "--fallback-source-plan="+hs(*fallback_source_plan_) : std::string{};
        if(fallback_source_plan_){argv.push_back(fallback_arg.data());}
        argv.push_back(nullptr); char* env[]{path, libs, nullptr};
        need(!::posix_spawn(&updater_.pid, "/bin/rauc-health-owner-lab", &actions.actions, &actions.attributes, argv.data(), env), "spawn actual main updater");
        main_pidfd_ = high(static_cast<int>(::syscall(SYS_pidfd_open, updater_.pid, 0)));
        const auto birth = native::parse_process_birth(read_file(("/proc/" + std::to_string(updater_.pid) + "/stat").c_str(), 4096)); need(birth.has_value(), "main birth");
        requester_ = identity_; requester_["pid"] = updater_.pid; requester_["birth"] = birth->start_ticks;
    }
    void refresh(const UpdateWindow& w) {
        try {
            auto publication = source_->publication(w); if (publication) { latest_ = std::string(publication->bytes()); }
            const auto current = source_->capture(w); need(current.supervisor->startup().context == context_ && config_->check(w) == native::ReleaseFilesError::none, "admitted context changed");
            latest_ = std::string(current.supervisor->publication_bytes()); const auto now = clock_.now(); need(now.has_value(), "health clock");
            const auto projected = adapter_->capture(latest_, *now); if (projected.proof) { proof_ = projected.proof; (void)gate_->observe(*proof_, *now); }
        } catch (const std::exception& error) {
            if (std::chrono::steady_clock::now() >= next_diagnostic_) {
                std::cerr << "Root native health source: " << error.what() << '\n'; next_diagnostic_ = std::chrono::steady_clock::now() + 1s;
            }
            const auto now = clock_.now(); if (now) { TrialHealthProof bad{admitted_.binding, admitted_.binding.job, native_digest_, ++negative_sequence_, now->monotonic_ms, false, false, false, false, false}; (void)gate_->observe(bad, *now); }
        }
        ++health_generation_;
    }
    void pump_health() {
        if (pending_.empty() && !latest_.empty() && health_generation_ != sent_generation_) { pending_ = latest_ + '\n'; sent_generation_ = health_generation_; }
        if (pending_.empty()) { return; }
        const auto size = ::write(health_.get(), pending_.data(), pending_.size());
        if (size > 0) { pending_.erase(0, static_cast<std::size_t>(size)); }
        else { need(size < 0 && (errno == EAGAIN || errno == EINTR), "main health pipe closed"); }
    }
    void drain_main() {
        std::array<char, 4096> bytes{};
        for (;;) {
            const auto size = ::read(main_output_.get(), bytes.data(), bytes.size());
            if (size < 0 && (errno == EAGAIN || errno == EINTR)) { return; } if (!size) { return; } need(size > 0, "main output read");
            output_.append(bytes.data(), static_cast<std::size_t>(size)); need(output_.size() <= 32768, "main output queue bound");
            for (auto end = output_.find('\n'); end != output_.npos; end = output_.find('\n')) {
                auto value = Json::parse(output_.substr(0, end)); output_.erase(0, end + 1); value["owner_updater_pid"] = updater_.pid; emit(value);
            }
        }
    }
    void main_live(const UpdateWindow& w) { need(!signals_.cancellation().stop_requested() && config_->check(w) == native::ReleaseFilesError::none, "owner cancelled/configuration changed"); source_->check_main(main_pidfd_.get(), requester_, w); }
    void publish_scoped_confirmation(const Identity& operation, const Json& receipt,
            std::int64_t issued, std::int64_t deadline, std::int64_t effect_deadline) {
        const auto readback = environment();
        need(record::sha(readback) == receipt.at("after").get_ref<const std::string&>(), "scoped confirmation NOR changed before reporting");
        const auto variables_after = variables(readback);
        emit(Json{{"event", "uboot_scoped_confirmation"}, {"boot", boot_}, {"slot", source_->slot()}, {"job", hs(admitted_.binding.job)},
            {"operation", hs(operation)}, {"updater_pid", updater_.pid}, {"journal_version", receipt.at("version")}, {"native_admission_sha256", hs(native_digest_)},
            {"issued_ms", issued}, {"deadline_ms", deadline}, {"effective_deadline_ms", effect_deadline}, {"effect_dispatches", 1},
            {"readback_sha256", receipt.at("after")}, {"a_left", variables_after.at("BOOT_A_LEFT")}, {"b_left", variables_after.at("BOOT_B_LEFT")},
            {"order", variables_after.at("BOOT_ORDER")}, {"production_admission", false}});
        confirmed_ = operation;
    }
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
    struct RollingPending {
        std::int64_t issued{}, deadline{}, effect_deadline{};
        std::string exact_intent;
    };
    bool settle_observed_rolling(const UpdateWindow& w, const NativeSnapshot& native) {
        if (!rolling_ || !rolling_pending_ || confirmed_ != Identity{} || !rauc_->rolling_readback()) { return false; }
        const auto& observed = *rauc_->rolling_readback();
        const auto& pending = *rolling_pending_;
        need(observed.operation == hs(attempted_) && !pending.exact_intent.empty(), "rolling health pending operation changed");
        source_->check_rolling_grant_source(*rolling_);
        (void)std::fprintf(stderr, "rolling health settlement phase=inspect_enter\n");
        const auto revalidate = [&](const UpdateWindow& operation) {
            main_live(operation);
            source_->readers().check();
            need(record::sha(environment()) == observed.after_sha256 && operation.live(), "rolling health settlement readback changed");
        };
        const auto settlement = rolling_->scope_settlement(w, observed, pending.exact_intent, revalidate);
        const auto [receipt, event] = source_->settle_rolling_readback(journal_.get(), lease_.get(), native, w, observed, pending.exact_intent);
        if (!receipt) {
            (void)std::fprintf(stderr, "rolling health settlement phase=receipt_durable effect_dispatches=0\n");
            return false;
        }
        rolling_->check_settled();
        if (event) { emit(*event); }
        (void)std::fprintf(stderr, "rolling health settlement phase=receipt_and_last_good_durable effect_dispatches=0\n");
        publish_scoped_confirmation(attempted_,*receipt,pending.issued,pending.deadline,pending.effect_deadline);
        drop_confirmation_reply(attempted_);
        return true;
    }
#endif
    BackendObservation inspect(const UpdateWindow& w) {
        main_live(w); const auto native = source_->capture(w); need(native.supervisor->startup().context == context_, "inspect context changed");
        auto* publication = source_->journal_publication();
        bool settled = false;
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        settled = settle_observed_rolling(w,native);
#endif
        if (confirmed_ != Identity{} && !settled) {
            const auto receipt = reconcile(journal_.get(), "healthy-" + hs(confirmed_) + '-',
                read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36), publication);
            need(receipt.at("context").at("admission") == original_admission_, "inspect receipt binding");
        }
        if (not_applied_ != Identity{}) {
            const auto prefix = "healthy-" + hs(not_applied_) + '-';
            const auto raw_intent = read_record_bytes(journal_.get(),prefix+"intent.json",publication);
            const auto outcome = load_record(journal_.get(),prefix+"outcome.json",record::Kind::no_effect,publication);
            const auto bytes = environment();
            need(record::same_no_effect(raw_intent,outcome) && outcome.at("boot") == read_file("/proc/sys/kernel/random/boot_id",64).substr(0,36) &&
                outcome.at("observed_sha256") == hs(hash(bytes.data(),bytes.size())) &&
                !record_exists(journal_.get(),prefix+"receipt.json",publication),"inspect unchanged outcome mismatch");
        }
        const auto now = clock_.now(); need(now && w.contains(*now), "inspect expiry"); auto out = admitted_;
        out.sampled_ms = now->monotonic_ms;
        out.phase = not_applied_ != Identity{} ? BackendPhase::not_applied : confirmed_ != Identity{} ? BackendPhase::confirmed : attempted_ != Identity{} ? BackendPhase::confirm_pending : BackendPhase::trial;
        out.operation = not_applied_ != Identity{} ? not_applied_ : confirmed_ != Identity{} ? confirmed_ : attempted_; return out;
    }
    BackendAction confirm(const channel::ConfirmationRequest& q, const UpdateWindow& w) {
        need(q.binding == std::optional(admitted_.binding), "main confirm binding");
        if (not_applied_ != Identity{}) { return BackendAction::rejected; }
        if (confirmed_ != Identity{}) { return confirmed_ == q.operation ? BackendAction::accepted : BackendAction::rejected; }
        if (attempted_ != Identity{}) { return attempted_ == q.operation ? BackendAction::indeterminate : BackendAction::rejected; }
        ConfirmationTrace trace(q);
        const auto initial_readers=readers_gate();
        trace.mark("readers_ready");
        refresh(w); main_live(w); const auto now = clock_.now(); need(now.has_value(), "grant health clock"); const auto assessment = gate_->evaluate(*now);
        need(assessment.decision == TrialDecision::eligible && proof_ && proof_->sequence == assessment.sequence, "Root health not eligible");
        trace.mark("health_ready");
        const auto proof = *proof_; Json context{{"request", channel::encode_confirmation_request(q)}, {"admission", original_admission_},
            {"native_admission_sha256", hs(native_digest_)}, {"requester", requester_}, {"health_reporter", hs(proof.reporter)}, {"health_graph", hs(proof.graph)},
            {"health_sequence", proof.sequence}, {"health_sampled_ms", proof.sampled_ms}, {"health_valid_until_ms", assessment.valid_until_ms}};
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        const UpdateWindow storage_operation{clock_,w.issued,std::min(w.deadline_ms,assessment.valid_until_ms),w.suspend_ms,w.stop};
        auto storage_scope=rolling_?rolling_->scope_write(storage_operation):nullptr;
#endif
        attempted_ = q.operation; // An ambiguous dispatch is pending, never a fresh available trial.
        LabBinding::Prepare prepare_health; LabBinding::Persist persist_health;
        LabBinding::Timing grant_timing;
        std::stop_token grant_stop;
        std::string prepared_intent;
        bool rolling_grant = false;
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        if (rolling_) {
            rolling_grant = true;
            rolling_pending_ = RollingPending{q.issued.monotonic_ms,q.deadline_ms,storage_operation.deadline_ms,{}};
            grant_timing = [&trace](const char* phase) { trace.grant_mark(phase); };
            grant_stop = w.stop;
        }
#endif
        if (source_->generation_mode()) {
            prepare_health=[this, &trace, &w, &prepared_intent, rolling_grant, deadline=std::min(w.deadline_ms,assessment.valid_until_ms)](
                    const Json& intent,std::string_view before,std::string_view after) {
                trace.mark("plan_enter");
                try {
                    source_->prepare_health(journal_.get(),lease_.get(),intent,before,after);
                } catch (...) {
                    const auto sampled = clock_.now();
                    const UpdateWindow storage{w.clock,w.issued,deadline,w.suspend_ms,w.stop};
                    (void)std::fprintf(stderr, "Root health plan failed sample_ok=%u remaining_ms=%lld window_open=%u stop=%u\n",
                        unsigned(sampled.has_value()),static_cast<long long>(sampled ? deadline-sampled->monotonic_ms : 0),
                        unsigned(sampled && storage.contains(*sampled)),unsigned(w.stop.stop_requested()));
                    throw;
                }
                if (rolling_grant) {
                    prepared_intent = intent.dump() + '\n';
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
                    rolling_pending_->exact_intent = prepared_intent;
#endif
                }
                trace.mark("plan_durable");
            };
            persist_health=[this, &trace](const Json& value) {
                const bool intent = value.at("format")=="sbk.edge.nor-guard-lab-intent";
                (void)readers_gate();
                trace.mark(intent ? "intent_readers_ready" : "receipt_readers_ready");
                if (value.at("format")=="sbk.edge.nor-guard-lab-intent") {
                    need(source_->persist_health(journal_.get(),lease_.get(),value)==sbk::edge::rauc_install_journal::Begin::published,"fresh planned health intent required");
                } else { (void)source_->persist_health(journal_.get(),lease_.get(),value); }
                trace.mark(intent ? "intent_durable" : "receipt_durable");
            };
        }
        trace.mark("mark_enter");
        const auto receipt = rauc_->mark_scoped(context, main_pidfd_.get(), [&, initial_readers](const UpdateWindow& original, sbk::edge::rauc_effect_lab::HealthCheckStage stage) {
            trace.mark("grant_enter");
            using Stage = sbk::edge::rauc_effect_lab::HealthCheckStage;
            const bool trace_prepared = rolling_grant && stage == Stage::prepared_grant;
            const auto check_health = [&] {
                pollfd channel{channel_.get(), POLLIN, 0}; need(::poll(&channel, 1, 0) == 0, "main channel revoked before grant");
                if (trace_prepared) { trace.grant_mark("channel_ready"); }
                refresh(original);
                if (trace_prepared) { trace.grant_mark("native_refreshed"); }
                main_live(original);
                if (trace_prepared) { trace.grant_mark("requester_ready"); }
                const auto fresh = clock_.now(); need(fresh.has_value(), "grant recapture clock"); const auto healthy = gate_->evaluate(*fresh);
                need(healthy.decision == TrialDecision::eligible && proof_ && proof_->reporter == proof.reporter && proof_->graph == proof.graph &&
                    healthy.valid_until_ms >= original.deadline_ms && original.live(), "fresh native health revoked grant");
                trace.mark("grant_health_ready");
            };
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
            if (rolling_ && stage == Stage::prepared_grant) {
                trace.grant_mark("prepared_enter");
                source_->check_rolling_grant_source(*rolling_);
                const auto linux_boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36);
                rolling_->check_prepared_grant(original, hs(q.operation), linux_boot,
                    sbk::edge::rauc_install_record::read_slot(source_->slot()), prepared_intent, [&](const auto& inventory) {
                        trace.grant_mark("capacity_ready");
                        (void)readers_gate(&inventory);
                        trace.mark("grant_readers_ready");
                        trace.grant_mark("readers_ready");
                        check_health();
                    });
                trace.grant_mark("selected_revalidated");
                return;
            }
#endif
            // No journal mutation occurs before preflight in this serial
            // owner lease. Recheck the pinned readers against that immutable
            // inventory. Legacy post-write/grant checks capture afresh.
            (void)readers_gate(stage == Stage::preflight ? &initial_readers : nullptr);
            trace.mark("grant_readers_ready");
            // The preflight precedes the durable intent. Exact operation slots
            // are checked after intent/plan publication and before the NOR grant.
            if (stage == Stage::prepared_grant) { source_->check_health_capacity(q.operation); }
            check_health();
        }, fault_ == "after_readback", fault_ == "before_commit",std::move(prepare_health),std::move(persist_health),source_->health_boot_order(),
            source_->journal_publication(), rolling_grant, std::move(grant_timing), grant_stop);
        trace.mark("mark_return");
        if (!receipt) {
            trace.mark("await_storage_inspect");
            return BackendAction::indeterminate;
        }
        if (const auto event=source_->persist_last_good(journal_.get(), lease_.get(), *receipt)) { emit(*event); }
        trace.mark("last_good");
        publish_scoped_confirmation(q.operation,*receipt,q.issued.monotonic_ms,q.deadline_ms,std::min(q.deadline_ms, assessment.valid_until_ms));
        drop_confirmation_reply(q.operation);
        return BackendAction::accepted;
    }
    void drop_confirmation_reply(const Identity& operation) {
        if (fault_ == "lost_reply") {
            emit(Json{{"event","uboot_health_reply_dropped"},{"boot",boot_},{"operation",hs(operation)}});
            need(!::shutdown(channel_.get(),SHUT_RDWR), "lost reply cut");
        }
    }
    void serve() {
        std::array<char, channel::confirmation_frame_bytes + 1> bytes{}; alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred)) + CMSG_SPACE(4*sizeof(int))> ancillary{};
        iovec buffer{bytes.data(), bytes.size()}; msghdr message{}; message.msg_iov = &buffer; message.msg_iovlen = 1; message.msg_control = ancillary.data(); message.msg_controllen = ancillary.size();
        const auto count = ::recvmsg(channel_.get(), &message, MSG_TRUNC | MSG_DONTWAIT | MSG_CMSG_CLOEXEC); unsigned credentials{}; bool valid = true;
        ucred observed_sender{};
        for (auto* item = CMSG_FIRSTHDR(&message); item; item = CMSG_NXTHDR(&message, item)) {
            if (item->cmsg_level == SOL_SOCKET && item->cmsg_type == SCM_RIGHTS) {
                const auto size = item->cmsg_len >= CMSG_LEN(0) ? item->cmsg_len - CMSG_LEN(0) : 0;
                for (std::size_t at = 0; at + sizeof(int) <= size; at += sizeof(int)) { int fd{-1}; std::memcpy(&fd, static_cast<const unsigned char*>(CMSG_DATA(item)) + at, sizeof(fd)); if (fd >= 0) { ::close(fd); } } valid = false;
            } else if (item->cmsg_level == SOL_SOCKET && item->cmsg_type == SCM_CREDENTIALS && item->cmsg_len == CMSG_LEN(sizeof(ucred))) {
                ucred peer{}; std::memcpy(&peer, CMSG_DATA(item), sizeof(peer)); ++credentials;
                observed_sender = peer;
                valid = valid && peer.pid == updater_.pid && peer.uid == identity_.at("uid").get<unsigned>() && peer.gid == identity_.at("gid").get<unsigned>();
            } else { valid = false; }
        }
        if (!(count > 0 && static_cast<std::size_t>(count) <= channel::confirmation_frame_bytes && !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) && credentials == 1 && valid)) {
            std::cerr << "main frame diagnostic count=" << count << " flags=" << message.msg_flags << " credentials=" << credentials
                << " sender=" << observed_sender.pid << ':' << observed_sender.uid << ':' << observed_sender.gid << " expected=" << updater_.pid << ':' << identity_.at("uid") << ':' << identity_.at("gid") << '\n';
            throw std::runtime_error("main authenticated request frame");
        }
        const auto q = channel::decode_confirmation_request({bytes.data(), static_cast<std::size_t>(count)}); need(q && q->boot == source_->boot() && ++sequence_ == q->sequence, "main request scope/sequence");
        if (session_ == Identity{}) { session_ = q->session; } need(session_ == q->session, "main session changed");
        const UpdateWindow original{clock_, q->issued, q->deadline_ms, q->suspend_ms, signals_.cancellation()};
        channel::ConfirmationResponse reply{q->session, q->sequence, q->method, {}, {}};
        try {
            need(original.live(), "original main request expired");
            if (q->method == channel::ConfirmationMethod::inspect) { reply.observation = inspect(original); }
            else { reply.action = confirm(*q, original); }
        } catch (const std::exception& error) {
            std::cerr << "Root health owner request: " << error.what() << '\n';
            if (q->method == channel::ConfirmationMethod::confirm) { reply.action = BackendAction::indeterminate; }
        }
        const auto encoded = channel::encode_confirmation_response(reply);
        const auto sent = ::send(channel_.get(), encoded.data(), encoded.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (q->sequence <= 3 || q->method == channel::ConfirmationMethod::confirm) {
            std::cerr << "Root health request sequence=" << q->sequence << " method=" << static_cast<int>(q->method)
                << " observation=" << reply.observation.has_value() << " sent=" << sent << '/' << encoded.size() << '\n';
        }
    }
    void stop() {
        if (stopped_) { return; } stopped_ = true; health_.reset();
        if (updater_.pid > 0) {
            const auto until = std::chrono::steady_clock::now() + 3s;
            for (;;) {
                int status{}; const auto reaped = ::waitpid(updater_.pid, &status, WNOHANG);
                if (reaped == updater_.pid) {
                    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { std::cerr << "main updater cleanup exit status=" << status << '\n'; }
                    updater_.pid = -1; break;
                }
                need(reaped == 0 || (reaped < 0 && errno == EINTR), "main stop wait");
                if (std::chrono::steady_clock::now() >= until) { (void)::kill(updater_.pid, SIGKILL); (void)::waitpid(updater_.pid, nullptr, 0); updater_.pid = -1; break; }
                drain_main(); std::this_thread::sleep_for(10ms);
            }
        }
        if (rauc_) { rauc_->close(); }
    }
    Clock local_clock_; Clock& clock_=local_clock_; native::NorBootPolicy policy_; Fd journal_, lease_; std::shared_ptr<const native::PinnedConfiguration> config_;
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
    std::shared_ptr<sbk::edge::rauc_health_window::Publisher> rolling_;
    std::optional<UpdateWindow> rolling_startup_;
    std::optional<RollingPending> rolling_pending_;
#endif
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
    std::unique_ptr<RootJobRecordStore> record_store_;
#endif
    std::unique_ptr<NativeSource> source_; std::unique_ptr<sbk::edge::rauc_effect_lab::Instance> rauc_;
    std::unique_ptr<sbk::edge::rauc_health_no_effect::Journal> outcomes_;
    Json identity_, requester_; std::optional<Json> resumed_receipt_; channel::ServiceContext context_; Digest native_digest_{}; BackendObservation admitted_;
    std::string boot_, original_admission_, latest_, pending_, output_, fault_; Identity confirmed_{}, not_applied_{}, attempted_{}, session_{};
    std::unique_ptr<channel::ServiceHealthAdapter> adapter_; std::unique_ptr<TrialHealthGate> gate_; std::optional<TrialHealthProof> proof_;
    std::optional<Digest> fallback_source_plan_;
    std::uint64_t negative_sequence_{}, sequence_{}, health_generation_{}, sent_generation_{}; Fd channel_, health_, main_output_, main_pidfd_; Child updater_;
    native::ProcessSignalBridge signals_; bool stopped_{};
    std::chrono::steady_clock::time_point next_diagnostic_{};
};
}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--reader-support") {
            std::cout << sbk::edge::root_journal_readers::support_text << '\n'; return 0;
        }
        need(::geteuid() == 0, "Root only"); sbk::edge::rauc_effect_peer::lab_image();
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        if (argc == 3 && std::string_view(argv[1]) == "--inspect-config-window") {
            using WindowActor = sbk::edge::rauc_health_window_recovery::Actor;
            return WindowActor::run(argv[2], WindowActor::Mode::inspect);
        }
        if (argc == 3 && std::string_view(argv[1]) == "--bootstrap-config-window") {
            using WindowActor = sbk::edge::rauc_health_window_recovery::Actor;
            return WindowActor::run(argv[2], WindowActor::Mode::bootstrap);
        }
#endif
        need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "owner subreaper"); (void)::signal(SIGPIPE, SIG_IGN); ::umask(0177);
#if defined(SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
        if(argc==3){
            const std::string_view command=argv[1];
            if(command=="--serve-config-window-target" || command=="--serve-config-window-fallback"){
                using WindowActor=sbk::edge::rauc_health_window_recovery::Actor;
                const bool target=command=="--serve-config-window-target";
                return WindowActor::run(argv[2],target?WindowActor::Mode::serve_target:WindowActor::Mode::serve_fallback,
                    [target](WindowActor::Running running){
                        Owner owner(std::move(running),target?BootScope::target:BootScope::fallback);
                        owner.run();
                    });
            }
        }
#endif
        if (argc >= 2 && std::string_view(argv[1]) == "--updater") { return updater_role(argc, argv); }
        bool fixed_health = false;
        auto scope = BootScope::either;
#if defined(SBK_EDGE_LAB_FIXED_HEALTH)
        if (argc==3 && std::string_view(argv[1])=="--serve-config-target") { scope=BootScope::target; }
        if (argc==3 && std::string_view(argv[1])=="--serve-config-fallback") { scope=BootScope::fallback; }
        fixed_health = scope!=BootScope::either || (argc == 3 && std::string_view(argv[1]) == "--serve-config-generation");
        if (fixed_health) { need(!::getuid() && !::getgid() && !::getegid(), "Profile3 health Root identity"); }
#endif
        need(argc == 3 && (fixed_health || std::string_view(argv[1]) == "--serve"), "fixed owner mode");
        Owner owner(argv[2], fixed_health, scope); owner.run(); return 0;
    } catch (const std::exception& error) { std::cerr << "RAUC health owner LAB: " << error.what() << '\n'; return 1; }
}
