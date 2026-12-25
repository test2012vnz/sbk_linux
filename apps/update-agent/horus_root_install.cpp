#include <sbk_edge/update/horus_root_install.hpp>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace sbk::edge::update {
namespace {
namespace native = platform::linux;
using Json = nlohmann::json;

std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string value;
    value.reserve(bytes.size() * 2);
    for (auto byte : bytes) {
        value.push_back(digits[byte >> 4U]);
        value.push_back(digits[byte & 15U]);
    }
    return value;
}

template<std::size_t Size>
std::array<std::uint8_t, Size> unhex(const std::string& value) {
    constexpr std::string_view digits = "0123456789abcdef";
    if (value.size() != Size * 2 || value.find_first_not_of(digits) != value.npos) {
        throw std::invalid_argument("invalid Horus journal digest");
    }
    std::array<std::uint8_t, Size> out{};
    for (std::size_t index = 0; index < out.size(); ++index) {
        out[index] = static_cast<std::uint8_t>(16 * digits.find(value[index * 2]) + digits.find(value[index * 2 + 1]));
    }
    return out;
}

Json image(const native::SignedImageDigest& value) {
    return {{"sha256", hex(value.sha256)}, {"bytes", value.bytes}};
}

struct TrialContext {
    Digest hardware, config, data;
    bool operator==(const TrialContext&) const = default;
};

Json partition_geometry(const native::EmmcBootPartition& value) {
    return {value.number, value.start_sector, value.sectors};
}

Json dispatch_record(const RootJobRecordScope& scope, const native::SignatureVerifiedRelease& release,
                     const native::EmmcInstallDispatch& dispatch, const TrialContext& context) {
    const auto& payloads = *release.horus_payloads();
    Json record{{"format", dispatch.layout ? "sbk.edge.horus.emmc-install-intent.v3" : "sbk.edge.horus.emmc-install-intent.v2"},
        {"job", scope.job_id},
        {"operation", scope.installation_operation}, {"generation", scope.generation},
        {"reset_epoch", scope.reset_epoch}, {"reset_generation", scope.reset_generation},
        {"boot", hex(dispatch.boot)}, {"cid", dispatch.cid}, {"source_slot", dispatch.source_slot},
        {"target_slot", dispatch.target_slot}, {"stable_generation", dispatch.stable_generation},
        {"misc_sha256", hex(dispatch.misc_sha256)}, {"release_sha256", scope.release_sha256},
        {"bundle_sha256", hex(release.bundle_identity().sha256)}, {"fit", image(payloads.fit)},
        {"rootfs", image(payloads.rootfs)}, {"fit_device", {dispatch.fit.major, dispatch.fit.minor}},
        {"rootfs_device", {dispatch.rootfs.major, dispatch.rootfs.minor}},
        {"health_context", {{"hardware", hex(context.hardware)}, {"config", hex(context.config)}, {"data", hex(context.data)}}}};
    if (dispatch.layout) {
        record["fit_partition"] = partition_geometry(dispatch.layout->fit);
        record["rootfs_partition"] = partition_geometry(dispatch.layout->rootfs);
    }
    return record;
}

bool matching_job(const RootConfigReservation& reservation, const RootJobRecordSession& records,
                  const native::SignatureVerifiedRelease& release) {
    const auto& request = reservation.request();
    const auto& target = request.target;
    const auto& scope = records.request().scope;
    return reservation.valid() && records.valid() && target.prepared &&
        scope.job_id == target.job_id && scope.installation_operation == target.install_operation_id &&
        scope.release_sha256 == target.release_sha256 && scope.generation == target.install_generation &&
        scope.reset_epoch == target.reset_epoch && scope.reset_generation == target.reset_generation &&
        scope.job_id == hex(release.bundle_identity().job) && scope.release_sha256 == hex(release.document().sha256());
}

bool has_records(const RootJobRecordSession& records, std::span<const std::string_view> keys) {
    const auto& specs = records.request().records;
    return std::ranges::all_of(keys, [&](const auto key) {
        const auto found = std::ranges::find(specs, key, &RootJobRecordSpec::key);
        return found != specs.end() && found->maximum_payload_bytes >= 4096;
    });
}

storage::FileOperation record_window(const UpdateWindow& window, ClockPair now) {
    const auto duration = std::min<std::int64_t>(30000, window.deadline_ms - now.monotonic_ms);
    return {std::chrono::steady_clock::now() + std::chrono::milliseconds(duration), window.stop,
        [](const void* pointer) noexcept { return static_cast<const UpdateWindow*>(pointer)->live(); }, &window};
}

Json effect_record(const native::EmmcBootEffect& effect, const RootJobRecordScope& scope, bool is_confirm) {
    return {{"format", is_confirm ? "sbk.edge.horus.emmc-confirm.v1" : "sbk.edge.horus.emmc-arm.v1"},
        {"job", scope.job_id}, {"operation", scope.installation_operation}, {"release_sha256", scope.release_sha256},
        {"boot", hex(effect.boot)}, {"before_sha256", hex(effect.before)}, {"after_sha256", hex(effect.after)},
        {"bootname", native::emmc_boot_name(effect.target)}, {"stable_generation", effect.generation}};
}

native::EmmcBootEffect read_effect(const std::string& value, const RootJobRecordScope& scope,
                                  native::EmmcBootSlot target, bool is_confirm) {
    const auto row = Json::parse(value);
    native::EmmcBootEffect effect{unhex<16>(row.at("boot")), unhex<32>(row.at("before_sha256")),
        unhex<32>(row.at("after_sha256")), target, row.at("stable_generation").get<std::uint32_t>()};
    if (value != effect_record(effect, scope, is_confirm).dump()) { throw std::invalid_argument("invalid Horus effect record"); }
    return effect;
}

std::optional<std::string> last_good_record(const RootJobRecordScope& scope, const native::SignatureVerifiedRelease& release,
    const native::EmmcInstallReceipt& installed, const native::EmmcBootEffect& confirmed) {
    const auto& dispatch = installed.dispatch;
    if (confirmed.generation != dispatch.stable_generation || confirmed.generation >= native::emmc_boot_max_generation ||
        confirmed.boot == dispatch.boot || confirmed.target != release.horus_payloads()->target) {
        return {};
    }
    const auto& archive = release.bundle_identity();
    const Json record{{"format", "sbk.edge.horus.emmc-last-good.v1"}, {"confirmed", effect_record(confirmed, scope, true)},
        {"stable_generation", confirmed.generation + 1U}, {"cid", dispatch.cid},
        {"running_slot", dispatch.target_slot}, {"fallback_slot", dispatch.source_slot},
        {"archive_job", hex(archive.job)}, {"archive_sha256", hex(archive.sha256)}, {"archive_bytes", archive.bytes},
        {"fit_partition_sha256", hex(installed.fit_partition_sha256)},
        {"rootfs_partition_sha256", hex(installed.rootfs_partition_sha256)}};
    return record.dump();
}

RootJobRecordResult retain_last_good(RootJobRecordSession& records, const native::SignatureVerifiedRelease& release,
    const native::EmmcInstallReceipt& installed, const native::EmmcBootEffect& confirmed, storage::FileOperation operation) {
    const auto record = last_good_record(records.request().scope, release, installed, confirmed);
    return record ? records.put(horus_emmc_last_good, *record, operation, RootJobRecordSpace::reserved_only) :
        RootJobRecordResult{RootJobRecordError::conflict};
}

struct InstalledJob {
    native::EmmcInstallReceipt media;
    TrialContext context;
};

std::optional<InstalledJob> read_install(const native::SignatureVerifiedRelease& release,
    const RootConfigReservation& reservation, RootJobRecordSession& records, storage::FileOperation operation) {
    const auto intent = records.read(horus_emmc_install_intent, operation);
    const auto receipt = records.read(horus_emmc_install_receipt, operation);
    if (!intent.ok() || !receipt.ok() || intent.state != RootJobRecordState::complete_bytes ||
        receipt.state != RootJobRecordState::complete_bytes) {
        std::fprintf(stderr, "horus install receipt: records %u/%u\n", static_cast<unsigned>(intent.error),
            static_cast<unsigned>(receipt.error));
        return {};
    }
    const auto before = Json::parse(intent.payload);
    const auto installed = Json::parse(receipt.payload);
    const auto& recorded_intent = installed.at("intent");
    const bool stable_partitions = before.at("format") == "sbk.edge.horus.emmc-install-intent.v3";
    const auto receipt_format = stable_partitions ? "sbk.edge.horus.emmc-install-receipt.v3" : "sbk.edge.horus.emmc-install-receipt.v2";
    if (installed.size() != 4 || installed.at("format") != receipt_format ||
        !recorded_intent.is_object() || recorded_intent.dump() != intent.payload) {
        std::fputs("horus install receipt: nested intent\n", stderr);
        return {};
    }
    const auto device = [&before](const char* field) {
        return native::ConfigBranchSlotDevice{before.at(field).at(0).get<std::uint32_t>(), before.at(field).at(1).get<std::uint32_t>()};
    };
    native::EmmcInstallDispatch dispatch{unhex<16>(before.at("boot")), before.at("cid"), before.at("source_slot"),
        before.at("target_slot"), before.at("stable_generation").get<std::uint32_t>(), unhex<32>(before.at("misc_sha256")),
        device("fit_device"), device("rootfs_device")};
    if (stable_partitions) {
        const auto partition = [&before](const char* field) {
            const auto& row = before.at(field);
            return native::EmmcBootPartition{row.at(0).get<std::uint32_t>(), row.at(1).get<std::uint64_t>(),
                row.at(2).get<std::uint64_t>()};
        };
        dispatch.layout = native::EmmcSlotLayout{dispatch.target_slot, partition("fit_partition"), partition("rootfs_partition")};
    }
    const auto& raw_context = before.at("health_context");
    const TrialContext context{unhex<32>(raw_context.at("hardware")), unhex<32>(raw_context.at("config")),
        unhex<32>(raw_context.at("data"))};
    if (dispatch.source_slot != reservation.request().source_slot || dispatch.target_slot != reservation.request().target.slot ||
        intent.payload != dispatch_record(records.request().scope, release, dispatch, context).dump()) {
        std::fputs("horus install receipt: dispatch binding\n", stderr);
        return {};
    }
    return InstalledJob{{std::move(dispatch), unhex<32>(installed.at("fit_partition_sha256")),
        unhex<32>(installed.at("rootfs_partition_sha256"))}, context};
}

HorusRootTrialResult run_trial(const native::EmmcBootPolicy& policy, const native::SignatureVerifiedRelease& release,
    const RootConfigReservation& reservation, RootJobRecordSession& records, TrialHealthGate* health,
    bool recover_only, const UpdateWindow& window, const std::function<void()>& refresh_health = {}) noexcept {
    HorusRootTrialResult out;
    try {
        const auto now = window.sample();
        const auto active = [&] {
            return reservation.metadata_complete() && matching_job(reservation, records, release);
        };
        if (!now || !release.horus_payloads() || !active()) { return out; }
        const auto operation = record_window(window, *now);
        const auto job = read_install(release, reservation, records, operation);
        if (!job) { return out; }
        const auto& installed = job->media;
        if (health) {
            const auto& binding = health->binding();
            if (TrialContext{binding.hardware, binding.config, binding.data} != job->context) { return out; }
        }
        const bool confirm = health != nullptr || recover_only;
        const auto intent_key = confirm ? horus_emmc_confirm_intent : horus_emmc_arm_intent;
        const auto receipt_key = confirm ? horus_emmc_confirm_receipt : horus_emmc_arm_receipt;
        const std::array keys{intent_key, receipt_key};
        if (!has_records(records, keys)) { return out; }
        const auto& scope = records.request().scope;
        const auto target = release.horus_payloads()->target;
        const auto previous = records.read(receipt_key, operation);
        if (!previous.ok()) { out.journal_error = previous.error; return out; }
        if (previous.state == RootJobRecordState::complete_bytes) {
            if (confirm) {
                const auto record = read_effect(previous.payload, scope, target, true);
                const auto intent = records.read(horus_emmc_confirm_intent, operation);
                if (!intent.ok() || intent.state != RootJobRecordState::complete_bytes || intent.payload != previous.payload) {
                    out.journal_error = intent.ok() ? RootJobRecordError::conflict : intent.error;
                    return out;
                }
                const auto kept = retain_last_good(records, release, installed, record, operation);
                out.journal_error = kept.error;
                if (!kept.ok()) { return out; }
            }
            out.phase = HorusRootTrialPhase::receipt_recorded;
            return out;
        }
        const auto persist = [&](const native::EmmcBootEffect& effect) {
            if (!active()) { return false; }
            const auto write = records.put(intent_key, effect_record(effect, scope, confirm).dump(), operation,
                RootJobRecordSpace::reserved_only);
            out.journal_error = write.error;
            return write.ok();
        };
        native::EmmcBootEffectResult result;
        if (confirm) {
            const auto intent = records.read(horus_emmc_arm_intent, operation);
            const auto receipt = records.read(horus_emmc_arm_receipt, operation);
            if (!intent.ok() || !receipt.ok() || intent.state != RootJobRecordState::complete_bytes ||
                receipt.state != RootJobRecordState::complete_bytes || intent.payload != receipt.payload) { return out; }
            const auto armed = read_effect(receipt.payload, scope, target, false);
            const auto pending = records.read(horus_emmc_confirm_intent, operation);
            if (!pending.ok()) { out.journal_error = pending.error; return out; }
            if (pending.state == RootJobRecordState::complete_bytes) {
                const auto expected = read_effect(pending.payload, scope, target, true);
                if (native::readback_emmc_confirmed_pair(policy, release, installed, expected, window)) {
                    result.readback = expected;
                }
            }
            if (!result.readback && health) {
                result = native::confirm_emmc_installed_pair(policy, release, installed, armed, *health, persist,
                    window, refresh_health);
            }
        } else {
            result = native::arm_emmc_installed_pair(policy, release, installed, persist, window);
        }
        out.media_error = result.error;
        out.retryable_health = result.retryable_health;
        if (result.effect_possible) { out.phase = HorusRootTrialPhase::interrupted; }
        if (!result.readback || !active()) { return out; }
        const auto write = records.put(receipt_key, effect_record(*result.readback, scope, confirm).dump(), operation,
            RootJobRecordSpace::reserved_only);
        out.journal_error = write.error;
        if (write.ok() && confirm) {
            out.journal_error = retain_last_good(records, release, installed, *result.readback, operation).error;
        }
        if (out.journal_error == RootJobRecordError::none) {
            out.phase = confirm ? HorusRootTrialPhase::confirmed : HorusRootTrialPhase::armed;
        }
    } catch (...) {
        out.journal_error = RootJobRecordError::io_failed;
    }
    return out;
}
}

std::optional<std::string> read_horus_last_good(const native::EmmcRetainedPair& media,
    const native::SignatureVerifiedRelease& release, const storage::ConfigInstalledSlot& selected,
    RootJobRecordStore& store, storage::FileOperation operation) noexcept {
    try {
        if (!selected.job_id || !selected.operation_id || selected.slot != media.running_slot ||
            selected.release_sha256 != hex(release.document().sha256())) { return {}; }
        const auto slot = std::ranges::find(media.slots, selected.slot, &native::EmmcRetainedSlot::slot);
        if (slot == media.slots.end() || slot->release_sha256 != release.document().sha256() ||
            !release.horus_payloads()) { return {}; }
        const auto retained = store.open_retained({}, operation);
        if (!retained.ok()) { return {}; }
        const auto matches = [&](const auto& session) {
            const auto& scope = session->request().scope;
            return scope.job_id == selected.job_id && scope.installation_operation == selected.operation_id &&
                scope.generation == selected.generation && scope.release_sha256 == selected.release_sha256;
        };
        const auto session = std::ranges::find_if(retained.sessions, matches);
        if (session == retained.sessions.end() || std::ranges::count_if(retained.sessions, matches) != 1) { return {}; }
        const auto last_good = (*session)->read(horus_emmc_last_good, operation);
        const auto confirm = (*session)->read(horus_emmc_confirm_receipt, operation);
        const auto intent = (*session)->read(horus_emmc_confirm_intent, operation);
        if (!last_good.ok() || last_good.state != RootJobRecordState::complete_bytes ||
            !confirm.ok() || confirm.state != RootJobRecordState::complete_bytes ||
            !intent.ok() || intent.state != RootJobRecordState::complete_bytes || confirm.payload != intent.payload) { return {}; }
        const auto effect = read_effect(confirm.payload, (*session)->request().scope, release.horus_payloads()->target, true);
        if (effect.generation >= native::emmc_boot_max_generation || effect.generation + 1 != media.stable_generation) { return {}; }
        const auto other = slot == media.slots.begin() ? 1U : 0U;
        const auto& archive = release.bundle_identity();
        const Json expected{{"format", "sbk.edge.horus.emmc-last-good.v1"}, {"confirmed", Json::parse(confirm.payload)},
            {"stable_generation", media.stable_generation}, {"cid", media.cid}, {"running_slot", selected.slot},
            {"fallback_slot", media.slots[other].slot}, {"archive_job", hex(archive.job)}, {"archive_sha256", hex(archive.sha256)},
            {"archive_bytes", archive.bytes}, {"fit_partition_sha256", hex(slot->fit_partition_sha256)},
            {"rootfs_partition_sha256", hex(slot->rootfs_partition_sha256)}};
        if (last_good.payload == expected.dump()) { return last_good.payload; }
    } catch (...) {}
    return {};
}

HorusRootInstallResult run_horus_root_install(const native::EmmcBootPolicy& policy,
    const native::SignatureVerifiedRelease& release, const native::SignatureVerifiedRelease& archive, const ReleaseTarget& target,
    const RootConfigReservation& reservation, RootJobRecordSession& records, const std::function<bool()>& manager_ready,
    const UpdateWindow& window, const std::function<bool()>& maintenance) noexcept {
    HorusRootInstallResult out;
    try {
        const auto now = window.sample();
        constexpr std::array keys{horus_emmc_install_intent, horus_emmc_install_receipt,
            horus_emmc_arm_intent, horus_emmc_arm_receipt, horus_emmc_confirm_intent, horus_emmc_confirm_receipt, horus_emmc_last_good};
        const auto staged = release.artifact()->nodes();
        const auto retained = archive.artifact()->nodes();
        if (!now || !manager_ready || !release.horus_payloads() || release.retained_horus_evidence() ||
            !matching_job(reservation, records, release) || archive.bundle_identity() != release.bundle_identity() ||
            archive.rauc_manifest_sha256() != release.rauc_manifest_sha256() ||
            archive.document().sha256() != release.document().sha256() || !staged || !retained || staged->root == retained->root ||
            archive.check(window) != native::ReleaseVerifyError::none ||
            !has_records(records, keys)) { return out; }
        const auto operation = record_window(window, *now);
        const TrialContext context{target.hardware, target.config, target.data};
        const auto capacity = records.check(operation);
        if (!capacity.ok()) { out.journal_error = capacity.error; return out; }
        const auto prior = records.read(horus_emmc_install_receipt, operation);
        if (!prior.ok()) { out.journal_error = prior.error; return out; }
        if (prior.state == RootJobRecordState::complete_bytes) {
            const auto installed = read_install(release, reservation, records, operation);
            if (!installed || installed->context != context) { out.journal_error = RootJobRecordError::conflict; return out; }
            out.phase = HorusRootInstallPhase::receipt_recorded;
            return out;
        }
        auto persist = [&](const native::EmmcInstallDispatch& dispatch) {
            const auto& request = reservation.request();
            const auto& scope = records.request().scope;
            const auto boot_target = native::emmc_boot_name(release.horus_payloads()->target);
            if (!manager_ready() || !matching_job(reservation, records, release) || reservation.metadata_complete() ||
                archive.check(window) != native::ReleaseVerifyError::none ||
                request.source_slot != dispatch.source_slot || request.target.slot != dispatch.target_slot ||
                scope.target_slot != boot_target || scope.source_slot == scope.target_slot ||
                (scope.source_slot != "A" && scope.source_slot != "B")) { return false; }
            const auto result = records.put(horus_emmc_install_intent, dispatch_record(scope, release, dispatch, context).dump(), operation);
            out.journal_error = result.error;
            return result.ok();
        };
        auto media = native::install_emmc_inactive_pair(policy, release, target, persist, window, maintenance);
        out.extraction_error = media.extraction_error;
        out.media_error = media.error;
        if (!media.receipt) {
            if (media.effect_possible) { out.phase = HorusRootInstallPhase::interrupted; }
            return out;
        }
        out.phase = HorusRootInstallPhase::interrupted;
        if (!matching_job(reservation, records, release)) { return out; }
        const auto intent = dispatch_record(records.request().scope, release, media.receipt->dispatch, context);
        const Json receipt{{"format", "sbk.edge.horus.emmc-install-receipt.v3"}, {"intent", intent},
            {"fit_partition_sha256", hex(media.receipt->fit_partition_sha256)},
            {"rootfs_partition_sha256", hex(media.receipt->rootfs_partition_sha256)}};
        const auto result = records.put(horus_emmc_install_receipt, receipt.dump(), operation, RootJobRecordSpace::reserved_only);
        out.journal_error = result.error;
        if (result.ok()) { out.phase = HorusRootInstallPhase::installed; }
    } catch (...) {
        out.journal_error = RootJobRecordError::io_failed;
    }
    return out;
}

bool with_horus_install_receipt(const native::EmmcBootPolicy& policy, const native::SignatureVerifiedRelease& release,
    const RootConfigReservation& reservation, RootJobRecordSession& records,
    const std::function<bool(const native::ObservedLinuxBoot&)>& publish, const UpdateWindow& window) noexcept {
    try {
        const auto now = window.sample();
        if (!now || !matching_job(reservation, records, release) || !release.horus_payloads()) {
            std::fputs("horus install readback: job scope\n", stderr);
            return false;
        }
        const auto job = read_install(release, reservation, records, record_window(window, *now));
        if (!job) {
            std::fputs("horus install readback: durable receipt\n", stderr);
            return false;
        }
        return native::with_emmc_install_readback(policy, release, job->media, publish, window);
    } catch (...) {
        return false;
    }
}

std::optional<TrialBinding> capture_horus_trial_binding(const native::EmmcBootPolicy& policy,
    const native::SignatureVerifiedRelease& release, const RootConfigReservation& reservation,
    RootJobRecordSession& records, const UpdateWindow& window) noexcept {
    try {
        const auto now = window.sample();
        if (!now || !release.horus_payloads() || !reservation.metadata_complete() ||
            !matching_job(reservation, records, release) || release.check(window) != native::ReleaseVerifyError::none) { return {}; }
        const auto operation = record_window(window, *now);
        const auto job = read_install(release, reservation, records, operation);
        if (!job) { return {}; }
        const auto arm = records.read(horus_emmc_arm_receipt, operation);
        const auto intent = records.read(horus_emmc_arm_intent, operation);
        if (!arm.ok() || !intent.ok() || arm.state != RootJobRecordState::complete_bytes ||
            intent.state != RootJobRecordState::complete_bytes || arm.payload != intent.payload) { return {}; }
        const auto armed = read_effect(arm.payload, records.request().scope, release.horus_payloads()->target, false);
        const auto boot = native::capture_linux_emmc_boot(policy, window);
        if (!boot.boot || !boot.boot->facts().emmc) { return {}; }
        const auto& facts = boot.boot->facts();
        const auto& media = *facts.emmc;
        const auto& dispatch = job->media.dispatch;
        if (!media.selection.trial || media.selection.slot != armed.target || media.state.remaining_trials >= 2 ||
            armed.generation != dispatch.stable_generation || facts.boot == dispatch.boot || facts.boot == armed.boot ||
            facts.root_serial != dispatch.cid || facts.current_slot != dispatch.target_slot ||
            media.state.stable.generation != dispatch.stable_generation) { return {}; }
        return TrialBinding{release.bundle_identity().job, facts.boot, release.document().sha256(),
            job->context.hardware, job->context.config, job->context.data, 2U - media.state.remaining_trials, facts.current_slot};
    } catch (...) { return {}; }
}

HorusRootTrialResult run_horus_root_arm(const native::EmmcBootPolicy& policy,
    const native::SignatureVerifiedRelease& release, const RootConfigReservation& reservation,
    RootJobRecordSession& records, const UpdateWindow& window) noexcept {
    return run_trial(policy, release, reservation, records, nullptr, false, window);
}

HorusRootTrialResult run_horus_root_confirm(const native::EmmcBootPolicy& policy,
    const native::SignatureVerifiedRelease& release, const RootConfigReservation& reservation,
    RootJobRecordSession& records, TrialHealthGate& health, const UpdateWindow& window,
    const std::function<void()>& refresh_health) noexcept {
    return run_trial(policy, release, reservation, records, &health, false, window, refresh_health);
}

HorusRootTrialResult recover_horus_root_confirmation(const native::EmmcBootPolicy& policy,
    const native::SignatureVerifiedRelease& release, const RootConfigReservation& reservation,
    RootJobRecordSession& records, const UpdateWindow& window) noexcept {
    return run_trial(policy, release, reservation, records, nullptr, true, window);
}

std::shared_ptr<const RootBranchReleaseProof> HorusReleaseProofIssuer::issue(
    std::shared_ptr<const RootConfigReservation> metadata, std::shared_ptr<RootJobRecordSession> records,
    std::shared_ptr<const native::ObservedLinuxBoot> boot, std::shared_ptr<const native::HeldEmmcRetainedPair> retained,
    std::shared_ptr<const native::SignatureVerifiedRelease> release, RootBranchReleaseBoot kind,
    std::function<bool(const UpdateWindow&)> inputs, const UpdateWindow& window) noexcept {
    try {
        const auto now = window.sample();
        if (!now || !metadata || !records || !boot || !retained || !release || !release->horus_payloads() ||
            !inputs || !metadata->metadata_complete() || !matching_job(*metadata, *records, *release)) { return {}; }
        const auto operation = record_window(window, *now);
        const auto installed = read_install(*release, *metadata, *records, operation);
        if (!installed) { return {}; }
        const auto& receipt = installed->media;
        const auto& dispatch = receipt.dispatch;
        const auto& media = retained->facts();
        const auto& physical = boot->facts().emmc;
        const auto target = release->horus_payloads()->target;
        const auto index = target == native::EmmcBootSlot::a ? 0U : 1U;
        const auto& slot = media.slots[index];
        if (!physical || physical->selection.trial || physical->state.remaining_trials ||
            boot->facts().boot != media.boot || boot->facts().current_slot != media.running_slot ||
            physical->journal_sha256 != media.misc_sha256 || dispatch.boot == media.boot || dispatch.cid != media.cid ||
            !native::matches_emmc_install_target(boot->facts(), target, dispatch) ||
            dispatch.target_slot != slot.slot || slot.release_sha256 != release->document().sha256() ||
            slot.fit_partition_sha256 != receipt.fit_partition_sha256 || slot.rootfs_partition_sha256 != receipt.rootfs_partition_sha256) {
            return {};
        }
        const auto arm = records->read(horus_emmc_arm_receipt, operation);
        const auto arm_intent = records->read(horus_emmc_arm_intent, operation);
        if (!arm.ok() || arm.state != RootJobRecordState::complete_bytes || !arm_intent.ok() ||
            arm_intent.state != RootJobRecordState::complete_bytes || arm.payload != arm_intent.payload) { return {}; }
        const auto& scope = records->request().scope;
        const auto armed = read_effect(arm.payload, scope, target, false);
        if (armed.generation != dispatch.stable_generation || armed.boot != dispatch.boot ||
            armed.before != dispatch.misc_sha256 || armed.boot == media.boot) { return {}; }

        const auto confirm = records->read(horus_emmc_confirm_receipt, operation);
        const auto confirm_intent = records->read(horus_emmc_confirm_intent, operation);
        const auto last_good = records->read(horus_emmc_last_good, operation);
        if (!confirm.ok() || !confirm_intent.ok() || !last_good.ok()) { return {}; }
        if (kind == RootBranchReleaseBoot::target) {
            if (media.running_slot != dispatch.target_slot || confirm.state != RootJobRecordState::complete_bytes ||
                confirm_intent.state != RootJobRecordState::complete_bytes || confirm.payload != confirm_intent.payload ||
                last_good.state != RootJobRecordState::complete_bytes) { return {}; }
            const auto confirmed = read_effect(confirm.payload, scope, target, true);
            const auto expected = last_good_record(scope, *release, receipt, confirmed);
            if (confirmed.boot == media.boot || confirmed.boot == armed.boot || confirmed.after != media.misc_sha256 ||
                confirmed.generation + 1 != media.stable_generation || !expected || *expected != last_good.payload) { return {}; }
        } else if (media.running_slot != dispatch.source_slot || media.stable_generation != armed.generation ||
            !media.consumed_trial_arm || *media.consumed_trial_arm != armed.after ||
            confirm.state != RootJobRecordState::unused_bytes || last_good.state != RootJobRecordState::unused_bytes) {
            return {};
        } else if (confirm_intent.state == RootJobRecordState::complete_bytes) {
            // A confirm intent may survive a failed stable-sector write.
            // Validate its identity while relying on the observed fallback journal.
            const auto pending = read_effect(confirm_intent.payload, scope, target, true);
            if (pending.generation != armed.generation || pending.boot == media.boot) { return {}; }
        }
        const auto live = [retained, release, inputs = std::move(inputs)](const UpdateWindow& work) {
            return retained->check(work) && release->check(work) == native::ReleaseVerifyError::none && inputs(work);
        };
        if (!live(window)) { return {}; }
        return std::shared_ptr<const RootBranchReleaseProof>(new RootBranchReleaseProof(
            std::move(metadata), std::move(records), std::move(boot), kind, live));
    } catch (...) {
        return {};
    }
}

} // namespace sbk::edge::update
