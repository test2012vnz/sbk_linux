#pragma once

#include "rauc_journal_slot_adapter.hpp"
#include "rauc_config_release_proof.hpp"
#include "rauc_config_slot_mount.hpp"
#include "rauc_config_prepare_target.hpp"
#include <sbk_edge/update/config_branch_activation.hpp>
#include <sbk_edge/update/development/installed_catalog.hpp>
#include <sbk_edge/update/development/root_branch_policy.hpp>

namespace sbk::edge::rauc_config_branch_writer {
using namespace boot_effect_lab;
namespace native = platform::linux;
namespace development = update::development;
namespace record = boot_effect_record;
using SteadyClock = std::chrono::steady_clock;

inline Json read_policy(std::string_view bytes, std::string_view format, std::initializer_list<const char*> fields,
                        std::string_view optional_field = {}, unsigned version = 1, std::string_view second_optional = {}) {
    std::vector<std::set<std::string>> keys;
    unsigned events{};
    auto result = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        need(depth <= 8 && ++events <= 1024, "branch writer policy bounds");
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) {
            need(!keys.empty() && keys.back().insert(value.get<std::string>()).second, "branch writer duplicate key");
        }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
    const auto optional_count = static_cast<std::size_t>(!optional_field.empty() && result.contains(optional_field)) +
        static_cast<std::size_t>(!second_optional.empty() && result.contains(second_optional));
    need(result.is_object() && result.size() == fields.size() + optional_count, "branch writer policy fields");
    for (const auto* field : fields) { need(result.contains(field), "branch writer policy field"); }
    need(result.at("format") == format && record::integer(result.at("version"), version) == version,
         "branch writer policy version");
    return result;
}

inline Fd broker_socket(int number) {
    int domain{}, type{}, credentials{};
    const auto option = [&](int name, int& result) {
        socklen_t size = sizeof(result);
        return !::getsockopt(number, SOL_SOCKET, name, &result, &size) && size == sizeof(result);
    };
    need(number > STDERR_FILENO && option(SO_DOMAIN, domain) && domain == AF_UNIX &&
        option(SO_TYPE, type) && type == SOCK_SEQPACKET && option(SO_PASSCRED, credentials) && credentials == 1 &&
        !::fcntl(number, F_SETFD, FD_CLOEXEC), "branch writer inherited broker socket");
    return Fd(number);
}

inline void wait_manager(int fd, const update::UpdateWindow& operation) {
    while (operation.live()) {
        pollfd socket{fd, POLLIN, 0};
        const auto status = ::poll(&socket, 1, 20);
        if (status == 0 || (status < 0 && errno == EINTR)) { continue; }
        need(status == 1 && socket.revents == POLLIN, "branch writer Manager disconnected");
        return; // Root broker authenticates and consumes the queued challenge.
    }
    throw std::runtime_error("branch writer Manager deadline");
}

inline std::string bootname(const native::NorBootPolicy& policy, std::string_view slot) {
    const auto match = std::ranges::find(policy.slots, slot, &native::BootRootSlot::id);
    need(match != policy.slots.end(), "branch writer reservation slot");
    return match->bootname;
}

inline std::shared_ptr<const native::PinnedConfiguration> pin_policy(const std::filesystem::path& path, const update::UpdateWindow& operation) {
    const auto pinned = native::read_pinned_configuration({path.parent_path(), path.filename().string(), 0}, operation);
    need(pinned.configuration != nullptr, "branch writer protected policy");
    return pinned.configuration;
}

inline update::RootJobBrokerPeer manager_peer(const Json& channel,bool prepare_channel=false) {
    using development::root_branch_number;
    need(channel.is_object()&&channel.size()==4+channel.count("preflight_ready")+
        (prepare_channel?channel.count("prepare_descriptor"):0),
        "branch writer broker settings");
    if(channel.contains("preflight_ready")){
        need(channel.at("preflight_ready").is_boolean()&&channel.at("preflight_ready")==true,"branch writer preflight setting");
    }
    const update::RootJobBrokerPeer peer{root_branch_number<std::int32_t>(channel.at("manager_pid")),
        root_branch_number<std::uint32_t>(channel.at("uid")), root_branch_number<std::uint32_t>(channel.at("gid"))};
    need(peer.pid > 0 && peer.uid && peer.gid && peer.uid != static_cast<std::uint32_t>(-1) &&
        peer.gid != static_cast<std::uint32_t>(-1), "branch writer Manager identity");
    return peer;
}

inline std::shared_ptr<const native::SignatureVerifiedRelease> authenticate_archive(const development::InstalledTrustSettings& archives,
    const std::filesystem::path& root, const native::ArtifactIdentity& id, const update::UpdateWindow& operation,
    native::StagingAccess access = native::StagingAccess::owner) {
    const native::LinuxReleaseVerifier verifier(archives.verifier);
    auto stage = native::open_artifact_staging(root, archives.staging, {}, access);
    need(stage.store != nullptr, "branch writer staged archive");
    const auto artifact = stage.store->acquire(id, operation);
    need(artifact.artifact != nullptr, "branch writer pinned archive");
    auto release = verifier.verify(artifact.artifact, operation);
    need(release.release != nullptr, "branch writer archive signature");
    return release.release;
}

struct AuthenticatedInstalledArchives {
    native::ReleaseFilesPolicy current_files, fallback_files;
    std::shared_ptr<const native::SignatureVerifiedRelease> current, fallback;
    [[nodiscard]] native::InstalledPairResult verify(const update::UpdateWindow& window) const {
        return native::verify_installed_pair(current_files,current,fallback_files,fallback,window);
    }
};

inline AuthenticatedInstalledArchives authenticate_installed_archives(const development::InstalledBootstrap& bootstrap,
    const storage::ConfigInstallContext* context,std::string_view boot_slot,const update::UpdateWindow& operation,
    const storage::ConfigInstalledSlot* installed_target=nullptr,native::StagingAccess access=native::StagingAccess::owner) {
    const auto& trust=bootstrap.settings();
    auto current=trust.current;
    auto fallback=trust.fallback;
    if(trust.slots){
        need(context!=nullptr,"COW installed trust requires committed context");
        const auto& slots=*trust.slots;
        const auto active=std::ranges::find(slots,boot_slot,&development::InstalledSlotSettings::slot);
        need(active!=slots.end(),"COW installed trust missing running slot");
        const auto& other=slots[active==slots.begin()?1U:0U];
        const auto row=[&](std::string_view id)->const storage::ConfigInstalledSlot& {
            const auto found=std::ranges::find(context->slots,id,&storage::ConfigInstalledSlot::slot);
            need(found!=context->slots.end(),"COW installed trust missing committed row");
            return *found;
        };
        need(!installed_target||installed_target->slot==other.slot,"COW installed target slot mismatch");
        auto selected=development::resolve_installed_slot_archive(bootstrap,row(boot_slot),update::InstallationRole::current,operation);
        auto retained=development::resolve_installed_slot_archive(bootstrap,installed_target?*installed_target:row(other.slot),
            update::InstallationRole::fallback,operation);
        need(selected&&retained,"COW installed slot reference unavailable");
        current=std::move(*selected);fallback=std::move(*retained);
    }
    auto current_release=development::verify_retained_slot_archive(trust,current.stage_root,current.identity,operation,access).release;
    auto fallback_release=development::verify_retained_slot_archive(trust,fallback.stage_root,fallback.identity,operation,access).release;
    need(current_release&&fallback_release,"branch writer installed archive signatures");
    need(bootstrap.check(operation)==native::ReleaseFilesError::none,"COW installed trust changed");
    return {std::move(current.files),std::move(fallback.files),std::move(current_release),std::move(fallback_release)};
}

inline std::unique_ptr<platform::DurableFiles> open_files(const std::filesystem::path& directory) {
    auto opened = native::open_existing_durable_files(directory);
    need(opened.files != nullptr, "branch writer existing Root owner");
    return std::move(opened.files);
}

struct HeldJob {
    std::unique_ptr<update::RootConfigPublisher> publisher;
    std::shared_ptr<const update::RootConfigReservation> reservation;
    std::unique_ptr<update::RootJobRecordStore> records;
    std::shared_ptr<update::RootJobRecordSession> session;
    std::optional<std::filesystem::path> checkpoint_root;
    std::optional<std::filesystem::path> health_window_root;
    rauc_journal_slots::Retained::HealthRoots retained_health_windows;
};

struct JobStorage {
    std::unique_ptr<update::RootConfigPublisher> publisher;
    std::unique_ptr<update::RootJobRecordStore> records;
    std::string metadata_id,record_id;
    std::size_t generic_count{};
    std::optional<std::filesystem::path> checkpoint_root;
    std::optional<std::filesystem::path> health_window_root;
    rauc_journal_slots::Retained::HealthRoots retained_health_windows;
};

struct RecordSettings {
    std::filesystem::path root;
    std::string reservation_id;
    std::size_t generic_count;
    std::optional<std::filesystem::path> checkpoint_root;
    std::optional<std::filesystem::path> health_window_root;
    rauc_journal_slots::Retained::HealthRoots retained_health_windows;
    std::optional<std::filesystem::path> abandonment_root;
};
inline RecordSettings record_settings(const Json& records) {
    const auto optional_path = [&](std::string_view name) -> std::optional<std::filesystem::path> {
        if (!records.contains(name)) { return {}; }
        return development::root_branch_path(records.at(name));
    };
    auto checkpoint = optional_path("lineage_checkpoint");
    auto window = optional_path("health_window_root");
    auto abandonment = optional_path("abandonment_root");
    const auto root = development::root_branch_path(records.at("root"));
    const bool has_history=records.contains("retained_health_windows");
    need(records.size() == 3U + unsigned(checkpoint.has_value()) + unsigned(window.has_value()) + unsigned(has_history)+
        unsigned(abandonment.has_value()) && (!window || (*window != root && window != checkpoint))&&
        (!abandonment||(*abandonment!=root&&abandonment!=checkpoint&&abandonment!=window)), "Root record settings roots and fields");
    auto id=records.at("reservation_id").get<std::string>();
    need(record::hex(id,32),"Root record reservation identity");
    rauc_journal_slots::Retained::HealthRoots retained;
    if(has_history){
        const auto& rows=records.at("retained_health_windows");
        need(rows.is_object()&&!rows.empty()&&rows.size()<=4,"Root retained health window map");
        std::set<std::filesystem::path> roots{root};
        if(window){roots.insert(*window);}
        if(checkpoint){roots.insert(*checkpoint);}
        if(abandonment){roots.insert(*abandonment);}
        for(const auto& [key,value]:rows.items()){
            auto path=development::root_branch_path(value);
            need(record::hex(key,32)&&key!=id&&roots.insert(path).second,"Root retained health window binding");
            retained.emplace(key,std::move(path));
        }
    }
    return {root,std::move(id),development::root_branch_number<std::size_t>(records.at("generic_count")),
        std::move(checkpoint),std::move(window),std::move(retained),std::move(abandonment)};
}

inline JobStorage open_job_storage(const Json& config) {
    using development::root_branch_path;
    const auto& metadata = config.at("metadata");
    record::exact(metadata, {"context_root", "selection_root", "jobs_root", "reservation_id"});
    auto records=record_settings(config.at("records"));
    const auto metadata_id=metadata.at("reservation_id").get<std::string>();
    need(record::hex(metadata_id,32),"Root metadata reservation identity");
    const auto context_path=root_branch_path(metadata.at("context_root"));
    const auto selection_path=root_branch_path(metadata.at("selection_root"));
    const auto jobs_path=root_branch_path(metadata.at("jobs_root"));
    std::shared_ptr<storage::BranchAbandonmentIndex> abandonment;
    // The same protected policy must opt in across both Root stores. No
    // creation or capability advertisement happens during this open.
    if(records.abandonment_root){
        need(*records.abandonment_root!=context_path&&*records.abandonment_root!=selection_path&&
            *records.abandonment_root!=jobs_path,"Root abandonment owner root aliases metadata");
        abandonment=std::make_shared<storage::BranchAbandonmentIndex>(open_files(*records.abandonment_root));
    }
    auto context = open_files(context_path);
    auto selection = open_files(selection_path);
    auto publisher = std::make_unique<update::RootConfigPublisher>(std::move(context), std::move(selection),
        open_files(jobs_path),64U*1024U,abandonment);
    auto record_store = std::make_unique<update::RootJobRecordStore>(open_files(records.root),4,64U*1024U,abandonment);
    return {std::move(publisher),std::move(record_store),metadata_id,std::move(records.reservation_id),records.generic_count,
        std::move(records.checkpoint_root),std::move(records.health_window_root),std::move(records.retained_health_windows)};
}

inline bool matches_checkpoint_metadata(const rauc_lineage_checkpoint::Verified& checkpoint,
        const update::RootConfigPublicationResult& metadata, const update::RootConfigJobObservation* recovering = nullptr) {
    using Phase = update::RootConfigPublicationPhase;
    if (!metadata.context || !metadata.selection) { return false; }
    if (metadata.phase == Phase::complete) { return checkpoint.matches_metadata(*metadata.context, *metadata.selection); }
    if (metadata.phase != Phase::incomplete || !recovering || recovering->phase != update::RootConfigJobPhase::context_published) {
        return false;
    }
    const auto& request = recovering->request;
    const auto& selections = metadata.selection->selections();
    if (metadata.context->revision <= 1 || metadata.context->revision - 1 != request.context_revision ||
        selections.revision != request.selection_revision || request.source_slot == request.target.slot ||
        request.target.install_generation <= checkpoint.generation) { return false; }
    if (std::ranges::find(selections.slots, request.source_slot, &storage::ConfigBranchSlotSelection::slot) == selections.slots.end()) {
        return false;
    }
    const auto prior = std::ranges::find(selections.slots, request.target.slot, &storage::ConfigBranchSlotSelection::slot);
    if (prior == selections.slots.end() || prior->install_generation >= request.target.install_generation ||
        prior->reset_epoch != request.target.reset_epoch || prior->reset_generation != request.target.reset_generation) {
        return false;
    }
    auto previous = *metadata.context;
    const auto target = std::ranges::find(previous.slots, request.target.slot, &storage::ConfigInstalledSlot::slot);
    if (target == previous.slots.end() || !rauc_lineage_checkpoint::Verified::agrees(*target, request.target)) { return false; }
    *target = {prior->slot, prior->release_sha256, prior->install_generation, prior->install_operation_id, prior->job_id};
    previous.revision = request.context_revision;
    return checkpoint.matches_metadata(previous, *metadata.selection);
}

inline std::shared_ptr<const rauc_lineage_checkpoint::Reader> open_job_checkpoint(
        const std::optional<std::filesystem::path>& path, update::RootConfigPublisher& publisher,
        const update::UpdateWindow& operation, storage::FileOperation work, std::string_view recovery_job = {}) {
    if (!path) { return {}; }
    auto reader = std::make_shared<rauc_lineage_checkpoint::Reader>(*path, operation);
    if (const auto& checkpoint = reader->checkpoint()) {
        const auto metadata = publisher.inspect(work, update::RootMetadataRead::read_only);
        std::optional<update::RootConfigJobObservation> recovering;
        if (metadata.phase == update::RootConfigPublicationPhase::incomplete && !recovery_job.empty()) {
            recovering = publisher.read_job_state(recovery_job, work);
        }
        need(matches_checkpoint_metadata(*checkpoint, metadata, recovering ? &*recovering : nullptr),
            "lineage checkpoint does not match Root metadata");
    }
    reader->check(operation);
    return reader;
}

inline update::RootJobRecordRequest fixed_health_request(const JobStorage& storage, const native::NorBootPolicy& nor,
                                                         const update::RootConfigPublicationRequest& request) {
    const auto& target = request.target;
    need(target.job_id && target.install_operation_id,"fixed-health reservation job identity");
    update::RootJobRecordScope job{storage.record_id, *target.job_id, *target.install_operation_id,
        bootname(nor, request.source_slot), bootname(nor, target.slot), target.release_sha256,
        target.reset_epoch, target.install_generation, target.reset_generation};
    using Slots = rauc_journal_slots::Publisher;
    return Slots::request(std::move(job),storage.generic_count,Slots::Profile::fixed_health);
}

inline void require_plan_binding(const storage::ConfigBranchForkPlan& plan, const storage::ConfigBranchSlotSelection& target) {
    const auto canonical=storage::encode_config_branch_plan(plan);
    need(canonical && target.prepared && target.prepared->operation_id==plan.operation_id &&
        target.prepared->plan_sha256==record::sha(*canonical) && target.branch_id==plan.target_branch_id &&
        storage::config_branch_target_version(plan,plan.expected_source.binding_id)==target.initial_version &&
        target.job_id && *target.job_id == plan.job_id && target.install_operation_id && target.release_sha256 == plan.target_release_sha256,
        "branch writer reserved candidate lineage");
}

inline HeldJob reopen_job(const Json& config, const native::NorBootPolicy& nor, const storage::ConfigBranchForkPlan& plan,
                         const update::UpdateWindow& operation, SteadyClock::time_point deadline) {
    auto job = open_job_storage(config);
    storage::FileOperation work;
    work.deadline = deadline;
    work.admitted = [](const void* raw) noexcept { return static_cast<const update::UpdateWindow*>(raw)->live(); };
    work.admission_context = &operation;
    auto reserved = job.publisher->open_job(job.metadata_id, work);
    need(reserved.reservation != nullptr, "branch writer committed metadata reservation");
    const auto& request = reserved.reservation->request();
    require_plan_binding(plan, request.target);
    auto held = job.records->open(fixed_health_request(job,nor,request),work);
    need(held.session != nullptr, "branch writer committed fixed-health reservation");
    return {std::move(job.publisher), std::move(reserved.reservation), std::move(job.records), std::move(held.session),
        std::move(job.checkpoint_root),std::move(job.health_window_root),std::move(job.retained_health_windows)};
}

inline ipc::manager_config::ClientOptions manager_options(const Json& manager) {
    using development::root_branch_path;
    ipc::manager_config::ClientOptions options;
    options.directory = root_branch_path(manager.at("directory"));
    options.secret_key = root_branch_path(manager.at("secret_key"));
    options.public_key = root_branch_path(manager.at("public_key"));
    options.server_key = root_branch_path(manager.at("server_key"));
    return options;
}

inline auto manager_readers(const Json& manager) {
    using development::root_branch_path;
    record::exact(manager, {"directory", "secret_key", "public_key", "server_key", "prepared_secret_key", "prepared_public_key"});
    auto source = manager_options(manager);
    auto prepared = source;
    prepared.secret_key = root_branch_path(manager.at("prepared_secret_key"));
    prepared.public_key = root_branch_path(manager.at("prepared_public_key"));
    need(source.secret_key != prepared.secret_key && source.public_key != prepared.public_key, "branch distinct Manager readers");
    return std::pair{std::move(prepared), std::move(source)};
}

inline const char* state_name(update::RootBranchCommandState state) {
    using State = update::RootBranchCommandState;
    switch (state) {
        case State::not_sent: return "not_sent";
        case State::rejected: return "rejected";
        case State::indeterminate: return "indeterminate";
        case State::observed: return "observed";
    }
    throw std::invalid_argument("branch writer command state");
}

inline int run(std::string_view filename,bool fallback_release=false) {
    using development::root_branch_number;
    using development::root_branch_path;
    need(!::getuid() && !::getgid() && !::geteuid() && !::getegid(), "branch writer Root identity");
    const auto mount_namespace = rauc_config_slot_mount::enter_for_policy(filename);
    Clock clock;
    const auto start = clock.now();
    need(start.has_value(), "branch writer clock");
    constexpr auto preflight = 30s;
    constexpr auto preflight_ms = std::chrono::duration_cast<std::chrono::milliseconds>(preflight).count();
    const update::UpdateWindow operation{clock, *start, start->monotonic_ms + preflight_ms, 5, {}};
    const auto deadline = SteadyClock::now() + preflight;
    const auto pinned = pin_policy(root_branch_path(Json(filename)), operation);
    const auto config = read_policy(pinned->bytes(),
        fallback_release?"sbk.edge.rauc-config-fallback-release":"sbk.edge.rauc-config-branch-writer",
        {"format", "version", "scope", "broker", "installed_trust", "candidate", "metadata", "records", "manager"},
        fallback_release?"confirmation":"",1,"prepare_manager_startup");
    const auto& channel = config.at("broker");
    const auto peer = manager_peer(channel,true);
    auto fd = broker_socket(root_branch_number<int>(channel.at("descriptor")));

    const auto& scope = config.at("scope");
    record::exact(scope, {"operation", "operation_id", "trace_id", "actor_id", "registry_id", "registry_revision",
        "reset_epoch", "reset_generation", "active_branch_id", "active_version", "plan_path"});
    auto binding = development::read_root_branch_scope(scope, operation);
    const bool releasing=binding.scope.action==update::RootBranchWrite::release_source;
    const bool preparing=binding.scope.action==update::RootBranchWrite::prepare||binding.scope.action==update::RootBranchWrite::recover;
    const auto fence_path=record_settings(config.at("records")).abandonment_root;
    const bool register_target=preparing&&fence_path.has_value();
    need(config.contains("prepare_manager_startup")==register_target&&channel.contains("prepare_descriptor")==register_target,
        "B8 prepare private channel scope");
    Fd prepare_socket;
    if(register_target){
        const auto descriptor=root_branch_number<int>(channel.at("prepare_descriptor"));
        need(descriptor!=fd.get(),"B8 prepare channel alias");
        prepare_socket=broker_socket(descriptor);
    }
    std::optional<ReleaseConfirmation> confirmation;
    if(fallback_release){
        need(releasing&&binding.scope.active_branch_id==binding.scope.plan.source_branch_id&&
             binding.scope.active_version==binding.scope.plan.expected_source,"fallback release requires the held source version");
        const auto& handoff=config.at("confirmation");
        record::exact(handoff,{"boot","generation","operation"});
        confirmation=ReleaseConfirmation{handoff.at("boot").get<std::string>(),handoff.at("operation").get<std::string>(),
            root_branch_number<std::uint32_t>(handoff.at("generation"))};
        need(record::hex(confirmation->boot,32)&&record::hex(confirmation->operation,32)&&confirmation->generation,
             "fallback release health handoff scope");
    }else if(releasing){
        need(binding.scope.active_branch_id==binding.scope.plan.target_branch_id,"target release requires the target branch");
    }
    const auto candidate = development::parse_installed_request(config.at("candidate").get<std::string>());
    need(candidate.has_value() && hs(candidate->job) == binding.scope.plan.job_id, "branch writer candidate job");
    const auto trust = development::load_installed_bootstrap(root_branch_path(config.at("installed_trust")), operation);
    need(trust.bootstrap != nullptr, "branch writer installed trust");
    const auto& archives = trust.bootstrap->settings();
    std::shared_ptr<const native::SignatureVerifiedRelease> signed_candidate;
    if(!archives.slots||!releasing){
        signed_candidate=authenticate_archive(archives,archives.candidate_stage,*candidate,operation);
        need(hs(signed_candidate->document().sha256())==binding.scope.plan.target_release_sha256,"branch writer candidate manifest");
    }
    std::optional<AuthenticatedInstalledArchives> authenticated;
    if(!archives.slots){authenticated=authenticate_installed_archives(*trust.bootstrap,nullptr,{},operation);}
    const auto nor = load_policy("/etc/sbk-boot-source.json");
    Fd journal,owner;
    const auto lock_owner=[&]{
        journal=Fd(::open("/state/nor-guard",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
        need(journal.get()>=0,"branch writer protected journal");
        const auto stamp=root_reader_source::stat(journal.get());
        need(stamp.st_uid==0&&stamp.st_gid==0&&(stamp.st_mode&07777)==0700,"branch writer journal owner");
        owner=owner_lease(journal.get(),true);
    };
    std::optional<ReleaseReadback> release;
    const auto release_started=SteadyClock::now();
    if(releasing){
        lock_owner();
        release_timing("measure_enter",release_started,operation);
        release=ReleaseProofIssuer::measure(nor,operation);
        release_timing("measure_complete",release_started,operation);
    }

    // The supervisor can now start Manager with its own pinned current archive.
    // Wait until Manager has dropped privileges and released the metadata locks.
    std::cout << Json{{"event", "config_branch_writer_ready"}, {"production_admission", false}}.dump() << '\n' << std::flush;
    if(channel.contains("preflight_ready")){
        need(update::accept_root_job_preflight(fd.get(),peer,deadline,operation.stop)==update::RootJobBrokerError::none,
            "branch writer Manager bootstrap preflight");
    }else{wait_manager(fd.get(), operation);}
    if(!releasing){lock_owner();}
    auto job = reopen_job(config, nor, binding.scope.plan, operation, deadline);

    const auto& manager = config.at("manager");
    record::exact(manager, {"directory", "secret_key", "public_key", "server_key"});
    update::SourceMaintenanceClient client(manager_options(manager));
    const auto sector = environment();
    const auto boot = native::capture_linux_nor_boot(nor, operation);
    need(boot.boot != nullptr && pinned->check(operation) == native::ReleaseFilesError::none &&
        binding.plan->check(operation) == native::ReleaseFilesError::none &&
        trust.bootstrap->check(operation) == native::ReleaseFilesError::none, "branch writer native proof changed");
    const auto inactive = rauc_config_slot_mount::open(archives, nor, *boot.boot, operation, mount_namespace.get());
    if(!authenticated){
        const storage::FileOperation work{deadline,operation.stop};
        const auto metadata=job.publisher->inspect(work,update::RootMetadataRead::read_only);
        authenticated=authenticate_installed_archives(*trust.bootstrap,metadata.context.get(),boot.boot->facts().current_slot,operation);
    }
    if(!signed_candidate){
        const auto& target=job.reservation->request().target;
        signed_candidate=boot.boot->facts().current_slot==target.slot?authenticated->current:authenticated->fallback;
        need(signed_candidate->artifact()->identity()==*candidate&&hs(signed_candidate->document().sha256())==target.release_sha256,
            "branch writer retained candidate manifest");
    }

    std::shared_ptr<const PreparedReleaseProof> prepared_release;
    const auto publisher=std::shared_ptr<update::RootConfigPublisher>(std::move(job.publisher));
    std::shared_ptr<const native::PinnedConfiguration> prepare_startup;
    std::optional<PreparedTarget> prepare_target;
    if(register_target){
        prepare_startup=pin_policy(root_branch_path(config.at("prepare_manager_startup")),operation);
        const auto startup=root_reader_source::json(prepare_startup->bytes());
        const auto& settings=startup.at("config_branches");
        need(!startup.contains("root_writer")&&!startup.contains("root_install")&&!startup.contains("root_activation")&&
            (startup.at("schema_version")==1||startup.at("schema_version")==2)&&
            settings.at("install_context_root")==config.at("metadata").at("context_root")&&
            settings.at("selection_root")==config.at("metadata").at("selection_root")&&
            root_branch_path(settings.at("abandonment_root"))==*fence_path&&
            root_branch_number<uid_t>(settings.at("uid"))==peer.uid&&root_branch_number<gid_t>(settings.at("gid"))==peer.gid,
            "B8 prepare Manager startup scope");
        prepare_target.emplace(root_branch_path(settings.at("registry_root")),root_branch_path(settings.at("branches_root")),
            peer,binding.scope);
    }
    std::optional<update::RootConfigPublicationResult> release_metadata;
    if(release){
        release_timing("prepare_enter",release_started,operation);
        need(!job.health_window_root || archives.slots, "source release health window requires installed trust v2");
        const auto checkpoint = open_job_checkpoint(job.checkpoint_root,*publisher,operation,{deadline,operation.stop});
        const auto history=rauc_journal_slots::Retained::open(*job.records,job.session->request().scope.reservation_id,
            journal.get(),owner.get(),{deadline,operation.stop},0,0,checkpoint,job.retained_health_windows);
        prepared_release=ReleaseProofIssuer::prepare(journal.get(),owner.get(),std::move(*release),job.session,
            hs(signed_candidate->artifact()->identity().sha256),operation,history,std::move(confirmation),0,0,job.health_window_root,true);
        if(job.health_window_root){
            release_metadata=publisher->inspect({deadline,operation.stop},update::RootMetadataRead::read_only);
            need(release_metadata->phase==update::RootConfigPublicationPhase::complete&&release_metadata->context&&
                release_metadata->selection&&release_metadata->reservation==job.reservation,"rolling source release metadata pin");
        }
        release_timing("prepare_complete",release_started,operation);
    }
    // Slow journal preparation must not age the 500ms installed/boot proofs
    // or consume Manager's conservative request/reply lease budget.
    const auto installed=authenticated->verify(operation);
    need(installed.pair!=nullptr,"branch writer actual installed pair");
    const bool deferred_ready=channel.contains("preflight_ready")&&releasing&&job.health_window_root;
    if(channel.contains("preflight_ready")&&!deferred_ready){
        need(update::complete_root_job_preflight(fd.get(),peer,deadline,operation.stop)==update::RootJobBrokerError::none,
            "branch writer Manager preflight completion");
    }
    const auto measured_boot=reobserve_boot(nor,*boot.boot,sector,operation);
    if(releasing){release_timing("pair_and_boot_ready",release_started,operation,
        measured_boot->valid_until_ms(),installed.pair->valid_until_ms());}
    std::function<bool(const update::UpdateWindow&)> check_rolling_inputs;
    if(release_metadata){
        check_rolling_inputs=[publisher,expected=std::move(*release_metadata),pinned,plan=binding.plan,trust=trust.bootstrap,
                pair=installed.pair](const update::UpdateWindow& live){
            const auto started=SteadyClock::now();
            const auto failure=[&](const char* phase,native::ReleaseFilesError code=native::ReleaseFilesError::none){
                release_timing(phase,started,live,0,pair->valid_until_ms(),static_cast<unsigned>(code));
                return false;
            };
            const auto remain=live.sample();
            if(!remain){return failure("inputs_window");}
            const storage::FileOperation work{SteadyClock::now()+std::chrono::milliseconds(live.deadline_ms-remain->monotonic_ms),live.stop,
                [](const void* raw) noexcept{return static_cast<const update::UpdateWindow*>(raw)->live();},&live};
            const auto actual=publisher->inspect(work,update::RootMetadataRead::read_only);
            if(actual.phase!=update::RootConfigPublicationPhase::complete||actual.reservation!=expected.reservation||
                !actual.context||*actual.context!=*expected.context||!actual.selection||actual.selection->sha256()!=expected.selection->sha256()){
                return failure("inputs_metadata");
            }
            if(const auto code=pinned->check(live);code!=native::ReleaseFilesError::none){return failure("inputs_policy",code);}
            if(const auto code=plan->check(live);code!=native::ReleaseFilesError::none){return failure("inputs_plan",code);}
            if(const auto code=trust->check(live);code!=native::ReleaseFilesError::none){return failure("inputs_trust",code);}
            if(const auto code=pair->check(live);code!=native::ReleaseFilesError::none){return failure("inputs_signed_pair",code);}
            return live.live()||failure("inputs_final_window");
        };
    }
    const auto confirmed=prepared_release?ReleaseProofIssuer::issue(std::move(prepared_release),job.reservation,
        measured_boot,nor,operation,std::move(check_rolling_inputs),releasing):std::shared_ptr<const update::RootBranchReleaseProof>{};
    if(releasing){release_timing("broker_enter",release_started,operation,
        measured_boot->valid_until_ms(),installed.pair->valid_until_ms());}
    const auto boot_until=releasing ? measured_boot->valid_until_ms() : 0;
    const auto pair_until=releasing ? installed.pair->valid_until_ms() : 0;
    const auto result=[&]()->update::RootBranchCommandResult{
        update::RootBranchReaders readers{measured_boot,installed.pair,std::move(signed_candidate),std::move(confirmed)};
        if(!prepare_target){
            return update::execute_root_branch_write(fd.get(),peer,*publisher,std::move(job.reservation),std::move(job.session),
                std::move(binding.scope),std::move(readers),client,operation,
                deferred_ready?update::RootBranchPreflight::release_ready_pending:update::RootBranchPreflight::none);
        }
        const auto index=publisher->abandonment_index();
        need(bool(index),"B8 prepare missing Root fence");
        const auto issued=update::issue_root_branch_write_lease(fd.get(),peer,*publisher,std::move(job.reservation),std::move(job.session),
            std::move(binding.scope),std::move(readers),operation);
        if(!issued.lease){return {update::RootBranchCommandState::not_sent,update::BranchActivationError::unavailable,issued.error};}
        bool durable=false;
        std::jthread recorder([&](std::stop_token stop){
            const storage::FileOperation work{issued.lease->deadline(),stop,[](const void* value) noexcept {
                return static_cast<const update::RootJobBrokerLease*>(value)->valid();
            },issued.lease.get()};
            durable=prepare_target->exchange(prepare_socket.get(),*index,work,[&]{
                return operation.live()&&!stop.stop_requested()&&environment()==sector&&
                    prepare_startup->check(operation)==native::ReleaseFilesError::none&&
                    pinned->check(operation)==native::ReleaseFilesError::none&&binding.plan->check(operation)==native::ReleaseFilesError::none;
            });
        });
        const auto observed=client.dispatch(*issued.lease,operation);
        recorder.request_stop();
        recorder.join();
        if(observed.state==update::RootBranchCommandState::observed&&!durable){
            return {update::RootBranchCommandState::indeterminate,update::BranchActivationError::conflict};
        }
        return observed;
    }();
    if(releasing){release_timing("dispatch_return",release_started,operation,boot_until,pair_until);}
    std::cout << Json{{"event", "config_branch_writer_result"}, {"state", state_name(result.state)},
        {"error", static_cast<unsigned>(result.error)}, {"broker_error", static_cast<unsigned>(result.broker_error)},
        {"registry_revision", result.registry_revision},
        {"production_admission", false}}.dump() << '\n' << std::flush;
    return result.state == update::RootBranchCommandState::observed ? 0 : 1;
}
} // namespace sbk::edge::rauc_config_branch_writer
