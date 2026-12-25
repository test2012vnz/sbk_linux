#include <sbk_edge/update/development/horus_root_pipeline.hpp>
#include <sbk_edge/update/development/horus_recovery_identity.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>

#include <algorithm>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <sys/stat.h>

namespace sbk::edge::update::development {
namespace {
namespace native = platform::linux;

bool strict_child(const std::filesystem::path& path, const std::filesystem::path& parent) {
    if (!path.is_absolute() || path.lexically_normal() != path) { return false; }
    const auto relative = path.lexically_relative(parent);
    return !relative.empty() && relative != "." && *relative.begin() != "..";
}

storage::ConfigInstalledSlot installed_row(const RootConfigReservation& reservation) {
    const auto& row = reservation.request().target;
    return {row.slot, row.release_sha256, row.install_generation, row.install_operation_id, row.job_id};
}

std::string hex(std::span<const std::uint8_t> value) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(value.size() * 2);
    for (const auto byte : value) {
        text += digits[byte >> 4U];
        text += digits[byte & 15U];
    }
    return text;
}

std::optional<std::string> make_installed_reference(const storage::ConfigInstalledSlot& row,
    const native::SignatureVerifiedRelease& release) {
    using Json = nlohmann::json;
    constexpr std::array<std::pair<std::string_view, std::string_view>, 4> paths{{
        {"manager", "usr/bin/sbk-edge-manager-config-lab"}, {"runtime", "usr/bin/sbk-edge-runtime-service"},
        {"connector", "usr/bin/sbk-edge-connector"}, {"update-agent", "usr/libexec/sbk-edge/sbk-edge-horus-root"}}};
    const auto& identity = release.bundle_identity();
    const auto& product = release.document();
    if (!row.generation || !row.operation_id || !row.job_id || *row.job_id != hex(identity.job) ||
        row.release_sha256 != hex(product.sha256())) { return {}; }
    Json components = Json::array();
    for (const auto& component : product.manifest().components) {
        const auto path = std::ranges::find_if(paths, [&](const auto& entry) { return entry.first == component.id; });
        if (path == paths.end()) { return {}; }
        components.push_back({{"id", component.id}, {"path", path->second}});
    }
    return Json{{"format", "sbk.edge.installed-release"}, {"format_version", 2}, {"revision", std::to_string(row.generation)},
        {"slot", row.slot}, {"release_id", product.manifest().release_id}, {"manifest_sha256", row.release_sha256},
        {"bundle_sha256", hex(identity.sha256)}, {"archive_job", hex(identity.job)}, {"bundle_bytes", std::to_string(identity.bytes)},
        {"install_generation", std::to_string(row.generation)}, {"install_operation_id", *row.operation_id},
        {"job_id", *row.job_id}, {"components", std::move(components)}}.dump() + '\n';
}

bool release_from_retained_path(const native::SignatureVerifiedRelease& release, const std::filesystem::path& path,
                                const UpdateWindow& window) {
    const auto nodes = release.artifact()->nodes();
    struct stat st{};
    return nodes && !::lstat(path.c_str(), &st) && S_ISDIR(st.st_mode) && st.st_uid == 0 &&
        nodes->root.device == st.st_dev && nodes->root.inode == st.st_ino &&
        release.check(window) == native::ReleaseVerifyError::none;
}

bool current_retained(const HorusStoragePolicy& policy, const InstalledBootstrap& bootstrap,
    const native::VerifiedReleaseFiles& current, const RootConfigReservation& reservation, const UpdateWindow& window) {
    const auto archived = installed_slot_paths(bootstrap.settings(), installed_row(reservation));
    return archived && current.role() == InstallationRole::current && current.reference().reference().slot == archived->binding.slot &&
        current.check(window) == native::ReleaseFilesError::none && bootstrap.check(window) == native::ReleaseFilesError::none &&
        release_from_retained_path(*current.release(), archived->stage_root, window) &&
        capture_horus_storage(policy, bootstrap.settings(), window);
}

bool same_process_image(const SupervisedProcess& process) {
    const auto name = "/proc/" + std::to_string(process.birth.pid) + "/exe";
    struct stat actual{};
    if (::stat(name.c_str(), &actual) || !S_ISREG(actual.st_mode) || actual.st_size < 0) { return false; }
    const auto& expected = process.image;
    return actual.st_dev == expected.device && actual.st_ino == expected.inode &&
        static_cast<std::uint64_t>(actual.st_size) == expected.bytes && actual.st_uid == expected.uid &&
        actual.st_gid == expected.gid && actual.st_mode == expected.mode && actual.st_nlink == expected.links &&
        actual.st_mtim.tv_sec == expected.modified_seconds && actual.st_mtim.tv_nsec == expected.modified_nanoseconds &&
        actual.st_ctim.tv_sec == expected.changed_seconds && actual.st_ctim.tv_nsec == expected.changed_nanoseconds;
}
}

std::shared_ptr<const native::ObservedLinuxBoot> capture_horus_storage(const HorusStoragePolicy& policy,
    const InstalledTrustSettings& trust, const UpdateWindow& window) {
    auto boot = native::capture_linux_emmc_boot(policy.boot, window);
    if (boot.boot && policy.stage.partition.number != policy.archive.partition.number &&
        strict_child(trust.candidate_stage, policy.stage.mount) && trust.slots &&
        std::ranges::all_of(*trust.slots, [&](const auto& slot) {
            return strict_child(slot.retained_stage_root, policy.archive.mount);
        }) && native::check_emmc_storage_volume(*boot.boot, policy.stage, window) &&
        native::check_emmc_storage_volume(*boot.boot, policy.archive, window)) { return std::move(boot.boot); }
    return {};
}

HorusStagedInstallResult install_horus_staged_job(const HorusStoragePolicy& policy,
    const InstalledBootstrap& bootstrap, const native::ArtifactIdentity& expected, const ReleaseTarget& target,
    const RootConfigReservation& reservation, RootJobRecordSession& records, const std::function<bool()>& manager_ready,
    const UpdateWindow& window, const std::function<bool()>& maintenance) noexcept {
    HorusStagedInstallResult result;
    try {
        const auto& trust = bootstrap.settings();
        const auto& selected = reservation.request().target;
        if (!manager_ready || !manager_ready()) {
            std::fputs("horus staged install: Manager readiness\n", stderr);
            result.storage = native::StagingError::unsafe;
            return result;
        }
        if (!reservation.valid() || reservation.metadata_complete() || !records.valid() ||
            bootstrap.check(window) != native::ReleaseFilesError::none || !capture_horus_storage(policy, trust, window)) {
            std::fputs("horus staged install: reservation or storage scope\n", stderr);
            result.storage = native::StagingError::unsafe;
            return result;
        }
        auto stage = native::open_artifact_staging(trust.candidate_stage, trust.staging, {}, native::StagingAccess::inspect);
        if (!stage.store) { result.storage = stage.error; return result; }
        auto staged = stage.store->acquire(expected, window);
        if (!staged.artifact) { result.storage = staged.error; return result; }
        auto verified = native::LinuxReleaseVerifier(trust.verifier).verify(std::move(staged.artifact), window);
        if (!verified.release) { result.signature = verified.error; return result; }
        if (!verified.release->horus_payloads() ||
            assess_release(verified.release->document(), target).decision != CompatibilityDecision::compatible) {
            result.signature = native::ReleaseVerifyError::metadata_mismatch;
            return result;
        }
        const auto target_index = verified.release->horus_payloads()->target == native::EmmcBootSlot::a ? 0U : 1U;
        const auto& scope = records.request().scope;
        if (policy.boot.slots[target_index].id != selected.slot || scope.job_id != selected.job_id || scope.release_sha256 != selected.release_sha256 ||
            scope.installation_operation != selected.install_operation_id || scope.generation != selected.install_generation ||
            scope.reset_epoch != selected.reset_epoch || scope.reset_generation != selected.reset_generation) {
            result.storage = native::StagingError::unsafe;
            return result;
        }
        auto retained = retain_signed_slot_archive(bootstrap, installed_row(reservation), *verified.release, window);
        if (!retained.archive) { result.storage = retained.error; return result; }
        const native::LinuxReleaseVerifier verifier(trust.verifier);
        const auto archived = trust.compact_horus ? verifier.verify_horus_evidence(retained.archive->pin(), expected, window) :
            verifier.verify(retained.archive->pin(), window);
        if (!archived.release) { result.signature = archived.error; return result; }
        if (!capture_horus_storage(policy, trust, window)) {
            std::fputs("horus staged install: storage scope after archive verification\n", stderr);
            result.storage = native::StagingError::unsafe;
            return result;
        }
        result.install = run_horus_root_install(policy.boot, *verified.release, *archived.release, target, reservation, records,
            manager_ready, window, maintenance);
    } catch (...) {
        result.storage = native::StagingError::io;
    }
    return result;
}

HorusRootTrialResult arm_horus_retained_job(const HorusStoragePolicy& policy, const InstalledBootstrap& bootstrap,
    const native::ArtifactIdentity& identity, const RootConfigReservation& reservation, RootJobRecordSession& records,
    const UpdateWindow& window) noexcept {
    try {
        const auto& trust = bootstrap.settings();
        const auto paths = installed_slot_paths(trust, installed_row(reservation));
        if (!paths || !reservation.valid() || !reservation.metadata_complete() ||
            bootstrap.check(window) != native::ReleaseFilesError::none || !capture_horus_storage(policy, trust, window)) { return {}; }
        auto release = verify_retained_slot_archive(trust, paths->stage_root, identity, window);
        if (!release.release || !release_from_retained_path(*release.release, paths->stage_root, window) ||
            bootstrap.check(window) != native::ReleaseFilesError::none || !capture_horus_storage(policy, trust, window)) { return {}; }
        return run_horus_root_arm(policy.boot, *release.release, reservation, records, window);
    } catch (...) {
        return {};
    }
}

bool publish_horus_installed_reference(const HorusStoragePolicy& policy, const InstalledBootstrap& bootstrap,
    const native::ArtifactIdentity& identity, RootConfigPublisher& publisher, const RootConfigReservation& reservation,
    RootJobRecordSession& records, const std::function<bool()>& manager_ready, const UpdateWindow& window) noexcept {
    auto stage = "archive_scope";
    const auto report = [&] {
        std::fprintf(stderr, "horus installed reference: %s\n", stage);
        return false;
    };
    try {
        const auto& trust = bootstrap.settings();
        const auto row = installed_row(reservation);
        auto paths = installed_slot_paths(trust, row);
        if (!paths || !reservation.valid() || !records.valid() || !manager_ready ||
            !strict_child(paths->record.root, policy.archive.mount) || !capture_horus_storage(policy, trust, window)) { return report(); }
        stage = "archive_signature";
        const auto signed_archive = verify_retained_slot_archive(trust, paths->stage_root, identity, window);
        if (!signed_archive.release) { return report(); }
        stage = "reference_document";
        const auto bytes = make_installed_reference(row, *signed_archive.release);
        const auto parsed = bytes ? parse_installed_reference(*bytes).document : nullptr;
        if (!parsed) { return report(); }
        stage = "reference_directory";
        auto directory = native::open_existing_durable_files(paths->record.root);
        if (!directory.ok()) { return report(); }
        paths->binding.record_sha256 = parsed->sha256();

        stage = "install_receipt_readback";
        const auto publish = [&](const native::ObservedLinuxBoot& media) {
            stage = "publish_manager_scope";
            if (!manager_ready() || bootstrap.check(window) != native::ReleaseFilesError::none) { return false; }
            stage = "reference_draft";
            const auto& name = paths->record.path;
            const auto existing = directory.files->read(name, deployment_document_max_bytes);
            const auto pending = name + ".pending";
            if (existing.error == platform::FileError::missing) {
                const auto draft = directory.files->read(pending, deployment_document_max_bytes);
                if (draft.error == platform::FileError::missing) {
                    if (!directory.files->write_new(pending, *bytes).ok() || !directory.files->sync_directory("").ok()) { return false; }
                } else if (!draft.ok() || draft.bytes != *bytes) { return false; }
            } else if (!existing.ok() || existing.bytes != *bytes) { return false; }

            auto location = paths->record;
            if (!existing.ok()) { location.path = pending; }
            stage = "reference_slot_files";
            const auto installed = native::verify_release_files({std::move(location), InstallationRole::fallback,
                trust.maximum_component_bytes, trust.maximum_total_component_bytes, trust.prepare_timeout_ms, paths->binding},
                signed_archive.release, window);
            if (!installed.files || installed.files->check_config_branch_reader(window, true, true) != native::ReleaseFilesError::none) {
                return false;
            }
            const auto slot = installed.files->config_branch_slot_reader(window);
            const auto boot = native::capture_linux_emmc_boot(policy.boot, window);
            stage = "reference_slot_device";
            if (!slot.device || !boot.boot || boot.boot->facts().boot != media.facts().boot ||
                boot.boot->check_slot_device(row.slot, *slot.device, window) != native::ReleaseFilesError::none ||
                installed.files->check(window) != native::ReleaseFilesError::none || !directory.files->check_root().ok()) { return false; }
            stage = "reference_commit";
            if (!existing.ok() && !directory.files->replace_file(pending, name).ok()) { return false; }
            if (!directory.files->sync_directory("").ok()) { return false; }
            const auto current = directory.files->read(name, deployment_document_max_bytes);
            if (!current.ok() || current.bytes != *bytes || !manager_ready()) { return false; }
            const auto now = window.sample();
            if (!now) { return false; }
            const storage::FileOperation work{std::chrono::steady_clock::now() +
                std::chrono::milliseconds(window.deadline_ms - now->monotonic_ms), window.stop,
                [](const void* raw) noexcept { return static_cast<const UpdateWindow*>(raw)->live(); }, &window};
            stage = "metadata_publish";
            const auto committed = publisher.publish(reservation.request(), work);
            return committed.phase == RootConfigPublicationPhase::complete && reservation.metadata_complete();
        };
        if (!with_horus_install_receipt(policy.boot, *signed_archive.release, reservation, records, publish, window)) {
            return report();
        }
        return true;
    } catch (...) {
        return report();
    }
}

HorusRootTrialResult recover_horus_retained_confirmation(const HorusStoragePolicy& policy, const InstalledBootstrap& bootstrap,
    const native::VerifiedReleaseFiles& current, const RootConfigReservation& reservation, RootJobRecordSession& records,
    const UpdateWindow& window) noexcept {
    try {
        if (!current_retained(policy, bootstrap, current, reservation, window)) { return {}; }
        return recover_horus_root_confirmation(policy.boot, *current.release(), reservation, records, window);
    } catch (...) {
        return {};
    }
}

HorusSupervisorHealth::HorusSupervisorHealth(TrialBinding binding, const ReleaseDocument& release, ClockPair start)
    : gate_(binding, release.manifest().trial, start), projection_(std::move(binding), release.manifest().trial) {
    if (gate_.binding().release != release.sha256() || release.manifest().platform.compatible != "sbk.edge.horus-r1.ota-bench") {
        throw std::invalid_argument("Horus health release binding");
    }
}

TrialAssessment HorusSupervisorHealth::reject(const UpdateWindow& window) {
    const auto now = window.sample();
    if (!now) { return {TrialDecision::rejected, TrialReason::clock_discontinuity, 0, 0, 0}; }
    const auto sample = projection_.capture({}, *now);
    return sample.proof ? gate_.observe(*sample.proof, *now) :
        TrialAssessment{TrialDecision::rejected, TrialReason::invalid_proof, 0, 0, 0};
}

TrialAssessment HorusSupervisorHealth::observe(const native::EmmcBootPolicy& policy, const StartupFilePaths& paths,
    const native::VerifiedReleaseFiles& current, const UpdateWindow& window, bool diagnose) {
    return observe_verified(policy, paths, current, window, diagnose, nullptr, nullptr);
}

TrialAssessment HorusSupervisorHealth::observe_recovery(const native::EmmcBootPolicy& policy, const StartupFilePaths& paths,
    const native::VerifiedReleaseFiles& current, const HorusRecoveryIdentity& authority, const storage::ConfigVersion& version,
    const UpdateWindow& window) {
    return observe_verified(policy, paths, current, window, false, &authority, &version);
}

TrialAssessment HorusSupervisorHealth::observe_verified(const native::EmmcBootPolicy& policy, const StartupFilePaths& paths,
    const native::VerifiedReleaseFiles& current, const UpdateWindow& window, bool diagnose,
    const HorusRecoveryIdentity* authority, const storage::ConfigVersion* version) {
    using Error = native::ReleaseFilesError;
    const auto unavailable = [&](const char* checkpoint, Error error) {
        if (diagnose) {
            std::fprintf(stderr, "horus confirm publication: %s error=%u\n", checkpoint, static_cast<unsigned>(error));
        }
        return reject(window);
    };
    const auto boot = native::capture_linux_emmc_boot(policy, window);
    const auto& expected = gate_.binding();
    if (!boot.boot || !boot.boot->facts().emmc || !boot.boot->facts().emmc->selection.trial ||
        boot.boot->facts().boot != expected.boot || boot.boot->facts().current_slot != expected.slot ||
        current.release()->document().sha256() != expected.release || current.release()->bundle_identity().job != expected.job) {
        return unavailable("boot_binding", boot.boot ? Error::startup_mismatch : boot.error);
    }
    const auto slot = current.config_branch_slot_reader(window);
    if (!slot.device || boot.boot->check_slot_device(expected.slot, *slot.device, window) != Error::none) {
        return unavailable("slot_device", Error::startup_mismatch);
    }
    const auto actual = native::capture_linux_system(window);
    if (!actual.system || actual.system->facts().boot != expected.boot) {
        return unavailable("system", actual.system ? Error::startup_mismatch : actual.error);
    }
    const auto report = capture_supervised_startup(paths, actual.system, window);
    if (!report.view) { return unavailable("capture", report.error); }
    if (authority) {
        if (!version || current.role() != InstallationRole::current || expected.slot != policy.slots[0].id ||
            !authority->matches(actual.system->facts(), window)) {
            return unavailable("recovery_authority", Error::process_identity_mismatch);
        }
        for (const auto& process : report.view->processes()) {
            if (const auto error = current.match_executable(process.component, process.image, window); error != Error::none) {
                return unavailable("recovery_service_image", error);
            }
        }
        const auto publication = nlohmann::json::parse(report.view->publication_bytes());
        const auto& scope = publication.at("services").at("manager").at("health").at("scope");
        if (scope.value("site_epoch", std::string{}) != version->config_epoch ||
            scope.value("site_generation", std::string{}) != version->generation_id ||
            scope.value("site_revision", std::uint64_t{}) != version->revision) {
            return unavailable("recovery_site_version", Error::startup_mismatch);
        }
    } else if (const auto error = report.view->match_current(current, window); error != Error::none) {
        return unavailable("match_current", error);
    }
    if (!std::ranges::all_of(report.view->processes(), same_process_image)) {
        return unavailable("process_image", Error::process_identity_mismatch);
    }
    std::array<native::StartupFileBinding, 3> bindings{};
    for (std::size_t index = 0; index < bindings.size(); ++index) {
        const auto& service = report.view->startup().services[index];
        const auto digest = decode_health_plan_digest(service.metadata.sha256);
        if (!digest) { return unavailable("startup_digest", Error::invalid_document); }
        bindings[index] = native::StartupFileBinding{service.component, paths.files[index], *digest};
    }
    const auto files = native::capture_startup_files(paths.root, 0, bindings, window);
    if (!files.files) { return unavailable("startup_file", files.error); }
    if (const auto error = files.files->check(window); error != Error::none) {
        return unavailable("startup_file", error);
    }
    if (const auto error = report.view->check(window); error != Error::none) {
        return unavailable("publication", error);
    }
    const auto& context = report.view->startup().context;
    if (context.hardware != expected.hardware || context.config != expected.config || context.data != expected.data) {
        return unavailable("service_context", Error::startup_mismatch);
    }
    const auto now = window.sample();
    if (!now) { return unavailable("clock", Error::window_closed); }
    const auto sample = projection_.capture(report.view->publication_bytes(), *now);
    return sample.proof ? gate_.observe(*sample.proof, *now) : gate_.evaluate(*now);
}

HorusRootTrialResult HorusSupervisorHealth::confirm(const HorusStoragePolicy& policy, const InstalledBootstrap& bootstrap,
    const StartupFilePaths& paths, const native::ReleaseFilesPolicy& current_policy,
    const native::VerifiedReleaseFiles& current, const RootConfigReservation& reservation, RootJobRecordSession& records,
    const UpdateWindow& window) {
    if (!current_retained(policy, bootstrap, current, reservation, window) ||
        observe(policy.boot, paths, current, window).decision != TrialDecision::eligible) { return {}; }
    std::shared_ptr<const native::VerifiedReleaseFiles> renewed;
    const auto refresh = [&] {
        constexpr std::int64_t view_margin_ms = 200;
        const auto now = window.sample();
        if (!now) { static_cast<void>(reject(window)); return; }
        const auto& view = renewed ? *renewed : current;
        if (view.valid_until_ms() - now->monotonic_ms < view_margin_ms) {
            // Each verified file view is short-lived. Reopen the same signed
            // slot from its original pinned policy before admitting new health.
            auto checked = native::verify_release_files(current_policy, current.release(), window);
            if (!checked.files) {
                std::fprintf(stderr, "horus confirm publication: renew_slot error=%u\n", static_cast<unsigned>(checked.error));
                static_cast<void>(reject(window)); return;
            }
            renewed = std::move(checked.files);
        }
        static_cast<void>(observe(policy.boot, paths, renewed ? *renewed : current, window, true));
    };
    const auto result = run_horus_root_confirm(policy.boot, *current.release(), reservation, records, gate_, window, refresh);
    if (renewed && result.phase == HorusRootTrialPhase::confirmed) {
        std::fputs("horus confirm: verified slot view renewed during readback\n", stderr);
    }
    return result;
}

} // namespace sbk::edge::update::development
