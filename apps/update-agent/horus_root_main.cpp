#include "lab_clock.hpp"
#include "rauc_config_abandonment_worker.hpp"
#include "rauc_config_reservation.hpp"
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/update/config_branch_activation.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/update/development/horus_root_pipeline.hpp>
#include <sbk_edge/update/development/horus_recovery_identity.hpp>
#include <sbk_edge/update/development/root_branch_policy.hpp>

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <iostream>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::update;
using namespace sbk::edge::update::development;
using namespace std::chrono_literals;
namespace native = platform::linux;
namespace b8 = rauc_config_branch_abandonment;
namespace registry_source = rauc_config_registry_retention;
namespace branch_writer = rauc_config_branch_writer;
using Json = nlohmann::json;

const std::filesystem::path configuration{"/etc/sbk-edge/horus-ota"};
constexpr std::uint64_t root_floor_bytes = 64U * 1024U;
constexpr auto work_limit = 30s;
constexpr auto after_boot_limit = 60s;
#ifdef SBK_EDGE_HORUS_RECOVERY_KEY_SHA256
constexpr std::string_view recovery_key_pin = SBK_EDGE_HORUS_RECOVERY_KEY_SHA256;
#else
constexpr std::string_view recovery_key_pin{};
#endif
constexpr gid_t manager_ipc_group = 1101;

class LinuxClock final : public UpdateClock {
public:
    std::optional<ClockPair> now() const noexcept override {
        return sample_lab_clock([](clockid_t id, timespec* value) noexcept { return ::clock_gettime(id, value); });
    }
};

void require(bool condition, const char* detail) {
    if (!condition) { throw std::runtime_error(detail); }
}

class WebRuntimeHold final {
public:
    WebRuntimeHold(int channel, std::uint32_t pid) : channel_(channel), pid_(static_cast<pid_t>(pid)),
        runtime_(static_cast<int>(::syscall(SYS_pidfd_open, pid_, 0))) {
        const int enabled = 1;
        int type{};
        socklen_t type_size = sizeof(type);
        require(channel >= 3 && runtime_.get() >= 0 &&
            ::getsockopt(channel, SOL_SOCKET, SO_TYPE, &type, &type_size) == 0 && type == SOCK_SEQPACKET &&
            ::fcntl(channel, F_SETFD, FD_CLOEXEC) == 0 &&
            ::setsockopt(channel, SOL_SOCKET, SO_PASSCRED, &enabled, sizeof(enabled)) == 0 &&
            ::send(channel, "H", 1, MSG_NOSIGNAL | MSG_DONTWAIT) == 1, "web_runtime_maintenance_channel");
        pollfd response{channel_, POLLIN, 0};
        require(::poll(&response, 1, 2000) == 1 && response.revents == POLLIN, "web_runtime_maintenance_timeout");
        char reply{};
        iovec body{&reply, 1};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(ucred))]{};
        msghdr message{};
        message.msg_iov = &body;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        require(::recvmsg(channel_, &message, MSG_DONTWAIT) == 1 && reply == 'Q' &&
            !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "web_runtime_maintenance_reply");
        const auto credentials = CMSG_FIRSTHDR(&message);
        require(credentials && credentials->cmsg_level == SOL_SOCKET && credentials->cmsg_type == SCM_CREDENTIALS &&
            credentials->cmsg_len == CMSG_LEN(sizeof(ucred)), "web_runtime_maintenance_peer");
        ucred peer{};
        std::memcpy(&peer, CMSG_DATA(credentials), sizeof(peer));
        require(peer.pid == pid_ && peer.uid == 1102 && live(), "web_runtime_maintenance_scope");
        std::cout << R"({"event":"horus_runtime_maintenance","state":"quiesced"})" << '\n' << std::flush;
    }
    [[nodiscard]] bool live() const {
        pollfd probes[]{{runtime_.get(), POLLIN, 0}, {channel_, POLLERR | POLLHUP, 0}};
        return ::poll(probes, 2, 0) == 0;
    }
private:
    int channel_;
    pid_t pid_;
    boot_effect_lab::Fd runtime_;
};

native::EmmcBootPartition partition(const Json& value) {
    return {root_branch_number<std::uint32_t>(value.at("number")),
        root_branch_number<std::uint64_t>(value.at("start_sector")), root_branch_number<std::uint64_t>(value.at("sectors"))};
}

HorusStoragePolicy read_media(const UpdateWindow& window) {
    const auto pinned = native::read_pinned_configuration({configuration, "media.json", 0}, window);
    if (!pinned.configuration) {
        throw std::runtime_error("media_policy_unavailable_" + std::to_string(static_cast<unsigned>(pinned.error)));
    }
    const auto value = Json::parse(pinned.configuration->bytes());
    const auto& boot = value.at("boot_policy");
    const auto& volumes = value.at("volumes");
    require(boot.at("backend") == "horus-emmc-misc-v1" && boot.at("slots").is_array() &&
        boot.at("slots").size() == 2, "media_policy_format");
    const auto slot = [&](std::size_t index) {
        const auto& row = boot.at("slots").at(index);
        return native::EmmcSlotLayout{row.at("id").get<std::string>(), partition(row.at("fit")), partition(row.at("rootfs"))};
    };
    const auto volume = [&](const char* name) {
        const auto& row = volumes.at(name);
        return native::EmmcStorageVolume{partition(row.at("partition")), root_branch_path(row.at("mount"))};
    };
    HorusStoragePolicy result{{partition(boot.at("misc")), {slot(0), slot(1)}}, volume("ota_stage"), volume("ota_archive"),
        volumes.at("ota_archive").at("partuuid").get<std::string>()};
    require(result.stage.mount == "/run/horus/ota/stage" && result.archive.mount == "/run/horus/ota/archive" &&
        native::valid_emmc_boot_policy(result.boot) &&
        pinned.configuration->check(window) == native::ReleaseFilesError::none, "media_policy_scope");
    return result;
}

std::shared_ptr<RootJobRecordSession> current_records(RootJobRecordStore& records, const storage::ConfigInstalledSlot& row,
    storage::FileOperation operation) {
    RootJobRecordRequest request;
    {
        const auto inventory = records.open_retained({}, operation);
        require(inventory.ok(), "record_inventory");
        const auto matches = [&](const auto& item) {
            const auto& scope = item->request().scope;
            return scope.job_id == row.job_id && scope.installation_operation == row.operation_id &&
                scope.release_sha256 == row.release_sha256 && scope.generation == row.generation;
        };
        const auto found = std::ranges::find_if(inventory.sessions, matches);
        require(found != inventory.sessions.end() && std::ranges::count_if(inventory.sessions, matches) == 1, "record_scope");
        request = (*found)->request();
    }
    return records.open(request, operation, RootJobRecordSpace::reserved_only).session;
}

class RootOwnerLocked final : public std::runtime_error {
public:
    RootOwnerLocked() : std::runtime_error("root_owner_unavailable") {}
};

std::unique_ptr<platform::DurableFiles> open_owner(const native::EmmcArchiveIdentity& archive, std::string_view name) {
    auto owner = native::open_emmc_archive_owner(archive, name);
    if (owner.error == platform::FileError::locked) { throw RootOwnerLocked{}; }
    require(owner.ok(), "root_owner_unavailable");
    return std::move(owner.files);
}

native::EmmcArchiveIdentity archive_identity(const HorusStoragePolicy& policy, const native::ObservedLinuxBoot& boot,
    const UpdateWindow& window) {
    auto identity = native::capture_emmc_archive_identity(boot, policy.archive, policy.archive_uuid, window);
    require(identity.has_value(), "archive_identity");
    return std::move(*identity);
}

struct RootOwners {
    RootOwners(const HorusStoragePolicy& policy, const native::ObservedLinuxBoot& boot, const UpdateWindow& window)
        : RootOwners(archive_identity(policy, boot, window)) {}

    explicit RootOwners(const native::EmmcArchiveIdentity& archive)
        : index(std::make_shared<storage::BranchAbandonmentIndex>(open_owner(archive, "abandonment"))),
          metadata(open_owner(archive, "install-context"), open_owner(archive, "selection"),
              open_owner(archive, "metadata-jobs"), root_floor_bytes, index),
          records(open_owner(archive, "root-records"), 4, root_floor_bytes, index) {}

    std::shared_ptr<storage::BranchAbandonmentIndex> index;
    RootConfigPublisher metadata;
    RootJobRecordStore records;
};

struct CommittedJob {
    std::shared_ptr<const RootConfigReservation> reservation;
    std::shared_ptr<RootJobRecordSession> session;
};

struct StagedJob {
    PinnedRootBranchPlan plan;
    native::ArtifactIdentity artifact;
    std::string metadata_id, record_id, installation_operation;
    std::uint64_t generation;
    std::shared_ptr<const native::PinnedConfiguration> policy;
};

int report_plan_source(const HorusStoragePolicy& policy, const native::LinuxBootFacts& boot, const UpdateWindow& window,
    storage::FileOperation operation) {
    require(boot.emmc && !boot.emmc->selection.trial && !boot.emmc->state.remaining_trials, "plan_requires_stable_boot");
    const auto selection = native::read_pinned_configuration({policy.archive.mount / "selection", "selection.json", 0}, window).configuration;
    const auto hardware = native::read_pinned_configuration({configuration, "hardware.json", 0}, window).configuration;
    const auto settings = native::read_pinned_configuration({configuration, "manager-update.json", 0}, window).configuration;
    require(selection && hardware && settings, "plan_source_inputs");
    const auto selected = storage::parse_config_branch_selections(selection->bytes()).document;
    const auto profile = config::HardwareConfigLoader{}.load_profile_text(hardware->bytes());
    require(selected && profile.valid(), "plan_source_profiles");
    const auto& rows = selected->selections().slots;
    const auto active = std::ranges::find(rows, boot.current_slot, &storage::ConfigBranchSlotSelection::slot);
    const auto hash = decode_health_plan_digest(profile.profile->sha256());
    require(rows.size() == 2 && active != rows.end() && hash, "plan_source_selection");
    ManagerCatalogClient client(branch_writer::manager_options(Json::parse(settings->bytes()).at("catalog")), *hash, {false, false, true});
    const auto deadline = std::min(operation.deadline, std::chrono::steady_clock::now() + 4s);
    CatalogReadResult received;
    do {
        // Keep the CURVE session while retrying. Each snapshot still has the
        // Catalog client's original freshness limit.
        received = client.capture(deadline, operation.stop);
        if (received.failure != CatalogReadFailure::expired && received.failure != CatalogReadFailure::unavailable &&
            received.failure != CatalogReadFailure::progress) { break; }
        std::this_thread::sleep_for(75ms);
    } while (window.live() && std::chrono::steady_clock::now() < deadline);
    if (!received.catalog) {
        std::cerr << Json{{"event", "horus_ota_plan_catalog_unavailable"}, {"failure", catalog_failure_name(received.failure)},
            {"owner", received.source}}.dump() << '\n';
    }
    const auto& snapshot = received.catalog;
    require(snapshot && snapshot->host_boot == boot.boot, "plan_source_catalog");
    require(selection->check(window) == native::ReleaseFilesError::none && hardware->check(window) == native::ReleaseFilesError::none &&
        settings->check(window) == native::ReleaseFilesError::none, "plan_source_inputs_changed");
    const auto& source = snapshot->owners[0];
    const auto& version = source.current;
    require(source.inventory && source.inventory->binding_count == 1 && version.binding == "local" &&
        boot_effect_lab::hs(version.store) == active->initial_version.store_id &&
        boot_effect_lab::hs(version.epoch) == active->initial_version.config_epoch && version.revision >= active->initial_version.revision,
        "plan_source_version");
    for (const auto& format : source.inventory->formats) {
        require(!format.observed || (format.id != "sbk.config.reset" && format.id != "sbk.config.reset-protocol"), "plan_source_reset");
    }
    const auto generation = std::max(rows[0].install_generation, rows[1].install_generation);
    std::cout << Json{{"format", "sbk.edge.horus.plan-source.v1"}, {"slot", boot.current_slot},
        {"target_slot", rows[active == rows.begin() ? 1U : 0U].slot}, {"generation", generation + 1},
        {"registry_id", selected->selections().registry_id}, {"reset_epoch", active->reset_epoch},
        {"reset_generation", active->reset_generation}, {"branch_id", active->branch_id},
        {"expected", {{"store_id", boot_effect_lab::hs(version.store)}, {"binding_id", version.binding},
            {"config_epoch", boot_effect_lab::hs(version.epoch)}, {"revision", std::to_string(version.revision)},
            {"generation_id", boot_effect_lab::hs(version.generation)}}}, {"store_format", source.store_metadata_format},
        {"inventory_sha256", boot_effect_lab::hs(source.inventory->digest)}, {"hardware_sha256", boot_effect_lab::hs(source.hardware)},
        {"content_sha256", boot_effect_lab::hs(source.content)}}.dump() << '\n';
    return 0;
}

Json staged_marker(const StagedJob& job) {
    return {{"format", "sbk.edge.cow-staged-job.v1"}, {"job", job.plan.plan.job_id},
        {"bundle_sha256", boot_effect_lab::hs(job.artifact.sha256)}, {"bundle_bytes", job.artifact.bytes},
        {"plan_sha256", boot_effect_record::sha(job.plan.input->bytes())}, {"phase", "installing"}};
}

std::shared_ptr<const native::PinnedConfiguration> pin_install_marker(const HorusStoragePolicy& policy,
    const StagedJob& job, const UpdateWindow& window) {
    auto marker = native::read_pinned_configuration({policy.stage.mount, "candidate.ota-job", 0}, window).configuration;
    require(marker && Json::parse(marker->bytes()) == staged_marker(job), "install_stage_admission_changed");
    return marker;
}

StagedJob staged_job(const HorusStoragePolicy& policy, const UpdateWindow& window) {
    const auto directory = policy.stage.mount / "control";
    auto config = native::read_pinned_configuration({directory, "install-request.json", 0}, window).configuration;
    require(config != nullptr, "install_request_unavailable");
    const auto input = Json::parse(config->bytes());
    require(input.is_object() && input.size() == 6 && input.at("format") == "sbk.edge.horus.install-request.v1",
        "install_request_format");
    const auto identity = parse_installed_request(input.at("candidate").get<std::string>());
    auto plan = read_root_branch_plan((directory / "install-plan.json").string(), window);
    require(identity && boot_effect_lab::hs(identity->job) == plan.plan.job_id, "install_request_scope");
    return {std::move(plan), *identity, input.at("metadata_id"), input.at("record_id"), input.at("installation_operation"),
        root_branch_number<std::uint64_t>(input.at("generation")), std::move(config)};
}

RootJobRecordRequest job_records(const StagedJob& staged, const RootConfigPublicationRequest& request,
    const native::LinuxBootFacts& boot) {
    require(boot.emmc.has_value(), "job_boot_media");
    const auto& row = request.target;
    RootJobRecordRequest records{{staged.record_id, staged.plan.plan.job_id, staged.installation_operation,
        boot.current_bootname, std::string(native::emmc_boot_name(native::emmc_other_slot(boot.emmc->selection.slot))),
        row.release_sha256, row.reset_epoch, row.install_generation, row.reset_generation}, {}};
    for (const auto key : {horus_emmc_install_intent, horus_emmc_install_receipt, horus_emmc_arm_intent, horus_emmc_arm_receipt,
                          horus_emmc_confirm_intent, horus_emmc_confirm_receipt, horus_emmc_last_good, horus_emmc_source_released}) {
        records.records.push_back({std::string(key), 4096});
    }
    return records;
}

void remount_slot(const native::LinuxBootFacts& boot, bool mount, storage::FileOperation operation) {
    require(boot.emmc && !boot.emmc->selection.trial, "mount_requires_stable_boot");
    char program[] = "systemctl";
    char start[] = "start";
    char stop[] = "stop";
    char slot_a[] = "run-horus-ota-slot\\x2da.mount";
    char slot_b[] = "run-horus-ota-slot\\x2db.mount";
    char* argv[]{program, mount ? start : stop,
        boot.emmc->selection.slot == native::EmmcBootSlot::a ? slot_b : slot_a, nullptr};
    char path[] = "PATH=/usr/bin:/usr/sbin";
    char locale[] = "LC_ALL=C";
    char* environment[]{path, locale, nullptr};
    boot_effect_lab::Child process;
    require(!::posix_spawn(&process.pid, "/usr/bin/systemctl", nullptr, nullptr, argv, environment) &&
        process.join(operation.deadline) == 0, mount ? "inactive_mount_failed" : "inactive_unmount_failed");
}

class PreparedManager final {
public:
    PreparedManager(const StagedJob& job, const RootConfigReservation& reservation, Identity boot,
        const Json& config, const UpdateWindow& window, storage::FileOperation work)
        : job_(job), reservation_(reservation), boot_(boot), window_(window), work_(work),
          prepared_(branch_writer::manager_options(config.at("prepared"))),
          source_(branch_writer::manager_options(config.at("source"))) {}

    bool check() {
        const auto& request = reservation_.request();
        const auto& target = request.target;
        if (!target.prepared || job_.policy->check(window_) != native::ReleaseFilesError::none ||
            job_.plan.input->check(window_) != native::ReleaseFilesError::none) { return false; }
        const auto transient = [](BranchActivationError error) {
            return error == BranchActivationError::expired || error == BranchActivationError::unavailable;
        };
        const auto failure = [](const char* phase, BranchActivationError error, std::string_view stage = {}) {
            std::cerr << Json{{"event", "horus_ota_manager_proof_rejected"}, {"phase", phase},
                {"error", error}, {"stage", stage}}.dump() << '\n';
            return false;
        };
        BranchActivationError last = BranchActivationError::expired;
        std::string_view stage;
        for (unsigned attempt = 0; attempt < 3 && window_.live(); ++attempt) {
            // Allow negotiation and registry readback to use the existing
            // Manager query budget. The returned observations keep their own
            // freshness limit and must both be live at the decision point.
            const auto deadline = std::min(work_.deadline, std::chrono::steady_clock::now() + 2s);
            PreparedBranchCapture prepared;
            std::jthread read_prepared([&] { prepared = prepared_.capture(job_.plan.plan, deadline, work_.stop); });
            const auto source = source_.capture(job_.plan.plan, deadline, work_.stop);
            read_prepared.join();
            if (!prepared.observation && !transient(prepared.error)) { return failure("prepared", prepared.error, prepared.stage); }
            if (!source.observation && !transient(source.error)) { return failure("source", source.error, source.stage); }
            if (!prepared.observation || !source.observation) {
                last = prepared.observation ? source.error : prepared.error;
                stage = prepared.observation ? source.stage : prepared.stage;
                continue;
            }
            if (prepared.observation->boot() != boot_ || source.observation->boot() != boot_) {
                return failure("boot", BranchActivationError::conflict);
            }
            if (!prepared.observation->valid() || !source.observation->valid()) {
                last = BranchActivationError::expired;
                stage = "observation";
                continue;
            }
            const auto& p = prepared.observation->reply();
            const auto& s = source.observation->reply();
            const bool matches = p.record && s.maintenance && p.producer == s.producer && p.plan_sha256 == s.plan_sha256 &&
                p.plan_sha256 && boot_effect_lab::hs(*p.plan_sha256) == target.prepared->plan_sha256 &&
                p.record->trace == s.maintenance->trace && p.record->reset_epoch == s.maintenance->reset_epoch &&
                boot_effect_lab::hs(p.record->reset_epoch) == target.reset_epoch &&
                p.record->reset_generation == target.reset_generation && s.maintenance->reset_generation == target.reset_generation;
            return matches ? window_.live() : failure("binding", BranchActivationError::conflict);
        }
        return failure("availability", last, stage);
    }

private:
    const StagedJob& job_;
    const RootConfigReservation& reservation_;
    Identity boot_;
    const UpdateWindow& window_;
    storage::FileOperation work_;
    PreparedBranchClient prepared_;
    SourceMaintenanceClient source_;
};

std::uint32_t observed_schema(const ipc::manager_config::ConfigCatalog& catalog, std::string_view id) {
    const auto document = std::ranges::find(catalog.documents, id, &ipc::manager_config::CatalogDocumentSchema::schema_id);
    require(document != catalog.documents.end(), "required_data_schema_unavailable");
    const auto& text = document->schema_version;
    std::uint32_t schema{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), schema);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && schema, "invalid_data_schema");
    return schema;
}

ReleaseTarget install_target(const InstalledBootstrap& trust, const native::LinuxBootFacts& boot,
    const native::ReleaseFilesPolicy& running_files, std::shared_ptr<const native::SignatureVerifiedRelease> signed_running,
    const RootConfigReservation& reservation,
    const storage::ConfigBranchForkPlan& plan, const Json& manager, const UpdateWindow& window,
    storage::FileOperation operation, std::uint32_t* runtime_pid = nullptr) {
    const auto hardware = native::read_pinned_configuration({configuration, "hardware.json", 0}, window).configuration;
    require(hardware && signed_running, "install_platform_evidence");
    const auto profile = config::HardwareConfigLoader{}.load_profile_text(hardware->bytes());
    require(profile.valid() && profile.profile->inventory().environment == domain::Environment::lab &&
        profile.profile->inventory().board.update_platform_id == "horus-r1-ota-bench", "install_hardware_profile");
    const auto hash = decode_health_plan_digest(profile.profile->sha256());
    require(hash.has_value(), "install_hardware_digest");
    ManagerCatalogClient catalog(branch_writer::manager_options(manager.at("catalog")), *hash, {true, true, true});
    CatalogReadResult observed;
    // Connector publishes archive observations periodically. Capture fresh
    // catalog data across more than one publication interval when it is absent.
    const auto catalog_deadline = std::min(operation.deadline, std::chrono::steady_clock::now() + 3s);
    for (unsigned attempt = 0; attempt < 8 && window.live() && std::chrono::steady_clock::now() < catalog_deadline; ++attempt) {
        observed = catalog.capture(catalog_deadline, operation.stop);
        if (observed.failure != CatalogReadFailure::expired && observed.failure != CatalogReadFailure::unavailable) { break; }
        std::this_thread::sleep_for(120ms);
    }
    const auto& data = observed.catalog;
    if (!data) {
        throw std::runtime_error("install_manager_catalog_" + std::string(catalog_failure_name(observed.failure)) +
            (observed.source.empty() ? std::string{} : "_" + std::string(observed.source)));
    }
    const auto running = native::verify_release_files(running_files, std::move(signed_running), window);
    const auto system = native::capture_linux_system(window).system;
    const auto platform = native::load_platform_deployment(trust.settings().platform, window).platform;
    require(running.files && system && platform && system->facts().boot == boot.boot, "install_platform_evidence");
    const auto& policy = platform->document().settings();
    const auto& installed = running.files->release()->document().manifest();
    require(system->facts().abi == policy.requirements.abi && system->facts().libc == policy.requirements.libc &&
        system->facts().memory.total_kib >= policy.minimum_memtotal_kib && policy.requirements.compatible == "sbk.edge.horus-r1.ota-bench" &&
        installed.platform.layout == policy.requirements.layout && installed.platform.compatible == policy.requirements.compatible,
        "install_platform_incompatible");
    const StartupFilePaths startup{"/run/horus/ota/supervisor/install-startup", {"manager.json", "runtime.json", "connector.json"},
        SupervisorPublicationPath{"/run/horus/ota/supervisor", "status.json"}};
    const auto& prepared = reservation.request().target.prepared;
    require(prepared.has_value(), "install_prepared_reference");
    const auto plan_hash = decode_health_plan_digest(prepared->plan_sha256);
    require(plan_hash.has_value(), "install_prepared_hash");
    const auto publication = capture_supervised_startup(startup, system, window, plan_hash);
    require(publication.view && publication.view->match_current(*running.files, window) == native::ReleaseFilesError::none,
        "install_supervisor_evidence");
    if (runtime_pid) {
        const auto& services = publication.view->startup().services;
        const auto runtime = std::ranges::find(services, "runtime", &StartupServiceSource::component);
        require(runtime != services.end() && runtime->pid > 1, "web_runtime_maintenance_process");
        *runtime_pid = runtime->pid;
    }
    const auto context = publication.view->startup().context;
    require(context.hardware == *hash, "install_supervisor_hardware");
    // The client enforces its capture deadline. Rebind the resulting DTO to
    // the fresh Supervisor context and installed processes below.
    require(data->host_boot == boot.boot && data->archive && data->time_policy &&
        platform->check(window) == native::ReleaseFilesError::none && hardware->check(window) == native::ReleaseFilesError::none,
        "install_manager_data_evidence");
    const auto& site = data->owners[0].current;
    const auto& polling = data->owners[1].current;
    const auto& time = data->time_policy->current;
    const auto target_site = storage::config_branch_target_version(plan, site.binding);
    require(target_site && !storage::config_branch_target_version(plan, polling.binding), "install_target_config_versions");
    const auto timing = Json::array({"sbk.edge.time-policy.v1", boot_effect_lab::hs(time.store), boot_effect_lab::hs(time.epoch),
        boot_effect_lab::hs(time.generation), time.revision});
    const auto configuration_digest = [&](const Json& values) { return decode_health_plan_digest(boot_effect_record::sha(values.dump())); };
    const auto source_config = configuration_digest(Json::array({"sbk.edge.ota-service-config.v1",
        boot_effect_lab::hs(site.epoch), boot_effect_lab::hs(site.generation), site.revision,
        boot_effect_lab::hs(polling.epoch), boot_effect_lab::hs(polling.generation), polling.revision, timing}));
    const auto trial_config = configuration_digest(Json::array({"sbk.edge.ota-service-config.v1",
        target_site->config_epoch, target_site->generation_id, target_site->revision,
        boot_effect_lab::hs(polling.epoch), boot_effect_lab::hs(polling.generation), polling.revision, timing}));
    require(source_config == context.config && trial_config, "install_supervisor_config");
    ReleaseTarget target;
    target.platform = policy.requirements;
    target.current_release = target.fallback_release = installed.release_id;
    target.minimum_version = installed.version;
    target.current_security_version = target.fallback_security_version = installed.security_version;
    target.security_floor = policy.security_floor;
    const auto& inventory = profile.profile->inventory();
    target.hardware_schema = inventory.schema_version;
    target.hardware = context.hardware;
    target.config = *trial_config;
    target.data = context.data;
    if (!inventory.rs485_ports.empty()) { target.hardware_capabilities.push_back("io.rs485"); }
    if (!inventory.ethernet_ports.empty()) { target.hardware_capabilities.push_back("net.ethernet"); }
    target.required_components = policy.components;
    target.required_services = policy.health_services;
    for (const auto& service : publication.view->startup().services) { target.available_health_services.push_back(service.component); }
    target.minimum_probation_ms = 5000;
    target.maximum_deadline_ms = 120000;
    target.maximum_health_age_ms = 2000;
    target.maximum_health_gap_ms = 1500;
    target.maximum_suspend_ms = 5;
    for (const auto& owner : policy.data_owners) {
        const auto item = std::ranges::find(installed.owners, owner, &ReleaseDataOwner::id);
        require(item != installed.owners.end(), "active_release_owner_missing");
        std::uint32_t schema{};
        Digest generation = context.data;
        if (owner == "manager.site" || owner == "manager.polling" || owner == "manager.time-policy") {
            const auto& source = owner == "manager.site" ? data->owners[0] :
                (owner == "manager.polling" ? data->owners[1] : *data->time_policy);
            schema = observed_schema(source, item->schema_id);
            generation = source.content;
        } else if (owner == "connector.archive") {
            schema = data->archive->data_schema;
        } else if (owner == "update.state" && item->schema_id == "sbk.edge.update-state") {
            schema = 1;
        }
        require(schema != 0, "data_owner_schema_unavailable");
        target.owners.push_back({owner, item->schema_id, schema, item->write_schema, item->read, generation});
    }
    return target;
}

void check_compact_candidate(const InstalledBootstrap& trust, const native::SignatureVerifiedRelease& release,
    const UpdateWindow& window) {
    if (!trust.settings().compact_horus) { return; }
    const auto target = native::load_platform_deployment(trust.settings().platform, window);
    require(target.platform != nullptr, "candidate_compact_platform");
    const auto& requirements = target.platform->document().settings();
    const auto& manifest = release.document().manifest();
    require(manifest.platform.layout == requirements.requirements.layout &&
        manifest.security_version >= requirements.security_floor &&
        target.platform->check(window) == native::ReleaseFilesError::none && trust.check(window) == native::ReleaseFilesError::none,
        "candidate_compact_layout");
}

int verify_web_candidate(const HorusStoragePolicy& policy, const InstalledBootstrap& trust,
    const native::ObservedLinuxBoot& measured, const UpdateWindow& window) {
    const auto& boot = measured.facts();
    require(trust.settings().compact_horus && boot.emmc && !boot.emmc->selection.trial &&
        !boot.emmc->state.remaining_trials, "web_candidate_requires_stable_compact_boot");
    const auto control = policy.stage.mount / "control";
    const auto request = native::read_pinned_configuration({control, "web-upload.json", 0}, window).configuration;
    require(request != nullptr, "web_candidate_request");
    const auto identity = parse_installed_request(Json::parse(request->bytes()).get<std::string>());
    require(identity && identity->bytes <= 50U * 1024U * 1024U, "web_candidate_identity");
    auto stage = native::open_artifact_staging(trust.settings().candidate_stage, trust.settings().staging, {},
        native::StagingAccess::owner);
    require(stage.store != nullptr, "candidate_stage_unavailable");
    auto artifact = stage.store->adopt_incoming(control, *identity, window);
    require(artifact.artifact != nullptr, "candidate_stage_import");
    try {
        const auto verified = native::LinuxReleaseVerifier(trust.settings().verifier).verify(artifact.artifact, window);
        require(verified.release && verified.release->horus_payloads(), "web_candidate_signature");
        check_compact_candidate(trust, *verified.release, window);
        const auto platform = native::load_platform_deployment(trust.settings().platform, window).platform;
        require(platform != nullptr, "candidate_compact_platform");
        const auto& expected = platform->document().settings().requirements;
        const auto& actual = verified.release->document().manifest().platform;
        const auto target = native::emmc_other_slot(boot.emmc->selection.slot);
        require(actual.compatible == expected.compatible && actual.abi == expected.abi &&
            actual.libc == expected.libc && actual.instruction == expected.instruction &&
            actual.bootloader_profile == expected.bootloader_profile && actual.resource_profile == expected.resource_profile &&
            verified.release->horus_payloads()->target == target, "web_candidate_platform");
        // Signature and verity measurement can outlive the boot observation's
        // freshness budget. Rebind to the same live media and boot journal.
        const auto fresh = capture_horus_storage(policy, trust.settings(), window);
        require(request->check(window) == native::ReleaseFilesError::none &&
            fresh && fresh->facts().boot == boot.boot && fresh->facts().root_serial == boot.root_serial &&
            fresh->facts().emmc && fresh->facts().emmc->journal_sha256 == boot.emmc->journal_sha256 &&
            fresh->facts().emmc->selection == boot.emmc->selection && fresh->facts().emmc->misc == boot.emmc->misc &&
            fresh->facts().emmc->rootfs == boot.emmc->rootfs, "web_candidate_changed");
        std::cout << Json{{"event", "horus_ota_web_verified"}, {"job", boot_effect_lab::hs(identity->job)},
            {"manifest", boot_effect_lab::hs(verified.release->document().sha256())},
            {"target", native::emmc_boot_name(target)}}.dump() << '\n';
        return 0;
    } catch (...) {
        artifact.artifact.reset();
        require(stage.store->discard(*identity, window) == native::StagingError::none, "web_candidate_discard");
        throw;
    }
}

void receive_staged(const HorusStoragePolicy& policy, const InstalledBootstrap& trust, const StagedJob& job,
    const UpdateWindow& window) {
    auto opened = native::open_artifact_staging(trust.settings().candidate_stage, trust.settings().staging, {},
        native::StagingAccess::owner);
    require(opened.store != nullptr, "candidate_stage_unavailable");
    auto artifact = opened.store->acquire(job.artifact, window);
    if (artifact.error == native::StagingError::missing) {
        if (trust.settings().compact_horus) {
            artifact = opened.store->adopt_incoming(policy.stage.mount / "control", job.artifact, window);
        } else {
            const auto path = policy.stage.mount / "control/incoming.raucb";
            boot_effect_lab::Fd file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
            struct stat info{};
            require(file.get() >= 0 && !::fstat(file.get(), &info) && S_ISREG(info.st_mode) && info.st_uid == 0 &&
                info.st_nlink == 1 && !(info.st_mode & 0077U), "candidate_input_unprotected");
            require(opened.store->recover(window) == native::StagingError::none, "candidate_stage_recovery");
            artifact = opened.store->import_file(file.get(), job.artifact, window);
        }
    }
    require(artifact.artifact != nullptr, "candidate_stage_import");
    const auto verified = native::LinuxReleaseVerifier(trust.settings().verifier).verify(artifact.artifact, window);
    require(verified.release && verified.release->horus_payloads() &&
        boot_effect_lab::hs(verified.release->document().sha256()) == job.plan.plan.target_release_sha256,
        "candidate_stage_signature");
    check_compact_candidate(trust, *verified.release, window);
}

storage::ConfigInstalledSlot requested_slot(const RootConfigReservation& reservation) {
    const auto& row = reservation.request().target;
    return {row.slot, row.release_sha256, row.install_generation, row.install_operation_id, row.job_id};
}

Json source_released(const StagedJob& job, const native::LinuxBootFacts& boot) {
    return {{"format", "sbk.edge.horus.source-released.v1"}, {"stage", staged_marker(job)},
        {"installation_operation", job.installation_operation}, {"cid", boot.root_serial}, {"running_slot", boot.current_slot},
        {"stable_generation", boot.emmc->state.stable.generation}, {"misc_sha256", boot_effect_lab::hs(boot.emmc->journal_sha256)}};
}

void finish_released_stage(const HorusStoragePolicy& policy, const InstalledBootstrap& trust, const StagedJob& job,
    const native::ObservedLinuxBoot& boot, RootJobRecordSession& records, const UpdateWindow& window, storage::FileOperation operation) {
    const auto marker = pin_install_marker(policy, job, window);
    const auto stored = records.read(horus_emmc_source_released, operation);
    require(stored.ok() && stored.state == RootJobRecordState::complete_bytes &&
        stored.payload == source_released(job, boot.facts()).dump(), "source_release_receipt");
    auto staging = native::open_artifact_staging(trust.settings().candidate_stage, trust.settings().staging, {},
        native::StagingAccess::owner);
    require(staging.store && marker->check(window) == native::ReleaseFilesError::none &&
        boot.check(window) == native::ReleaseFilesError::none, "source_release_stage");
    require(staging.store->recover(window) == native::StagingError::none, "source_release_stage_recovery");
    const auto ready = staging.store->ready_status(job.artifact, window);
    require(ready == native::StagingError::missing || (ready == native::StagingError::none &&
        staging.store->discard(job.artifact, window) == native::StagingError::none), "source_release_stage_discard");
}

int staged_operation(std::string_view command, const HorusStoragePolicy& policy, const InstalledBootstrap& trust,
    const native::ObservedLinuxBoot& measured, const UpdateWindow& window, storage::FileOperation operation, int web_channel) {
    const auto job = staged_job(policy, window);
    const auto& boot = measured.facts();
    require(boot.emmc && !boot.emmc->selection.trial && boot.emmc->state.remaining_trials == 0, "staging_requires_stable_boot");
    if (command == "stage-candidate") {
        receive_staged(policy, trust, job, window);
        std::cout << Json{{"event", "horus_ota_staged"}, {"job", job.plan.plan.job_id}}.dump() << '\n';
        return 0;
    }

    RootOwners owners(policy, measured, window);
    if (command == "reserve-install") {
        const auto selected = owners.metadata.inspect(operation, RootMetadataRead::read_only);
        require(job.generation <= UINT32_MAX && selected.context, "reservation_generation");
        const auto target_boot = native::emmc_other_slot(boot.emmc->selection.slot);
        const auto index = target_boot == native::EmmcBootSlot::a ? 0U : 1U;
        auto request = rauc_config_reservation::publication_request(selected, job.plan.plan, boot.current_slot,
            policy.boot.slots[index].id, static_cast<std::uint32_t>(job.generation));
        request.target.install_operation_id = job.installation_operation;
        const auto& settings = trust.settings();
        const auto candidate = branch_writer::authenticate_archive(settings, settings.candidate_stage,
            job.artifact, window, native::StagingAccess::inspect);
        require(candidate->horus_payloads() && candidate->horus_payloads()->target == target_boot &&
            boot_effect_lab::hs(candidate->document().sha256()) == request.target.release_sha256,
            "reservation_signed_target");
        check_compact_candidate(trust, *candidate, window);
        const auto archives = branch_writer::authenticate_installed_archives(trust, selected.context.get(),
            boot.current_slot, window, nullptr, native::StagingAccess::inspect).verify(window);
        require(archives.pair != nullptr, "reservation_installed_pair");
        for (const auto* release : {&archives.pair->current(), &archives.pair->fallback()}) {
            const auto slot = release->config_branch_slot_reader(window);
            if (!slot.device) {
                throw std::runtime_error("reservation_slot_reader_" + std::to_string(static_cast<unsigned>(slot.error)));
            }
            const auto capabilities = release->check_config_branch_reader(window, true, true);
            if (capabilities != native::ReleaseFilesError::none) {
                throw std::runtime_error("reservation_reader_capabilities_" + std::to_string(static_cast<unsigned>(capabilities)));
            }
            const auto fresh = native::capture_linux_emmc_boot(policy.boot, window);
            require(fresh.boot && fresh.boot->facts().boot == boot.boot && fresh.boot->facts().emmc &&
                fresh.boot->facts().emmc->journal_sha256 == boot.emmc->journal_sha256 &&
                fresh.boot->check_slot_device(release->reference().reference().slot, *slot.device, window) ==
                    native::ReleaseFilesError::none, "reservation_reader_device");
        }
        if (settings.compact_horus) {
            const auto& current = archives.pair->current();
            const auto& fallback = archives.pair->fallback();
            const bool running_a = boot.current_bootname == "A";
            const auto pair = native::measure_emmc_retained_pair(policy.boot, *(running_a ? current : fallback).release(),
                *(running_a ? fallback : current).release(), window);
            require(pair.media && pair.media->facts().boot == boot.boot &&
                pair.media->facts().misc_sha256 == boot.emmc->journal_sha256, "reservation_slot_payloads");
        }
        const auto space = owners.records.probe_reservation(job.record_id, operation);
        const bool existing = space.error == RootJobRecordError::conflict;
        require(existing || space.ok(), "reservation_records_capacity");
        const auto scope = job_records(job, request, boot);
        auto session = existing ? owners.records.open(scope, operation).session : nullptr;
        require(!existing || session, "reservation_record_replay_conflict");
        const auto reservation = owners.metadata.reserve_job(job.metadata_id, request, operation).reservation;
        require(reservation && !reservation->metadata_complete(), "reservation_metadata");
        if (!session) { session = owners.records.create(scope, operation).session; }
        require(session != nullptr && session->check(operation).ok(), "reservation_records");
        std::cout << Json{{"event", "horus_ota_reserved"}, {"job", job.plan.plan.job_id},
            {"metadata_id", job.metadata_id}, {"record_id", job.record_id}}.dump() << '\n';
        return 0;
    }

    const auto reservation = owners.metadata.open_job(job.metadata_id, operation).reservation;
    require(reservation != nullptr, "install_reservation_unavailable");
    const auto& request = reservation->request();
    const auto& target = request.target;
    require(target.prepared && target.prepared->operation_id == job.plan.plan.operation_id &&
        target.job_id == job.plan.plan.job_id && target.install_operation_id == job.installation_operation &&
        target.release_sha256 == job.plan.plan.target_release_sha256 && target.install_generation == job.generation,
        "install_reservation_mismatch");
    if (command == "finish-released-stage") {
        const auto session = current_records(owners.records, requested_slot(*reservation), operation);
        require(reservation->metadata_complete() && session && session->request().scope.reservation_id == job.record_id,
            "source_release_scope");
        finish_released_stage(policy, trust, job, measured, *session, window, operation);
        return 0;
    }
    require(request.source_slot == boot.current_slot, "install_source_slot");
    auto session = owners.records.open(job_records(job, request, boot), operation, RootJobRecordSpace::reserved_only).session;
    const auto settings = native::read_pinned_configuration({configuration, "manager-update.json", 0}, window).configuration;
    require(session && settings, "install_manager_settings");
    const auto manager = Json::parse(settings->bytes());
    PreparedManager prepared(job, *reservation, boot.boot, manager, window, operation);
    const auto manager_ready = [&] { return settings->check(window) == native::ReleaseFilesError::none && prepared.check(); };
    require(manager_ready(), "install_manager_unprepared");
    if (command == "install-prepared") {
        const auto marker = pin_install_marker(policy, job, window);
        const auto selected = owners.metadata.inspect(operation, RootMetadataRead::read_only);
        require(selected.context != nullptr, "install_context");
        const auto installed = std::ranges::find(selected.context->slots, boot.current_slot, &storage::ConfigInstalledSlot::slot);
        require(installed != selected.context->slots.end(), "active_slot_archive");
        const auto archive = resolve_installed_slot_archive(trust, *installed, InstallationRole::current, window);
        require(archive.has_value(), "active_slot_reference");
        const auto authenticated = verify_retained_slot_archive(trust.settings(), archive->stage_root, archive->identity, window).release;
        const auto running = native::verify_release_files(archive->files, authenticated, window);
        require(running.files != nullptr, "active_slot_reader");
        const auto reader = running.files->config_branch_slot_reader(window);
        const auto fresh = native::capture_linux_emmc_boot(policy.boot, window);
        require(reader.device && fresh.boot && fresh.boot->facts().boot == boot.boot &&
            fresh.boot->check_slot_device(boot.current_slot, *reader.device, window) == native::ReleaseFilesError::none,
            "active_slot_device");
        const auto web = native::read_pinned_configuration({policy.stage.mount / "control", "web-upload.json", 0}, window);
        const bool web_job = web.configuration != nullptr;
        require(web_job == (web_channel >= 3), "web_runtime_maintenance_missing");
        if (web_job) {
            require(parse_installed_request(Json::parse(web.configuration->bytes()).get<std::string>()) == job.artifact,
                "web_runtime_maintenance_job");
        }
        std::uint32_t runtime_pid{};
        const auto compatibility = install_target(trust, boot, archive->files, authenticated, *reservation, job.plan.plan,
            manager, window, operation, web_job ? &runtime_pid : nullptr);
        std::optional<WebRuntimeHold> held;
        const auto maintenance = [&] {
            if (!web_job) { return true; }
            if (!held) { held.emplace(web_channel, runtime_pid); }
            return held->live();
        };
        remount_slot(boot, false, operation);
        const auto installed_result = install_horus_staged_job(policy, trust, job.artifact, compatibility,
            *reservation, *session, [&] {
                return marker->check(window) == native::ReleaseFilesError::none && manager_ready();
            }, window, maintenance);
        remount_slot(boot, true, operation);
        if (installed_result.install.phase != HorusRootInstallPhase::installed &&
            installed_result.install.phase != HorusRootInstallPhase::receipt_recorded) {
            std::cerr << Json{{"event", "horus_ota_install_incomplete"}, {"media_error", installed_result.install.media_error},
                {"signature_error", installed_result.signature}, {"storage_error", installed_result.storage},
                {"journal_error", installed_result.install.journal_error}}.dump() << '\n';
            return 1;
        }
    } else {
        remount_slot(boot, true, operation);
    }
    require(publish_horus_installed_reference(policy, trust, job.artifact, owners.metadata, *reservation, *session,
        manager_ready, window), "install_reference_publication_incomplete");
    std::cout << Json{{"event", "horus_ota_installed"}, {"job", job.plan.plan.job_id}, {"slot", target.slot}}.dump() << '\n';
    return 0;
}

int write_manager_branch(const std::filesystem::path& input, const HorusStoragePolicy& policy,
    const InstalledBootstrap& trust, const UpdateWindow& window, storage::FileOperation operation) {
    require(input.parent_path().parent_path() == "/run/horus/ota" && input.lexically_normal() == input, "writer_policy_path");
    const auto file = branch_writer::pin_policy(input, window);
    const auto config = Json::parse(file->bytes());
    const auto job = staged_job(policy, window);
    auto binding = read_root_branch_scope(config.at("scope"), window);
    const bool preparing = binding.scope.action == RootBranchWrite::prepare || binding.scope.action == RootBranchWrite::recover;
    const bool releasing = binding.scope.action == RootBranchWrite::release_source;
    require(binding.scope.plan == job.plan.plan &&
        (preparing || releasing || binding.scope.action == RootBranchWrite::hold_source), "writer_scope");
    const auto marker = releasing ? pin_install_marker(policy, job, window) : nullptr;
    const auto& channel = config.at("broker");
    const auto peer = branch_writer::manager_peer(channel, true);
    auto descriptor = branch_writer::broker_socket(root_branch_number<int>(channel.at("descriptor")));
    require(channel.contains("preflight_ready") && preparing == channel.contains("prepare_descriptor"), "writer_socket_scope");

    std::cout << Json{{"event", "config_branch_writer_ready"}, {"production_admission", false}}.dump() << '\n' << std::flush;
    require(accept_root_job_preflight(descriptor.get(), peer, operation.deadline, operation.stop) == RootJobBrokerError::none,
        "writer_manager_preflight");
    SourceMaintenanceClient client(branch_writer::manager_options(config.at("manager")));
    if (preparing) {
        // Establish the authenticated Manager connection before issuing the
        // short write lease. Dispatch still checks the hold against that lease.
        const auto until = std::min(operation.deadline, std::chrono::steady_clock::now() + 2s);
        const auto held = client.capture(binding.scope.plan, until, operation.stop);
        require(held.observation && held.observation->reply().registry_revision == binding.scope.registry_revision,
            "writer_source_hold_preflight");
    }
    auto boot = capture_horus_storage(policy, trust.settings(), window);
    require(boot && boot->facts().emmc && !boot->facts().emmc->selection.trial &&
        boot->facts().emmc->state.remaining_trials == 0, "writer_stable_emmc");
    RootOwners owners(policy, *boot, window);
    const auto reservation = owners.metadata.open_job(job.metadata_id, operation).reservation;
    require(reservation != nullptr, "writer_job_reservation");
    branch_writer::require_plan_binding(binding.scope.plan, reservation->request().target);
    auto journal = releasing ? current_records(owners.records, requested_slot(*reservation), operation) :
        owners.records.open(job_records(job, reservation->request(), boot->facts()), operation).session;
    require(journal && journal->request().scope.reservation_id == job.record_id &&
        journal->request().scope.installation_operation == job.installation_operation && journal->request().scope.generation == job.generation,
        "writer_job_records");
    const auto metadata = owners.metadata.inspect(operation, RootMetadataRead::read_only);
    require(metadata.context != nullptr, "writer_context");
    auto candidate = releasing ? nullptr : branch_writer::authenticate_archive(trust.settings(), trust.settings().candidate_stage,
        job.artifact, window, native::StagingAccess::inspect);
    const auto installed = branch_writer::authenticate_installed_archives(trust, metadata.context.get(), boot->facts().current_slot,
        window, nullptr, native::StagingAccess::inspect);

    std::optional<branch_writer::PreparedTarget> target;
    boot_effect_lab::Fd target_descriptor;
    std::shared_ptr<const native::PinnedConfiguration> manager_startup;
    if (preparing) {
        const auto target_fd = root_branch_number<int>(channel.at("prepare_descriptor"));
        require(target_fd != descriptor.get(), "writer_target_descriptor");
        target_descriptor = branch_writer::broker_socket(target_fd);
        const Json roots{{"context_root", (policy.archive.mount / "install-context").string()},
            {"selection_root", (policy.archive.mount / "selection").string()}};
        const auto manager = registry_source::startup_registry((configuration / "startup/manager.json").string(), roots, window);
        require(manager.owner == peer.uid && manager.group == peer.gid && manager.abandonment_root == policy.archive.mount / "abandonment",
            "writer_manager_owner");
        manager_startup = manager.input;
        target.emplace(manager.registry, manager.branches, peer, binding.scope);
    }
    std::shared_ptr<const native::HeldEmmcRetainedPair> stable_media;
    auto kind = RootBranchReleaseBoot::target;
    if (releasing) {
        kind = binding.scope.active_branch_id == job.plan.plan.source_branch_id ? RootBranchReleaseBoot::fallback : RootBranchReleaseBoot::target;
        candidate = kind == RootBranchReleaseBoot::target ? installed.current : installed.fallback;
        require(candidate->bundle_identity() == job.artifact, "release_archive_identity");
    }
    // Measure the payloads before issuing the short-lived installed-files
    // proof used by the Manager broker. Both steps use the same signed inputs.
    if (releasing || trust.settings().compact_horus) {
        const bool running_a = boot->facts().current_bootname == "A";
        auto pair = native::measure_emmc_retained_pair(policy.boot, *(running_a ? installed.current : installed.fallback),
            *(running_a ? installed.fallback : installed.current), window);
        require(pair.media && pair.media->facts().boot == boot->facts().boot &&
            pair.media->facts().misc_sha256 == boot->facts().emmc->journal_sha256, "writer_slot_payloads");
        if (releasing) { stable_media = std::move(pair.media); }
    }
    const auto authenticated = installed.verify(window);
    require(authenticated.pair && file->check(window) == native::ReleaseFilesError::none &&
        binding.plan->check(window) == native::ReleaseFilesError::none && trust.check(window) == native::ReleaseFilesError::none,
        "writer_signed_sources");
    if (!releasing) {
        require(complete_root_job_preflight(descriptor.get(), peer, operation.deadline, operation.stop) == RootJobBrokerError::none,
            "writer_ready_preflight");
    }
    const auto fresh = capture_horus_storage(policy, trust.settings(), window);
    require(fresh && fresh->facts().boot == boot->facts().boot && fresh->facts().emmc && boot->facts().emmc &&
        fresh->facts().emmc->journal_sha256 == boot->facts().emmc->journal_sha256, "writer_boot_changed");
    const auto unchanged = [&](const UpdateWindow& work) {
        return file->check(work) == native::ReleaseFilesError::none && binding.plan->check(work) == native::ReleaseFilesError::none &&
            job.policy->check(work) == native::ReleaseFilesError::none && marker->check(work) == native::ReleaseFilesError::none &&
            trust.check(work) == native::ReleaseFilesError::none;
    };
    const auto proof = releasing ? HorusReleaseProofIssuer::issue(reservation, journal, fresh, stable_media, candidate, kind,
        unchanged, window) : nullptr;
    require(!releasing || proof, "release_boot_proof");
    RootBranchReaders readers{fresh, authenticated.pair, candidate, proof};
    const auto run = [&]() -> RootBranchCommandResult {
        if (!target) {
            return execute_root_branch_write(descriptor.get(), peer, owners.metadata, reservation, journal,
                binding.scope, std::move(readers), client, window,
                releasing ? RootBranchPreflight::release_ready_pending : RootBranchPreflight::none);
        }
        const auto issued = issue_root_branch_write_lease(descriptor.get(), peer, owners.metadata, reservation, journal,
            binding.scope, std::move(readers), window);
        if (!issued.lease) { return {RootBranchCommandState::not_sent, BranchActivationError::unavailable, issued.error}; }
        bool durable{};
        std::jthread recorder([&](std::stop_token stop) {
            const storage::FileOperation work{issued.lease->deadline(), stop, [](const void* value) noexcept {
                return static_cast<const RootJobBrokerLease*>(value)->valid();
            }, issued.lease.get()};
            durable = target->exchange(target_descriptor.get(), *owners.index, work, [&] {
                return !stop.stop_requested() && file->check(window) == native::ReleaseFilesError::none &&
                    binding.plan->check(window) == native::ReleaseFilesError::none &&
                    manager_startup->check(window) == native::ReleaseFilesError::none &&
                    fresh->check(window) == native::ReleaseFilesError::none;
            });
        });
        const auto result = client.dispatch(*issued.lease, window);
        recorder.request_stop();
        recorder.join();
        if (result.state == RootBranchCommandState::observed && !durable) {
            return {RootBranchCommandState::indeterminate, BranchActivationError::conflict};
        }
        return result;
    };
    const auto result = run();
    if (releasing && result.state == RootBranchCommandState::observed) {
        // Retention keeps misc stable until the Manager's observed receipt is recorded.
        require(unchanged(window) && stable_media->check(window) && journal->put(horus_emmc_source_released,
            source_released(job, fresh->facts()).dump(), operation, RootJobRecordSpace::reserved_only).ok(), "source_release_durability");
    }
    std::cout << Json{{"event", "config_branch_writer_result"}, {"state", branch_writer::state_name(result.state)},
        {"error", static_cast<unsigned>(result.error)}, {"broker_error", static_cast<unsigned>(result.broker_error)},
        {"registry_revision", result.registry_revision}, {"production_admission", false}}.dump() << '\n' << std::flush;
    return result.state == RootBranchCommandState::observed ? 0 : 1;
}

CommittedJob open_committed_job(RootOwners& owners, const storage::ConfigInstalledSlot& slot,
    storage::FileOperation operation) {
    require(slot.generation != 0 && slot.job_id && slot.operation_id, "committed_job_scope");
    const auto inventory = owners.metadata.inspect_jobs(operation);
    require(inventory.outcome == storage::StoreOutcome::loaded, "metadata_inventory");
    const auto matches = [&](const auto& job) {
        return job.request && job.observed_phase == RootConfigJobPhase::committed &&
            job.request->target.slot == slot.slot && job.request->target.job_id == slot.job_id &&
            job.request->target.install_operation_id == slot.operation_id && job.request->target.install_generation == slot.generation &&
            job.request->target.release_sha256 == slot.release_sha256;
    };
    const auto metadata = std::ranges::find_if(inventory.jobs, matches);
    require(metadata != inventory.jobs.end() && std::ranges::count_if(inventory.jobs, matches) == 1, "metadata_scope");
    auto reservation = owners.metadata.open_job(metadata->reservation_id, operation).reservation;
    auto session = current_records(owners.records, slot, operation);
    require(reservation && session && reservation->metadata_complete(), "committed_job_unavailable");
    return {std::move(reservation), std::move(session)};
}

storage::ConfigInstalledSlot committed_boot_slot(RootOwners& owners, std::string_view current_slot,
    storage::FileOperation operation) {
    const auto selected = owners.metadata.inspect(operation, RootMetadataRead::read_only);
    require(selected.phase == RootConfigPublicationPhase::complete && selected.context && selected.selection,
        "committed_boot_context");
    const auto slot = std::ranges::find(selected.context->slots, current_slot, &storage::ConfigInstalledSlot::slot);
    require(slot != selected.context->slots.end(), "selected_boot_slot");
    return *slot;
}

enum class FactoryRecovery { check, arm, confirm };
constexpr std::string_view recovery_record_format = "sbk.edge.horus.factory-recovery.v1";
constexpr std::string_view recovery_arm_intent = "factory-recovery-a-arm-intent.json";
constexpr std::string_view recovery_arm_receipt = "factory-recovery-a-arm-receipt.json";
constexpr std::string_view recovery_confirm_intent = "factory-recovery-a-confirm-intent.json";
constexpr std::string_view recovery_confirm_receipt = "factory-recovery-a-confirm-receipt.json";
constexpr std::size_t recovery_record_limit = 8192;

template <class Bytes> Bytes recovery_digest(const Json& value) {
    const auto encoded = value.get<std::string>();
    Bytes result{};
    require(boot_effect_record::hex(encoded, result.size() * 2), "recovery_record_digest");
    for (std::size_t index = 0; index < result.size(); ++index) {
        unsigned byte{};
        const auto offset = encoded.data() + index * 2;
        const auto parsed = std::from_chars(offset, offset + 2, byte, 16);
        require(parsed.ec == std::errc{} && parsed.ptr == offset + 2, "recovery_record_digest");
        result[index] = static_cast<std::uint8_t>(byte);
    }
    return result;
}

Json recovery_source(const native::EmmcRetainedPair& pair) {
    Json slots = Json::array();
    for (const auto& slot : pair.slots) {
        slots.push_back({{"slot", slot.slot}, {"release", boot_effect_lab::hs(slot.release_sha256)},
            {"fit", boot_effect_lab::hs(slot.fit_partition_sha256)}, {"rootfs", boot_effect_lab::hs(slot.rootfs_partition_sha256)}});
    }
    return {{"boot", boot_effect_lab::hs(pair.boot)}, {"cid", pair.cid}, {"source_slot", pair.running_slot},
        {"generation", pair.stable_generation}, {"misc", boot_effect_lab::hs(pair.misc_sha256)}, {"slots", std::move(slots)}};
}

native::EmmcRetainedPair read_recovery_source(const Json& value) {
    const auto& slots = value.at("slots");
    require(slots.is_array() && slots.size() == 2, "recovery_record_slots");
    native::EmmcRetainedPair pair{recovery_digest<Identity>(value.at("boot")), value.at("cid"), value.at("source_slot"),
        root_branch_number<std::uint32_t>(value.at("generation")), recovery_digest<Digest>(value.at("misc")), {}, {}};
    for (std::size_t index = 0; index < pair.slots.size(); ++index) {
        const auto& slot = slots.at(index);
        pair.slots[index] = {slot.at("slot"), recovery_digest<Digest>(slot.at("release")),
            recovery_digest<Digest>(slot.at("fit")), recovery_digest<Digest>(slot.at("rootfs"))};
    }
    require(value == recovery_source(pair), "recovery_record_source");
    return pair;
}

Json recovery_effect(const native::EmmcBootEffect& effect) {
    return {{"boot", boot_effect_lab::hs(effect.boot)}, {"before", boot_effect_lab::hs(effect.before)},
        {"after", boot_effect_lab::hs(effect.after)}, {"generation", effect.generation}};
}

native::EmmcBootEffect read_recovery_effect(const Json& value) {
    const native::EmmcBootEffect effect{recovery_digest<Identity>(value.at("boot")), recovery_digest<Digest>(value.at("before")),
        recovery_digest<Digest>(value.at("after")), native::EmmcBootSlot::a, root_branch_number<std::uint32_t>(value.at("generation"))};
    require(value == recovery_effect(effect), "recovery_record_effect");
    return effect;
}

std::optional<Json> recovery_record(platform::DurableFiles& files, std::string_view name) {
    const auto read = files.read(name, recovery_record_limit);
    if (read.error == platform::FileError::missing) { return {}; }
    require(read.ok(), "recovery_record_read");
    const auto result = Json::parse(read.bytes);
    require(result.is_object() && result.at("format") == recovery_record_format && result.dump() == read.bytes,
        "recovery_record_format");
    return result;
}

bool persist_recovery_record(platform::DurableFiles& files, std::string_view name, const Json& record) {
    if (const auto existing = recovery_record(files, name)) { return *existing == record; }
    const auto bytes = record.dump();
    const auto pending = std::string(name) + ".pending";
    const auto existing = recovery_record(files, pending);
    return bytes.size() <= recovery_record_limit && (existing ? *existing == record : files.write_new(pending, bytes).ok()) &&
        files.sync_directory("").ok() && files.replace_file(pending, name).ok() && files.sync_directory("").ok();
}

boot_effect_lab::Fd recovery_staging_lock(const std::filesystem::path& stage) {
    const auto path = stage / "candidate.ota-lock";
    boot_effect_lab::Fd lock(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat held{}, named{};
    require(lock.get() >= 0 && !::flock(lock.get(), LOCK_EX | LOCK_NB) && !::fstat(lock.get(), &held) &&
        !::lstat(path.c_str(), &named) && S_ISREG(held.st_mode) && (held.st_mode & 07777U) == 0600 &&
        held.st_uid == 0 && held.st_gid == 0 && held.st_size == 0 && held.st_nlink == 1 &&
        held.st_ino == named.st_ino && held.st_dev == named.st_dev, "recovery_staging_lock");
    for (const auto* leaf : {"candidate.ota-job", "candidate/ready", "candidate/discarded", "candidate/incoming",
            "control/web-upload.json", "control/incoming.raucb", "control/.web-upload.part"}) {
        require(std::filesystem::symlink_status(stage / leaf).type() == std::filesystem::file_type::not_found,
            "recovery_staging_busy");
    }
    return lock;
}

int factory_recovery(FactoryRecovery mode, const HorusStoragePolicy& policy, const InstalledBootstrap& trust,
    const native::ObservedLinuxBoot& boot, const UpdateWindow& window, storage::FileOperation operation) {
    using native::EmmcBootSlot;
    const auto& facts = boot.facts();
    const bool confirming = mode == FactoryRecovery::confirm;
    require(trust.settings().compact_horus && facts.emmc && facts.emmc->state.stable.slot == EmmcBootSlot::b &&
        facts.emmc->selection == native::EmmcBootSelection{confirming ? EmmcBootSlot::a : EmmcBootSlot::b, confirming},
        "recovery_boot_state");
    const auto authority = HorusRecoveryIdentity::verify(recovery_key_pin, facts, window);
    require(authority.has_value(), "recovery_authority_denied");
    if (mode == FactoryRecovery::check) {
        require(!facts.emmc->state.remaining_trials, "recovery_requires_stable_b");
    }
    const StartupFilePaths paths{configuration / "startup", {"manager.json", "runtime.json", "connector.json"},
        SupervisorPublicationPath{"/run/horus/ota/supervisor", "status.json"}};
    if (confirming) {
        // Give Manager its startup leases before taking the registry or Root
        // metadata locks. The observation here does not authorize a write.
        bool started = false;
        while (window.live()) {
            const auto system = native::capture_linux_system(window);
            if (system.system && system.system->facts().boot == facts.boot &&
                capture_supervised_startup(paths, system.system, window).view) {
                started = true;
                break;
            }
            std::this_thread::sleep_for(200ms);
        }
        require(started, "recovery_startup_deadline");
    }
    const auto control_path = policy.stage.mount / "control";
    auto stage_lock = mode == FactoryRecovery::check ? boot_effect_lab::Fd{} : recovery_staging_lock(policy.stage.mount);
    auto control = mode == FactoryRecovery::check ? nullptr : native::open_durable_files(control_path).files;
    require(mode == FactoryRecovery::check || control != nullptr, "recovery_record_owner");

    const Json roots{{"context_root", (policy.archive.mount / "install-context").string()},
        {"selection_root", (policy.archive.mount / "selection").string()}};
    const auto manager = registry_source::startup_registry((configuration / "startup/manager.json").string(), roots, window);
    require(manager.abandonment_root == policy.archive.mount / "abandonment", "recovery_manager_scope");
    // The signed Manager must remain live to supply A health. A trial Root
    // pins the published registry, while Manager retains the writer lease.
    const auto registry_access = confirming ? registry_source::RegistryPin::Access::observe :
        registry_source::RegistryPin::Access::exclusive;
    const registry_source::RegistryPin registry(manager.registry, manager.owner, window, registry_access);
    require(!registry.staged_entries() && !registry.state().maintenance, "recovery_manager_busy");

    const auto observe_same_boot = [&] {
        const auto fresh = capture_horus_storage(policy, trust.settings(), window);
        require(fresh && fresh->facts().emmc, "recovery_boot_readback");
        const auto& measured = fresh->facts();
        require(measured.boot == facts.boot && measured.root_serial == facts.root_serial && measured.current_slot == facts.current_slot &&
            measured.emmc->selection == facts.emmc->selection && measured.emmc->journal_sha256 == facts.emmc->journal_sha256 &&
            measured.emmc->misc == facts.emmc->misc && measured.emmc->fit == facts.emmc->fit &&
            measured.emmc->rootfs == facts.emmc->rootfs && measured.emmc->disk_name == facts.emmc->disk_name,
            "recovery_boot_changed");
        return fresh;
    };
    RootOwners owners(policy, *observe_same_boot(), window);
    const auto metadata = owners.metadata.inspect(operation, RootMetadataRead::read_only);
    require(metadata.phase == RootConfigPublicationPhase::complete && metadata.context && metadata.selection,
        "recovery_committed_pair");
    const auto& slots = metadata.context->slots;
    const auto& selected = metadata.selection->selections().slots;
    const auto& source_id = policy.boot.slots[1].id;
    const auto& target_id = policy.boot.slots[0].id;
    const auto source = std::ranges::find(slots, source_id, &storage::ConfigInstalledSlot::slot);
    const auto target = std::ranges::find(slots, target_id, &storage::ConfigInstalledSlot::slot);
    require(slots.size() == 2 && source != slots.end() && source->generation > 0 &&
        target != slots.end() && target->generation == 0 && !target->job_id && !target->operation_id &&
        facts.current_slot == (confirming ? target_id : source_id), "recovery_factory_lineage");
    require(selected.size() == 2 && metadata.selection->selections().registry_id == registry.state().registry_id &&
        std::ranges::all_of(selected, [&](const auto& row) { return registry_source::branch_matches(registry.state(), row); }),
        "recovery_cow_binding");

    const auto archives = branch_writer::authenticate_installed_archives(trust, metadata.context.get(),
        facts.current_slot, window, nullptr, native::StagingAccess::inspect);
    const auto installed = archives.verify(window);
    require(installed.pair != nullptr, "recovery_verified_installed_pair");
    const auto reader = [&](const native::VerifiedReleaseFiles& files) {
        require(files.check_config_branch_reader(window, true, true) == native::ReleaseFilesError::none,
            "recovery_reader_capabilities");
        const auto result = files.config_branch_slot_reader(window);
        require(result.device.has_value(), "recovery_reader_device");
        return *result.device;
    };
    const auto& a_files = confirming ? installed.pair->current() : installed.pair->fallback();
    const auto& b_files = confirming ? installed.pair->fallback() : installed.pair->current();
    const std::array devices{native::BootSlotDevice{target_id, reader(a_files)}, native::BootSlotDevice{source_id, reader(b_files)}};
    // Signed archive reads may exhaust the preflight boot view.
    require(observe_same_boot()->check_slot_devices(devices, window) == native::ReleaseFilesError::none, "recovery_slot_devices");
    const auto bound = [&] {
        registry.check(window);
        const auto current = native::capture_linux_system(window);
        return current.system && authority->matches(current.system->facts(), window) &&
            manager.input->check(window) == native::ReleaseFilesError::none &&
            trust.check(window) == native::ReleaseFilesError::none && (!control || control->check_root().ok());
    };
    const auto context = storage::encode_config_install_context(*metadata.context);
    require(context.has_value(), "recovery_context_encoding");
    Json record{{"format", recovery_record_format}, {"authority", authority->manifest_sha256()}, {"registry", registry.sha256()},
        {"context", boot_effect_record::sha(*context)}, {"selection", metadata.selection->sha256()}};
    native::EmmcRetainedPair media;
    std::optional<native::EmmcBootEffect> armed;
    if (confirming || facts.emmc->state.remaining_trials) {
        const auto saved = recovery_record(*control, recovery_arm_receipt);
        require(saved && recovery_record(*control, recovery_arm_intent) == saved, "recovery_arm_readback_missing");
        media = read_recovery_source(saved->at("source"));
        require(authority->accepts(media), "recovery_authority_pair");
        armed = read_recovery_effect(saved->at("effect"));
        const auto last_good = read_horus_last_good(media, *b_files.release(), *source, owners.records, operation);
        require(last_good.has_value(), "recovery_source_last_good");
        record["last_good"] = boot_effect_record::sha(*last_good);
        record["source"] = recovery_source(media);
        record["effect"] = recovery_effect(*armed);
        require(*saved == record && bound(), "recovery_intent_changed");
        if (!confirming) {
            require(facts.boot == armed->boot && facts.emmc->state.remaining_trials == 2 &&
                facts.emmc->journal_sha256 == armed->after, "recovery_arm_readback_changed");
            std::cout << Json{{"event", "horus_ota_recovery_a_armed"}, {"generation", armed->generation}}.dump() << '\n';
            return 0;
        }
    } else {
        const auto retained = native::measure_emmc_retained_pair(policy.boot, *a_files.release(), *b_files.release(), window);
        require(retained.media && retained.media->facts().boot == facts.boot &&
            retained.media->facts().misc_sha256 == facts.emmc->journal_sha256, "recovery_retained_media");
        media = retained.media->facts();
        require(authority->accepts(media), "recovery_authority_pair");
        const auto last_good = read_horus_last_good(media, *b_files.release(), *source, owners.records, operation);
        require(last_good && retained.media->check(window) && bound(), "recovery_source_last_good");
        record["last_good"] = boot_effect_record::sha(*last_good);
        record["source"] = recovery_source(media);
        if (mode == FactoryRecovery::check) {
            record["event"] = "horus_ota_recovery_source_checked";
            std::cout << record.dump() << '\n';
            return 0;
        }
        require(!recovery_record(*control, recovery_arm_receipt) && !recovery_record(*control, recovery_confirm_intent),
            "recovery_already_recorded");
    }

    std::unique_ptr<HorusSupervisorHealth> health;
    const auto healthy = [&] {
        const auto reject = [&] { health.reset(); return false; };
        const auto now = window.sample();
        const auto system = native::capture_linux_system(window);
        if (!now || !system.system || system.system->facts().boot != facts.boot) { return reject(); }
        const auto candidate = native::verify_release_files(archives.current_files, archives.current, window);
        if (!candidate.files) { return reject(); }
        const auto report = capture_supervised_startup(paths, system.system, window);
        if (!report.view) { return reject(); }
        if (!health) {
            const auto& context = report.view->startup().context;
            const TrialBinding binding{archives.current->bundle_identity().job, facts.boot, archives.current->document().sha256(),
                context.hardware, context.config, context.data, 2U - facts.emmc->state.remaining_trials, facts.current_slot};
            health = std::make_unique<HorusSupervisorHealth>(binding, archives.current->document(), *now);
        }
        return health->observe_recovery(policy.boot, paths, *candidate.files, *authority, registry.state().source,
            window).decision == TrialDecision::eligible;
    };
    if (confirming) {
        bool ready = false;
        while (window.live() && !(ready = healthy())) { std::this_thread::sleep_for(200ms); }
        require(ready, "recovery_health_deadline");
        record["arm"] = record.at("effect");
        record.erase("effect");
    }

    const auto intent = confirming ? recovery_confirm_intent : recovery_arm_intent;
    const auto receipt = confirming ? recovery_confirm_receipt : recovery_arm_receipt;
    const auto outcome = native::change_emmc_factory_recovery(policy.boot, *a_files.release(), *b_files.release(), media, armed,
        [&] { return bound() && (!confirming || healthy()); }, [&](const auto& effect) {
            record["effect"] = recovery_effect(effect);
            return persist_recovery_record(*control, intent, record);
        }, window);
    if (!outcome.readback) {
        std::cerr << Json{{"event", "horus_ota_recovery_a_denied"}, {"media_error", outcome.error},
            {"effect_possible", outcome.effect_possible}}.dump() << '\n';
        return 1;
    }
    require(persist_recovery_record(*control, receipt, record), "recovery_receipt_persist");
    std::cout << Json{{"event", confirming ? "horus_ota_recovery_a_confirmed" : "horus_ota_recovery_a_armed"},
        {"generation", outcome.readback->generation + (confirming ? 1U : 0U)}}.dump() << '\n';
    return 0;
}

bool is_factory_recovery_trial(const HorusStoragePolicy& policy, const native::LinuxBootFacts& boot,
    const UpdateWindow& window) {
    if (!boot.emmc || boot.emmc->selection != native::EmmcBootSelection{native::EmmcBootSlot::a, true}) { return false; }
    const auto receipt = native::read_pinned_configuration({policy.stage.mount / "control", std::string(recovery_arm_receipt), 0},
        window).configuration;
    if (!receipt) { return false; }
    const auto record = Json::parse(receipt->bytes());
    return record.at("format") == recovery_record_format &&
        record.at("effect").at("generation") == boot.emmc->state.stable.generation;
}

std::optional<HorusRootTrialResult> after_boot(const HorusStoragePolicy& policy, const InstalledBootstrap& trust,
    const native::ObservedLinuxBoot& boot, const UpdateWindow& window, storage::FileOperation operation) {
    require(boot.facts().emmc.has_value(), "selected_boot_slot");
    const bool trial = boot.facts().emmc->selection.trial;
    const auto& current_slot = boot.facts().current_slot;
    const StartupFilePaths startup{configuration / "startup", {"manager.json", "runtime.json", "connector.json"},
        SupervisorPublicationPath{"/run/horus/ota/supervisor", "status.json"}};
    const auto archive_scope = archive_identity(policy, boot, window);
    std::optional<RootOwners> owners;
    if (trial) {
        // Manager needs the same exclusive metadata locks for its startup handoff.
        // Wait for the current boot's services without owning those locks.
        while (window.live()) {
            const auto system = native::capture_linux_system(window);
            if (system.system && system.system->facts().boot == boot.facts().boot &&
                capture_supervised_startup(startup, system.system, window).view) {
                try {
                    owners.emplace(archive_scope);
                    break;
                } catch (const RootOwnerLocked&) {
                    // Manager may still be completing or repeating its handoff.
                }
            }
            std::this_thread::sleep_for(200ms);
        }
        if (!owners) { return HorusRootTrialResult{}; }
    } else {
        owners.emplace(archive_scope);
    }

    const auto slot = committed_boot_slot(*owners, current_slot, operation);
    if (slot.generation == 0 && !trial) { return std::nullopt; }

    const auto archive = resolve_installed_slot_archive(trust, slot, InstallationRole::current, window);
    require(archive.has_value(), "installed_archive_reference");
    const auto verified = verify_retained_slot_archive(trust.settings(), archive->stage_root, archive->identity, window);
    require(verified.release != nullptr, "installed_archive_signature");

    std::optional<TrialBinding> binding;
    {
        const auto [reservation, session] = open_committed_job(*owners, slot, operation);
        if (!trial) {
            const auto image = native::verify_release_files(archive->files, verified.release, window);
            require(image.files != nullptr, "stable_slot_files");
            return recover_horus_retained_confirmation(policy, trust, *image.files, *reservation, *session, window);
        }
        binding = capture_horus_trial_binding(policy.boot, *verified.release, *reservation, *session, window);
        require(binding.has_value(), "trial_binding");
    }
    // Keep the signed boot binding, and reopen the durable reservation only for confirmation.
    owners.reset();
    HorusSupervisorHealth health(*binding, verified.release->document(), ClockPair{});
    while (window.live()) {
        const auto current = native::verify_release_files(archive->files, verified.release, window);
        if (current.files && health.observe(policy.boot, startup, *current.files, window).decision == TrialDecision::eligible) {
            try {
                RootOwners commit(archive_scope);
                require(committed_boot_slot(commit, current_slot, operation) == slot, "trial_slot_changed");
                const auto [reservation, session] = open_committed_job(commit, slot, operation);
                require(capture_horus_trial_binding(policy.boot, *verified.release, *reservation, *session, window) == binding,
                    "trial_binding_changed");
                const auto result = health.confirm(policy, trust, startup, archive->files, *current.files,
                    *reservation, *session, window);
                // No boot-sector dispatch occurred. Let a fresh authenticated
                // probation finish within the original after-boot window.
                if (result.retryable_health && result.phase == HorusRootTrialPhase::denied &&
                    result.journal_error == RootJobRecordError::none) { continue; }
                if (result.phase != HorusRootTrialPhase::denied || result.journal_error != RootJobRecordError::none ||
                    result.media_error != native::ReleaseFilesError::none) { return result; }
            } catch (const RootOwnerLocked&) {
                // Retry with fresh process evidence if a Manager restart owns the handoff.
            }
        }
        std::this_thread::sleep_for(200ms);
    }
    return HorusRootTrialResult{};
}

HorusRootTrialResult arm(const HorusStoragePolicy& policy, const InstalledBootstrap& trust,
    const native::ObservedLinuxBoot& measured, const UpdateWindow& window, storage::FileOperation operation) {
    const auto& boot = measured.facts();
    require(boot.emmc && !boot.emmc->selection.trial, "arm_requires_stable_boot");
    RootOwners owners(policy, measured, window);
    const auto selected = owners.metadata.inspect(operation, RootMetadataRead::read_only);
    require(selected.phase == RootConfigPublicationPhase::complete && selected.context && selected.selection, "arm_committed_context");
    const auto index = boot.emmc->selection.slot == native::EmmcBootSlot::a ? 1U : 0U;
    const auto slot = std::ranges::find(selected.context->slots, policy.boot.slots[index].id, &storage::ConfigInstalledSlot::slot);
    require(slot != selected.context->slots.end(), "arm_inactive_slot");
    const auto [reservation, session] = open_committed_job(owners, *slot, operation);
    require(reservation->request().source_slot == boot.current_slot, "arm_source_slot");
    const auto archive = resolve_installed_slot_archive(trust, *slot, InstallationRole::fallback, window);
    require(archive.has_value(), "arm_retained_archive");
    return arm_horus_retained_job(policy, trust, archive->identity, *reservation, *session, window);
}

int close_b8(const HorusStoragePolicy& policy, const InstalledBootstrap& trust, const native::ObservedLinuxBoot& measured,
    const UpdateWindow& window, storage::FileOperation operation) {
    const auto control = policy.stage.mount / "control";
    const auto request_input = native::read_pinned_configuration({control, "b8-request.json", 0}, window);
    require(request_input.configuration != nullptr, "b8_request_unavailable");
    const auto args = Json::parse(request_input.configuration->bytes());
    require(args.is_object() && args.size() == 6 && args.at("format") == "sbk.edge.horus.b8-close.v1", "b8_request_format");
    const auto plan = read_root_branch_plan((control / "b8-plan.json").string(), window);
    const auto candidate = parse_installed_request(args.at("candidate").get<std::string>());
    require(candidate.has_value(), "b8_candidate");

    const Json roots{{"context_root", (policy.archive.mount / "install-context").string()},
        {"selection_root", (policy.archive.mount / "selection").string()}};
    const auto manager = registry_source::startup_registry((configuration / "startup/manager.json").string(), roots, window);
    require(manager.abandonment_root == policy.archive.mount / "abandonment", "b8_manager_fence");
    storage::ConfigBranchRegistryState registry;
    std::string registry_sha256;
    {
        const registry_source::RegistryPin snapshot(manager.registry, manager.owner, window);
        require(!snapshot.staged_entries(), "b8_manager_registry_staged");
        registry = snapshot.state();
        registry_sha256 = snapshot.sha256();
    }
    RootOwners owners(policy, measured, window);
    const auto selected = owners.metadata.inspect(operation, RootMetadataRead::read_only);
    require(selected.phase == RootConfigPublicationPhase::complete && selected.selection != nullptr, "b8_committed_selection");
    const auto& slots = selected.selection->selections().slots;
    const auto& boot = measured.facts();
    const auto active = std::ranges::find(slots, boot.current_slot, &storage::ConfigBranchSlotSelection::slot);
    require(active != slots.end() && slots.size() == 2 && boot.emmc && !boot.emmc->selection.trial &&
        registry_source::branch_matches(registry, *active), "b8_active_branch");
    const auto durable_cut = owners.index->read(plan.plan.operation_id, operation);
    const auto& reset_epoch = durable_cut.record ? durable_cut.record->reset_epoch : registry.reset_epoch;
    const auto reset_generation = durable_cut.record ? durable_cut.record->reset_generation : registry.reset_generation;
    const auto other = native::emmc_boot_name(native::emmc_other_slot(boot.emmc->selection.slot));
    RootJobRecordRequest journal{{args.at("record_id"), plan.plan.job_id, args.at("installation_operation"),
        boot.current_bootname, std::string(other), plan.plan.target_release_sha256, reset_epoch,
        root_branch_number<std::uint64_t>(args.at("generation")), reset_generation}, {}};
    for (const auto key : {horus_emmc_install_intent, horus_emmc_install_receipt, horus_emmc_arm_intent, horus_emmc_arm_receipt,
                          horus_emmc_confirm_intent, horus_emmc_confirm_receipt, horus_emmc_last_good, horus_emmc_source_released}) {
        journal.records.push_back({std::string(key), 4096});
    }
    const BranchPreEffectRequest request{args.at("metadata_id"), std::move(journal)};
    const auto same_boot = [&] {
        const auto current = native::capture_linux_emmc_boot(policy.boot, window);
        return request_input.configuration->check(window) == native::ReleaseFilesError::none && current.boot &&
            current.boot->facts().boot == boot.boot && current.boot->facts().root_serial == boot.root_serial &&
            current.boot->facts().emmc && current.boot->facts().emmc->journal_sha256 == boot.emmc->journal_sha256;
    };
    const auto result = run_horus_pre_effect_abandonment(policy, trust, owners.metadata, owners.records, registry,
        plan, request, *candidate, window, operation, [&](const auto& permit) {
            return b8::ManagerWorker::apply_with_boot_check(manager, *active, registry_sha256, permit, window, same_boot);
        });
    std::cout << Json{{"event", "horus_ota_b8_close"}, {"outcome", result.outcome}, {"operation", plan.plan.operation_id}}.dump() << '\n';
    return result.outcome == storage::StoreOutcome::saved || result.outcome == storage::StoreOutcome::loaded ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2 && ::geteuid() == 0, "invalid_invocation");
        const std::string_view command = argv[1];
        const bool writer = command == "branch-writer";
        int web_channel = -1;
        if (command == "install-prepared" && argc == 3) {
            const std::string_view value = argv[2];
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), web_channel);
            require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && web_channel >= 3,
                "web_runtime_maintenance_descriptor");
        } else {
            require(argc == (writer ? 3 : 2), "invalid_invocation");
        }
        const bool install = command == "stage-candidate" || command == "reserve-install" ||
            command == "install-prepared" || command == "publish-installed" || command == "finish-released-stage";
        const bool recovery = command == "recovery-a-check" || command == "recovery-a-arm" || command == "recovery-a-confirm";
        require(command == "status" || command == "after-boot" || command == "b8-close" || command == "arm" ||
            command == "trial-pending" || command == "plan-source" || command == "verify-web-candidate" ||
            recovery || install || writer, "invalid_invocation");
        require(::setgroups(1, &manager_ipc_group) == 0, "manager_ipc_group");
        const LinuxClock clock;
        const auto now = clock.now();
        require(now.has_value(), "clock_unavailable");
        // Leave time to read back the installed pair after NTP and probation.
        const auto limit = command == "after-boot" || command == "recovery-a-confirm" ? after_boot_limit : work_limit;
        const UpdateWindow window{clock, *now, now->monotonic_ms + std::chrono::duration_cast<std::chrono::milliseconds>(limit).count(),
            5, {}};
        const storage::FileOperation operation{std::chrono::steady_clock::now() + limit, window.stop};
        const auto policy = read_media(window);
        if (command == "trial-pending") {
            const auto boot = native::capture_linux_emmc_boot(policy.boot, window);
            return boot.boot && boot.boot->facts().emmc && boot.boot->facts().emmc->selection.trial ? 0 : 1;
        }
        const auto trusted = load_installed_bootstrap(configuration / "installed-trust.json", window);
        require(trusted.bootstrap != nullptr, "installed_trust_unavailable");
        if (writer) {
            return write_manager_branch(root_branch_path(Json(argv[2])), policy, *trusted.bootstrap, window, operation);
        }
        const auto boot = capture_horus_storage(policy, trusted.bootstrap->settings(), window);
        require(boot && boot->facts().emmc, "emmc_or_storage_unavailable");
        if (command == "verify-web-candidate") { return verify_web_candidate(policy, *trusted.bootstrap, *boot, window); }
        if (install) { return staged_operation(command, policy, *trusted.bootstrap, *boot, window, operation, web_channel); }
        if (command == "plan-source") { return report_plan_source(policy, boot->facts(), window, operation); }
        if (recovery) {
            const auto mode = command == "recovery-a-arm" ? FactoryRecovery::arm :
                (command == "recovery-a-confirm" ? FactoryRecovery::confirm : FactoryRecovery::check);
            return factory_recovery(mode, policy, *trusted.bootstrap, *boot, window, operation);
        }
        if (command == "b8-close") { return close_b8(policy, *trusted.bootstrap, *boot, window, operation); }
        if (command == "arm") {
            const auto result = arm(policy, *trusted.bootstrap, *boot, window, operation);
            std::cout << Json{{"event", "horus_ota_arm"}, {"phase", result.phase},
                {"journal_error", result.journal_error}, {"media_error", result.media_error}}.dump() << '\n';
            return result.phase == HorusRootTrialPhase::armed || result.phase == HorusRootTrialPhase::receipt_recorded ? 0 : 1;
        }
        if (command == "status") {
            std::cout << Json{{"event", "horus_ota_status"}, {"slot", boot->facts().current_slot},
                {"trial", boot->facts().emmc->selection.trial}, {"stable_generation", boot->facts().emmc->state.stable.generation},
                {"remaining_trials", boot->facts().emmc->state.remaining_trials}}.dump() << '\n';
            return 0;
        }
        if (is_factory_recovery_trial(policy, boot->facts(), window)) {
            return factory_recovery(FactoryRecovery::confirm, policy, *trusted.bootstrap, *boot, window, operation);
        }
        const auto result = after_boot(policy, *trusted.bootstrap, *boot, window, operation);
        if (!result) {
            std::cout << Json{{"event", "horus_ota_factory_stable"}, {"slot", boot->facts().current_slot}}.dump() << '\n';
            return 0;
        }
        std::cout << Json{{"event", "horus_ota_after_boot"}, {"phase", result->phase},
            {"journal_error", result->journal_error}, {"media_error", result->media_error}}.dump() << '\n';
        return result->phase == HorusRootTrialPhase::receipt_recorded || result->phase == HorusRootTrialPhase::confirmed ? 0 : 1;
    } catch (const Json::exception&) {
        std::cerr << "{\"event\":\"horus_ota_root_failed\",\"reason\":\"invalid_document\"}\n";
        return 1;
    } catch (const registry_source::RegistryBusy&) {
        std::cerr << "{\"event\":\"horus_ota_root_failed\",\"reason\":\"recovery_manager_busy\"}\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << Json{{"event", "horus_ota_root_failed"}, {"reason", error.what()}}.dump() << '\n';
        return 1;
    }
}
