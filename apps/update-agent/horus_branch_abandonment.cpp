#include <sbk_edge/update/development/horus_root_pipeline.hpp>
#include <sbk_edge/update/development/root_branch_policy.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>

#include <algorithm>
#include <fcntl.h>
#include <openssl/evp.h>
#include <set>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::update::development {
namespace {
namespace native = platform::linux;
using Json = nlohmann::json;
using native::ReleaseFilesError;
using storage::StoreOutcome;

template<class Bytes>
std::string hex(const Bytes& value) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string output;
    output.reserve(value.size() * 2);
    for (const auto byte : value) {
        output += digits[byte >> 4U];
        output += digits[byte & 15U];
    }
    return output;
}

std::string sha256(std::string_view bytes) {
    Digest digest{};
    unsigned size{};
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 || size != digest.size()) {
        throw std::runtime_error("Horus B8 evidence hash");
    }
    return hex(digest);
}

class StageCancellation final {
public:
    explicit StageCancellation(const std::filesystem::path& stage)
        : lock_path_(stage.parent_path() / (stage.filename().string() + ".ota-lock")),
          receipt_path_{stage.parent_path(), stage.filename().string() + ".ota-job", 0},
          lock_(::open(lock_path_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)) {}
    ~StageCancellation() { if (lock_ >= 0) { (void)::close(lock_); } }
    StageCancellation(const StageCancellation&) = delete;
    StageCancellation& operator=(const StageCancellation&) = delete;

    bool acquire(const PinnedRootBranchPlan& plan, const native::ArtifactIdentity& artifact, const UpdateWindow& window) {
        if (lock_ < 0 || !same_lock() || ::flock(lock_, LOCK_EX | LOCK_NB)) { return false; }
        receipt_ = native::read_pinned_configuration(receipt_path_, window).configuration;
        if (!receipt_ || plan.plan.job_id != hex(artifact.job)) { return false; }
        const auto actual = Json::parse(receipt_->bytes());
        const Json expected{{"format", "sbk.edge.cow-staged-job.v1"}, {"job", plan.plan.job_id},
            {"bundle_sha256", hex(artifact.sha256)}, {"bundle_bytes", artifact.bytes},
            {"plan_sha256", sha256(plan.input->bytes())}, {"phase", "cancelled"}};
        return actual == expected && check(window);
    }

    bool check(const UpdateWindow& window) const noexcept {
        return receipt_ && same_lock() && receipt_->check(window) == ReleaseFilesError::none;
    }
    std::string_view bytes() const noexcept { return receipt_->bytes(); }
private:
    bool same_lock() const noexcept {
        struct stat held{}, named{};
        return !::fstat(lock_, &held) && !::lstat(lock_path_.c_str(), &named) && S_ISREG(held.st_mode) &&
            held.st_uid == 0 && held.st_gid == 0 && (held.st_mode & 07777U) == 0600 &&
            held.st_nlink == 1 && held.st_size == 0 && held.st_dev == named.st_dev && held.st_ino == named.st_ino;
    }

    const std::filesystem::path lock_path_;
    const native::ProtectedFileLocation receipt_path_;
    const int lock_;
    std::shared_ptr<const native::PinnedConfiguration> receipt_;
};

class HorusSources final : public BranchAbandonmentSources {
public:
    HorusSources(const HorusStoragePolicy& policy, const InstalledBootstrap& bootstrap, RootJobRecordStore& records,
        const PinnedRootBranchPlan& plan, const BranchPreEffectRequest& request, const native::ArtifactIdentity& artifact,
        const UpdateWindow& window)
        : policy_(policy), bootstrap_(bootstrap), records_(records), plan_(plan), request_(request),
          artifact_(artifact), window_(window) {}

    bool live() const noexcept override { return window_.live(); }
    std::optional<std::string> verify_unstarted(const storage::ConfigBranchForkPlan&,
        const RootConfigPublicationResult&, storage::FileOperation) override { return {}; }

    std::optional<std::string> verify_pre_effect(const storage::ConfigBranchForkPlan& plan,
        const RootConfigPublicationResult& metadata, const BranchPreEffectRequest& request,
        storage::FileOperation operation) override {
        if (plan != plan_.plan || request.metadata_id != request_.metadata_id || request.records != request_.records ||
            !metadata.context || metadata.context->slots.size() != 2 || !metadata.selection ||
            !plan_.input || plan_.input->check(window_) != ReleaseFilesError::none ||
            bootstrap_.check(window_) != ReleaseFilesError::none) { return {}; }
        if (!media_ && !acquire(*metadata.context)) { return {}; }
        const auto& physical = media_->facts();
        if (*metadata.context != *context_ ||
            !stage_->check(window_) || !media_->check(window_) ||
            std::ranges::any_of(owners_, [](const auto& owner) { return !owner->check_root().ok(); })) { return {}; }
        const auto active = slots_[0].slot == physical.running_slot ? 0U : 1U;
        const auto other = 1U - active;
        const auto pair = native::verify_installed_pair(files_[active], releases_[active], files_[other], releases_[other], window_);
        if (!pair.pair) { return {}; }
        const auto boot = capture_horus_storage(policy_, bootstrap_.settings(), window_);
        if (!boot || physical.boot != boot->facts().boot) { return {}; }
        const auto current = pair.pair->current().config_branch_slot_reader(window_);
        const auto fallback = pair.pair->fallback().config_branch_slot_reader(window_);
        if (!current.device || !fallback.device || pair.pair->current().check_config_branch_reader(window_, true, true) != ReleaseFilesError::none ||
            pair.pair->fallback().check_config_branch_reader(window_, true, true) != ReleaseFilesError::none) { return {}; }
        const std::array devices{native::BootSlotDevice{slots_[active].slot, *current.device},
                                 native::BootSlotDevice{slots_[other].slot, *fallback.device}};
        if (boot->check_slot_devices(devices, window_) != ReleaseFilesError::none) { return {}; }
        const auto last_good = read_horus_last_good(physical, *releases_[active], slots_[active], records_, operation);
        if (!last_good || !media_->check(window_) || !stage_->check(window_)) { return {}; }
        Json slots = Json::array();
        for (const auto& slot : physical.slots) {
            slots.push_back({{"slot", slot.slot}, {"release", hex(slot.release_sha256)},
                {"fit", hex(slot.fit_partition_sha256)}, {"rootfs", hex(slot.rootfs_partition_sha256)}});
        }
        return sha256(Json{{"format", "sbk.edge.horus.b8-retention.v1"}, {"cid", physical.cid},
            {"stable_generation", physical.stable_generation}, {"running_slot", physical.running_slot},
            {"misc_sha256", hex(physical.misc_sha256)}, {"slots", std::move(slots)}, {"last_good", sha256(*last_good)},
            {"stage_cancellation", sha256(stage_->bytes())}, {"selection", metadata.selection->sha256()}}.dump());
    }

private:
    bool acquire(const storage::ConfigInstallContext& context) {
        const auto& trust = bootstrap_.settings();
        if (!trust.slots || trust.candidate_stage.parent_path() != policy_.stage.mount) { return false; }
        const auto boot = capture_horus_storage(policy_, trust, window_);
        if (!boot || !boot->facts().emmc || boot->facts().emmc->selection.trial) { return false; }
        stage_ = std::make_unique<StageCancellation>(trust.candidate_stage);
        if (!stage_->acquire(plan_, artifact_, window_)) { return false; }

        std::set<std::filesystem::path> locked;
        for (const auto& slot : *trust.slots) {
            const auto path = slot.record_root.lexically_relative(policy_.archive.mount);
            if (path.empty() || path == "." || *path.begin() == "..") { return false; }
            for (const auto& root : {slot.retained_stage_root, slot.record_root}) {
                if (locked.insert(root).second) {
                    auto owner = native::open_existing_durable_files(root);
                    if (!owner.ok()) { return false; }
                    owners_.push_back(std::move(owner.files));
                }
            }
        }

        for (std::size_t index = 0; index < slots_.size(); ++index) {
            const auto& id = policy_.boot.slots[index].id;
            const auto installed = std::ranges::find(context.slots, id, &storage::ConfigInstalledSlot::slot);
            if (installed == context.slots.end()) { return false; }
            const auto role = id == boot->facts().current_slot ? InstallationRole::current : InstallationRole::fallback;
            auto archived = resolve_installed_slot_archive(bootstrap_, *installed, role, window_);
            if (!archived) { return false; }
            auto signed_release = verify_retained_slot_archive(trust, archived->stage_root, archived->identity, window_);
            if (!signed_release.release) { return false; }
            slots_[index] = *installed;
            files_[index] = std::move(archived->files);
            releases_[index] = std::move(signed_release.release);
        }
        auto measured = native::measure_emmc_retained_pair(policy_.boot, *releases_[0], *releases_[1], window_);
        if (!measured.media || measured.media->facts().boot != boot->facts().boot ||
            measured.media->facts().running_slot != boot->facts().current_slot) { return false; }
        media_ = std::move(measured.media);
        context_ = context;
        return true;
    }

    const HorusStoragePolicy& policy_;
    const InstalledBootstrap& bootstrap_;
    RootJobRecordStore& records_;
    const PinnedRootBranchPlan& plan_;
    const BranchPreEffectRequest& request_;
    const native::ArtifactIdentity& artifact_;
    const UpdateWindow& window_;
    std::unique_ptr<StageCancellation> stage_;
    std::vector<std::unique_ptr<platform::DurableFiles>> owners_;
    std::optional<storage::ConfigInstallContext> context_;
    std::array<storage::ConfigInstalledSlot, 2> slots_;
    std::array<native::ReleaseFilesPolicy, 2> files_;
    std::array<std::shared_ptr<const native::SignatureVerifiedRelease>, 2> releases_;
    std::unique_ptr<const native::HeldEmmcRetainedPair> media_;
};
} // namespace

storage::ConfigBranchRegistryResult run_horus_pre_effect_abandonment(const HorusStoragePolicy& policy,
    const InstalledBootstrap& bootstrap, RootConfigPublisher& publisher, RootJobRecordStore& records,
    const storage::ConfigBranchRegistryState& registry, const PinnedRootBranchPlan& plan, const BranchPreEffectRequest& request,
    const native::ArtifactIdentity& artifact, const UpdateWindow& window, storage::FileOperation operation,
    const RootBranchAbandonment::ManagerApply& manager) {
    const auto index = publisher.abandonment_index();
    if (!index || records.abandonment_index() != index || !plan.input ||
        plan.input->check(window) != ReleaseFilesError::none || hex(artifact.job) != plan.plan.job_id) {
        return {StoreOutcome::invalid_input};
    }
    HorusSources sources(policy, bootstrap, records, plan, request, artifact, window);
    return RootBranchAbandonment(publisher, records, index, sources).run_pre_effect(registry, plan.plan, request, operation, manager);
}
} // namespace sbk::edge::update::development
