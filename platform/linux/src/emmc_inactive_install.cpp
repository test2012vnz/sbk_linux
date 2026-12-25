#include <sbk_edge/platform/linux/emmc_inactive_install.hpp>
#include "emmc_slot_image.hpp"

#include <cstdio>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>

namespace sbk::edge::platform::linux {
bool matches_emmc_install_target(const LinuxBootFacts& facts, EmmcBootSlot target,
    const EmmcInstallDispatch& dispatch) noexcept {
    if (!facts.emmc || facts.root_serial != dispatch.cid) { return false; }
    const auto& media = *facts.emmc;
    const auto index = target == EmmcBootSlot::a ? 0U : 1U;
    if (media.slots[index].id != dispatch.target_slot ||
        (dispatch.layout && *dispatch.layout != media.slots[index])) { return false; }
    if (dispatch.layout && facts.boot != dispatch.boot) { return true; }
    return media.fit[index] == dispatch.fit && media.rootfs[index] == dispatch.rootfs;
}

namespace {
using namespace update_file_detail;
using emmc_image_detail::Region;

Fd open_partition(const EmmcBootFacts& boot, const EmmcBootPartition& location, ConfigBranchSlotDevice device,
                  int flags) {
    const auto path = "/dev/" + boot.disk_name + 'p' + std::to_string(location.number);
    auto fd = Fd(::open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat node{}, named{};
    std::uint64_t size{};
    need(fd.get() >= 0 && !::fstat(fd.get(), &node) && !::lstat(path.c_str(), &named) &&
        S_ISBLK(node.st_mode) && node.st_uid == 0 && node.st_nlink == 1 && !(node.st_mode & 0002U) &&
        node.st_dev == named.st_dev && node.st_ino == named.st_ino && node.st_rdev == named.st_rdev &&
        ::major(node.st_rdev) == device.major && ::minor(node.st_rdev) == device.minor &&
        !::ioctl(fd.get(), BLKGETSIZE64, &size) && size == location.sectors * emmc_boot_sector_bytes, Error::unsafe);
    return fd;
}

bool unchanged(const LinuxBootFacts& before, const LinuxBootFacts& after) {
    return before.emmc && after.emmc && before.boot == after.boot && before.current_slot == after.current_slot &&
        before.root_serial == after.root_serial && before.root_major == after.root_major && before.root_minor == after.root_minor &&
        before.emmc->disk_name == after.emmc->disk_name && before.emmc->selection == after.emmc->selection &&
        before.emmc->misc == after.emmc->misc && before.emmc->journal_sha256 == after.emmc->journal_sha256 &&
        before.emmc->fit == after.emmc->fit && before.emmc->rootfs == after.emmc->rootfs;
}

void verify_pair(const EmmcBootFacts& media, const EmmcSlotLayout& slot, std::size_t index,
                 const HorusSignedPayloads& signed_images, const EmmcInstallReceipt& installed,
                 Guard& guard, const Window& window, const std::function<void()>& progress = {}) {
    auto fit = open_partition(media, slot.fit, media.fit[index], O_RDONLY | O_DIRECT);
    auto rootfs = open_partition(media, slot.rootfs, media.rootfs[index], O_RDONLY | O_DIRECT);
    need(emmc_image_detail::verify_image(signed_images.fit, {fit.get(), 0, slot.fit.sectors * emmc_boot_sector_bytes},
            guard, window, progress) == installed.fit_partition_sha256 &&
        emmc_image_detail::verify_image(signed_images.rootfs, {rootfs.get(), 0, slot.rootfs.sectors * emmc_boot_sector_bytes},
            guard, window, progress) == installed.rootfs_partition_sha256, Error::component_hash);
}

EmmcRetainedSlot measure_pair_slot(const EmmcBootFacts& media, const EmmcSlotLayout& slot, std::size_t index,
    const SignatureVerifiedRelease& release, Guard& guard, const Window& window,
    const std::function<void()>& progress = {}) {
    const auto& images = release.horus_payloads();
    need(images && images->target == (index == 0 ? EmmcBootSlot::a : EmmcBootSlot::b) &&
        release.check(window) == ReleaseVerifyError::none, Error::signature_unavailable);
    auto fit = open_partition(media, slot.fit, media.fit[index], O_RDONLY | O_DIRECT);
    auto rootfs = open_partition(media, slot.rootfs, media.rootfs[index], O_RDONLY | O_DIRECT);
    return {slot.id, release.document().sha256(),
        emmc_image_detail::verify_image(images->fit, {fit.get(), 0, slot.fit.sectors * emmc_boot_sector_bytes},
            guard, window, progress),
        emmc_image_detail::verify_image(images->rootfs, {rootfs.get(), 0, slot.rootfs.sectors * emmc_boot_sector_bytes},
            guard, window, progress)};
}

struct TrialContext {
    const EmmcBootEffect* armed{};
    update::TrialHealthGate* health{};
    const std::function<void()>* refresh{};
};

EmmcBootEffectResult change_boot(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& release,
    const EmmcInstallReceipt& installed, TrialContext trial,
    const std::function<bool(const EmmcBootEffect&)>& persist_effect, const Window& window) noexcept {
    EmmcBootEffectResult out;
    try {
        Guard guard(window, 30000);
        const auto& signed_images = release.horus_payloads();
        need(!::geteuid() && signed_images && persist_effect && valid_emmc_boot_policy(policy), Error::invalid_policy);
        need(release.check(window) == ReleaseVerifyError::none, Error::signature_unavailable);
        const auto fresh = capture_linux_emmc_boot(policy, window);
        need(fresh.boot && fresh.boot->facts().emmc, Error::startup_mismatch);
        const auto& facts = fresh.boot->facts();
        const auto& media = *facts.emmc;
        const auto index = signed_images->target == EmmcBootSlot::a ? 0U : 1U;
        const auto& slot = policy.slots[index];
        const auto& original = installed.dispatch;
        need(matches_emmc_install_target(facts, signed_images->target, original) &&
            media.state.stable.generation == original.stable_generation &&
            media.selection.trial == (trial.armed != nullptr), Error::changed);
        const auto source = emmc_other_slot(signed_images->target) == EmmcBootSlot::a ? 0U : 1U;
        need(policy.slots[source].id == original.source_slot && media.state.stable.slot == emmc_other_slot(signed_images->target),
            Error::changed);
        auto misc = open_partition(media, policy.misc, media.misc, O_RDWR);
        need(!::flock(misc.get(), LOCK_EX | LOCK_NB), Error::unsafe);
        const auto journal = emmc_image_detail::read_boot_journal(misc.get(), guard, window);
        const auto before = emmc_image_detail::hash_boot_journal(journal);
        need(before == media.journal_sha256, Error::changed);
        std::array<EmmcBootSectorChange, 2> changes{};
        std::size_t change_count{};
        constexpr std::int64_t health_poll_ms = 200;
        std::int64_t next_health_poll{};
        const auto check_health = [&](const char* checkpoint) {
            (*trial.refresh)();
            const auto now = window.sample();
            need(now.has_value(), Error::window_closed);
            const auto health = trial.health->evaluate(*now);
            if (health.decision != update::TrialDecision::eligible) {
                out.retryable_health = health.decision == update::TrialDecision::waiting;
                std::fprintf(stderr, "horus confirm health: %s reason=%u sequence=%llu\n", checkpoint,
                    static_cast<unsigned>(health.reason), static_cast<unsigned long long>(health.sequence));
                need(false, Error::startup_mismatch);
            }
            next_health_poll = now->monotonic_ms + health_poll_ms;
        };
        std::function<void()> progress;
        if (trial.armed) {
            const auto& armed = *trial.armed;
            const auto& binding = trial.health->binding();
            need(media.selection.slot == signed_images->target && armed.boot == original.boot &&
                armed.target == signed_images->target && armed.generation == original.stable_generation &&
                armed.before == original.misc_sha256 && facts.boot != original.boot &&
                binding.boot == facts.boot && binding.job == release.bundle_identity().job &&
                binding.release == release.document().sha256() && binding.slot == slot.id &&
                media.state.remaining_trials < 2 && binding.attempt == 2U - media.state.remaining_trials, Error::changed);
            const auto ticket = encode_emmc_boot_record(EmmcBootRecordKind::trial, {armed.target, armed.generation});
            need(ticket && journal[2] == EmmcBootSector{} &&
                journal[3] == (media.state.remaining_trials == 1 ? *ticket : EmmcBootSector{}), Error::changed);
            auto reconstructed = journal;
            reconstructed[2] = reconstructed[3] = *ticket;
            need(emmc_image_detail::hash_boot_journal(reconstructed) == armed.after, Error::changed);
            const auto confirm = plan_emmc_trial_confirm(journal, media.selection);
            need(confirm.has_value(), Error::changed);
            changes[0] = *confirm;
            change_count = 1;
            need(trial.refresh && *trial.refresh, Error::invalid_policy);
            check_health("before_readback");
            progress = [&] {
                const auto now = window.sample();
                need(now.has_value(), Error::window_closed);
                if (now->monotonic_ms >= next_health_poll) { check_health("readback"); }
            };
        } else {
            need(facts.boot == original.boot && before == original.misc_sha256, Error::changed);
            const auto arm = plan_emmc_trial_arm(journal, media.selection, signed_images->target);
            need(arm.has_value(), Error::changed);
            changes = *arm;
            change_count = changes.size();
        }
        verify_pair(media, slot, index, *signed_images, installed, guard, window, progress);
        const auto proposal = std::span(changes).first(change_count);
        auto final_journal = journal;
        for (const auto& change : proposal) { final_journal[change.index] = change.value; }
        EmmcBootEffect effect{facts.boot, before, emmc_image_detail::hash_boot_journal(final_journal), signed_images->target,
            media.state.stable.generation};
        const auto check = [&](const char* checkpoint) {
            guard.live(window);
            const auto latest = capture_linux_emmc_boot(policy, window);
            need(latest.boot && unchanged(facts, latest.boot->facts()), Error::changed);
            need(release.check(window) == ReleaseVerifyError::none, Error::signature_unavailable);
            if (trial.armed) { check_health(checkpoint); }
        };
        check("before_intent");
        need(persist_effect(effect), Error::io);
        check("before_dispatch");
        out.effect_possible = true;
        emmc_image_detail::commit_boot_changes(misc.get(), journal, proposal, guard, window);
        out.readback = effect;
    } catch (const Fault& fault) {
        out.error = fault.error;
    } catch (...) {
        out.error = Error::io;
    }
    return out;
}
}

EmmcInactiveInstallResult install_emmc_inactive_pair(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& release,
    const update::ReleaseTarget& target,
    const std::function<bool(const EmmcInstallDispatch&)>& persist_dispatch, const Window& window,
    const std::function<bool()>& maintenance) noexcept {
    EmmcInactiveInstallResult out;
    try {
        Guard guard(window, 30000);
        const auto& payloads = release.horus_payloads();
        need(!::geteuid() && payloads && !release.retained_horus_evidence() && persist_dispatch &&
            valid_emmc_boot_policy(policy), Error::invalid_policy);
        need(release.check(window) == ReleaseVerifyError::none &&
            update::assess_release(release.document(), target).decision == update::CompatibilityDecision::compatible, Error::startup_mismatch);
        const auto extract = [&](HorusImage image, const std::function<void(int)>& consume) {
            out.extraction_error = release.with_horus_image(image, window, consume).error;
            need(out.extraction_error == ReleaseVerifyError::none, Error::signature_unavailable);
        };
        extract(HorusImage::fit, [](int) {});
        extract(HorusImage::rootfs, [](int) {});
        const auto boot = capture_linux_emmc_boot(policy, window);
        need(boot.boot != nullptr, boot.error == Error::none ? Error::startup_mismatch : boot.error);
        const auto& facts = boot.boot->facts();
        const auto& media = *facts.emmc;
        need(!media.selection.trial && media.state.remaining_trials == 0 &&
            media.state.stable.generation < emmc_boot_max_generation &&
            payloads->target == emmc_other_slot(media.selection.slot), Error::startup_mismatch);
        const auto slot = payloads->target == EmmcBootSlot::a ? 0U : 1U;
        const auto& layout = policy.slots[slot];
        const auto fit_capacity = layout.fit.sectors * emmc_boot_sector_bytes;
        const auto root_capacity = layout.rootfs.sectors * emmc_boot_sector_bytes;
        need(payloads->fit.bytes <= fit_capacity && payloads->rootfs.bytes <= root_capacity &&
            fit_capacity <= 24ULL * 1024 * 1024 && root_capacity <= 32ULL * 1024 * 1024 &&
            fit_capacity % 4096 == 0 && root_capacity % 4096 == 0, Error::invalid_policy);
        auto lease = open_partition(media, policy.misc, media.misc, O_RDONLY);
        need(!::flock(lease.get(), LOCK_EX | LOCK_NB), Error::unsafe);
        auto fit = open_partition(media, layout.fit, media.fit[slot], O_RDWR | O_EXCL | O_DIRECT);
        auto rootfs = open_partition(media, layout.rootfs, media.rootfs[slot], O_RDWR | O_EXCL | O_DIRECT);
        EmmcInstallDispatch dispatch{facts.boot, facts.root_serial, facts.current_slot, layout.id,
            media.state.stable.generation, media.journal_sha256, media.fit[slot], media.rootfs[slot], layout};
        auto recheck = [&] {
            guard.live(window);
            const auto sample = capture_linux_emmc_boot(policy, window);
            need(sample.boot && unchanged(facts, sample.boot->facts()), Error::changed);
            need(release.check(window) == ReleaseVerifyError::none, Error::signature_unavailable);
        };
        recheck();
        need(persist_dispatch(dispatch), Error::io);
        const auto check_write = [&] {
            need(!maintenance || maintenance(), Error::startup_mismatch);
            recheck();
        };
        check_write();
        out.effect_possible = true;
        const Region fit_region{fit.get(), 0, fit_capacity};
        const Region root_region{rootfs.get(), 0, root_capacity};
        extract(HorusImage::fit, [&](int fd) {
            check_write();
            emmc_image_detail::write_image(fd, payloads->fit, fit_region, guard, window);
        });
        extract(HorusImage::rootfs, [&](int fd) {
            check_write();
            emmc_image_detail::write_image(fd, payloads->rootfs, root_region, guard, window);
        });
        auto fit_digest = emmc_image_detail::verify_image(payloads->fit, fit_region, guard, window);
        auto root_digest = emmc_image_detail::verify_image(payloads->rootfs, root_region, guard, window);
        check_write();
        out.receipt = EmmcInstallReceipt{std::move(dispatch), fit_digest, root_digest};
    } catch (const Fault& fault) {
        out.error = fault.error;
    } catch (...) {
        out.error = Error::io;
    }
    return out;
}

EmmcBootEffectResult arm_emmc_installed_pair(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& release,
    const EmmcInstallReceipt& installed, const std::function<bool(const EmmcBootEffect&)>& persist,
    const Window& window) noexcept {
    return change_boot(policy, release, installed, {}, persist, window);
}

EmmcBootEffectResult confirm_emmc_installed_pair(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& release,
    const EmmcInstallReceipt& installed, const EmmcBootEffect& armed, update::TrialHealthGate& health,
    const std::function<bool(const EmmcBootEffect&)>& persist, const Window& window,
    const std::function<void()>& refresh_health) noexcept {
    return change_boot(policy, release, installed, {&armed, &health, &refresh_health}, persist, window);
}

bool readback_emmc_confirmed_pair(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& release,
    const EmmcInstallReceipt& installed, const EmmcBootEffect& expected, const Window& window) noexcept {
    try {
        Guard guard(window, 30000);
        const auto& images = release.horus_payloads();
        if (::geteuid() || !images || expected.target != images->target ||
            expected.generation != installed.dispatch.stable_generation || expected.generation >= emmc_boot_max_generation ||
            expected.boot == installed.dispatch.boot || release.check(window) != ReleaseVerifyError::none) { return false; }
        const auto start = capture_linux_emmc_boot(policy, window);
        if (!start.boot || !start.boot->facts().emmc) { return false; }
        const auto& facts = start.boot->facts();
        const auto& media = *facts.emmc;
        const auto slot = images->target == EmmcBootSlot::a ? 0U : 1U;
        if (facts.boot == expected.boot || facts.boot == installed.dispatch.boot ||
            facts.current_slot != installed.dispatch.target_slot || media.state.stable.generation != expected.generation + 1 ||
            media.selection.trial || media.selection.slot != expected.target || media.journal_sha256 != expected.after ||
            !matches_emmc_install_target(facts, images->target, installed.dispatch)) { return false; }
        auto misc = open_partition(media, policy.misc, media.misc, O_RDONLY);
        if (::flock(misc.get(), LOCK_EX | LOCK_NB)) { return false; }
        verify_pair(media, policy.slots[slot], slot, *images, installed, guard, window);
        const auto finish = capture_linux_emmc_boot(policy, window);
        return finish.boot && unchanged(facts, finish.boot->facts()) && release.check(window) == ReleaseVerifyError::none;
    } catch (...) {
        return false;
    }
}

bool with_emmc_install_readback(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& release,
    const EmmcInstallReceipt& installed, const std::function<bool(const ObservedLinuxBoot&)>& publish,
    const Window& window) noexcept {
    try {
        Guard guard(window, 30000);
        const auto& images = release.horus_payloads();
        if (::geteuid() || !publish || !images || release.check(window) != ReleaseVerifyError::none) { return false; }
        const auto before = capture_linux_emmc_boot(policy, window);
        if (!before.boot || !before.boot->facts().emmc) { return false; }
        const auto& facts = before.boot->facts();
        const auto& media = *facts.emmc;
        const auto slot = images->target == EmmcBootSlot::a ? 0U : 1U;
        const auto& dispatch = installed.dispatch;
        if (media.selection.trial || media.state.remaining_trials != 0 || media.selection.slot == images->target ||
            facts.current_slot != dispatch.source_slot || media.state.stable.generation != dispatch.stable_generation ||
            media.journal_sha256 != dispatch.misc_sha256 ||
            !matches_emmc_install_target(facts, images->target, dispatch)) { return false; }
        auto misc = open_partition(media, policy.misc, media.misc, O_RDONLY);
        if (::flock(misc.get(), LOCK_EX | LOCK_NB)) { return false; }
        const auto locked = capture_linux_emmc_boot(policy, window);
        if (!locked.boot || !unchanged(facts, locked.boot->facts())) { return false; }
        verify_pair(media, policy.slots[slot], slot, *images, installed, guard, window);
        const auto fresh = capture_linux_emmc_boot(policy, window);
        if (!fresh.boot || !unchanged(facts, fresh.boot->facts()) || release.check(window) != ReleaseVerifyError::none ||
            !publish(*fresh.boot)) { return false; }
        const auto after = capture_linux_emmc_boot(policy, window);
        return after.boot && unchanged(facts, after.boot->facts()) && release.check(window) == ReleaseVerifyError::none;
    } catch (...) {
        return false;
    }
}

struct HeldEmmcRetainedPair::Impl {
    EmmcBootPolicy policy;
    LinuxBootFacts boot;
    Fd lease;
    Guard guard;
    EmmcRetainedPair facts;
    bool fenced{};
};

HeldEmmcRetainedPair::HeldEmmcRetainedPair(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
HeldEmmcRetainedPair::~HeldEmmcRetainedPair() = default;
const EmmcRetainedPair& HeldEmmcRetainedPair::facts() const noexcept { return impl_->facts; }

bool HeldEmmcRetainedPair::check(const Window& window) const noexcept {
    if (impl_->fenced) { return false; }
    try {
        impl_->guard.live(window);
        const auto current = capture_linux_emmc_boot(impl_->policy, window);
        if (current.boot && unchanged(impl_->boot, current.boot->facts())) {
            impl_->guard.live(window);
            return true;
        }
    } catch (...) {}
    impl_->fenced = true;
    return false;
}

EmmcRetainedResult measure_emmc_retained_pair(const EmmcBootPolicy& policy, const SignatureVerifiedRelease& slot_a,
    const SignatureVerifiedRelease& slot_b, const Window& window) noexcept {
    try {
        Guard guard(window, 30000);
        need(!::geteuid(), Error::unsafe);
        const auto before = capture_linux_emmc_boot(policy, window);
        need(before.boot && before.boot->facts().emmc, Error::startup_mismatch);
        const auto& facts = before.boot->facts();
        const auto& emmc = *facts.emmc;
        need(!emmc.selection.trial && emmc.state.remaining_trials == 0, Error::startup_mismatch);
        auto lease = open_partition(emmc, policy.misc, emmc.misc, O_RDONLY);
        need(!::flock(lease.get(), LOCK_EX | LOCK_NB), Error::unsafe);
        const auto locked = capture_linux_emmc_boot(policy, window);
        need(locked.boot && unchanged(facts, locked.boot->facts()), Error::changed);
        EmmcRetainedPair result{facts.boot, facts.root_serial, facts.current_slot, emmc.state.stable.generation,
            emmc.journal_sha256, {measure_pair_slot(emmc, policy.slots[0], 0, slot_a, guard, window),
                                  measure_pair_slot(emmc, policy.slots[1], 1, slot_b, guard, window)}, {}};
        const auto journal = emmc_image_detail::read_boot_journal(lease.get(), guard, window);
        need(emmc_image_detail::hash_boot_journal(journal) == emmc.journal_sha256, Error::changed);
        result.consumed_trial_arm = emmc_image_detail::consumed_arm_digest(journal, emmc.selection);
        const auto after = capture_linux_emmc_boot(policy, window);
        need(after.boot && unchanged(facts, after.boot->facts()) && slot_a.check(window) == ReleaseVerifyError::none &&
            slot_b.check(window) == ReleaseVerifyError::none, Error::changed);
        auto held = std::make_unique<HeldEmmcRetainedPair::Impl>(
            HeldEmmcRetainedPair::Impl{policy, facts, std::move(lease), std::move(guard), std::move(result)});
        return {Error::none, std::unique_ptr<const HeldEmmcRetainedPair>(new HeldEmmcRetainedPair(std::move(held)))};
    } catch (const Fault& fault) {
        return {fault.error, {}};
    } catch (...) {
        return {Error::io, {}};
    }
}

EmmcBootEffectResult change_emmc_factory_recovery(const EmmcBootPolicy& policy,
    const SignatureVerifiedRelease& slot_a, const SignatureVerifiedRelease& slot_b, const EmmcRetainedPair& source,
    const std::optional<EmmcBootEffect>& armed, const std::function<bool()>& admit_current,
    const std::function<bool(const EmmcBootEffect&)>& persist_intent, const Window& window) noexcept {
    EmmcBootEffectResult result;
    try {
        Guard guard(window, 30000);
        need(!::geteuid() && valid_emmc_boot_policy(policy) && admit_current && persist_intent, Error::invalid_policy);
        const auto observed = capture_linux_emmc_boot(policy, window);
        need(observed.boot && observed.boot->facts().emmc, Error::startup_mismatch);
        const auto& facts = observed.boot->facts();
        const auto& media = *facts.emmc;
        const auto confirming = armed.has_value();
        need(source.running_slot == policy.slots[1].id && source.cid == facts.root_serial &&
            media.state.stable.slot == EmmcBootSlot::b && media.state.stable.generation == source.stable_generation &&
            media.selection == EmmcBootSelection{confirming ? EmmcBootSlot::a : EmmcBootSlot::b, confirming}, Error::changed);
        auto misc = open_partition(media, policy.misc, media.misc, O_RDWR);
        need(!::flock(misc.get(), LOCK_EX | LOCK_NB), Error::unsafe);
        const auto journal = emmc_image_detail::read_boot_journal(misc.get(), guard, window);
        const auto before = emmc_image_detail::hash_boot_journal(journal);
        need(before == media.journal_sha256, Error::changed);
        EmmcTrialTickets changes{};
        std::size_t count{};
        if (confirming) {
            need(armed->target == EmmcBootSlot::a && armed->boot == source.boot && facts.boot != source.boot &&
                armed->before == source.misc_sha256 && armed->generation == source.stable_generation &&
                media.state.remaining_trials < 2, Error::changed);
            const auto ticket = encode_emmc_boot_record(EmmcBootRecordKind::trial, {EmmcBootSlot::a, armed->generation});
            need(ticket && journal[2] == EmmcBootSector{} &&
                journal[3] == (media.state.remaining_trials == 1 ? *ticket : EmmcBootSector{}), Error::changed);
            auto original = journal;
            original[2] = original[3] = *ticket;
            need(emmc_image_detail::hash_boot_journal(original) == armed->after, Error::changed);
            const auto change = plan_emmc_trial_confirm(journal, media.selection);
            need(change.has_value(), Error::changed);
            changes[0] = *change;
            count = 1;
        } else {
            need(facts.boot == source.boot && before == source.misc_sha256, Error::changed);
            const auto arm = plan_emmc_trial_arm(journal, media.selection, EmmcBootSlot::a);
            need(arm.has_value(), Error::changed);
            changes = *arm;
            count = changes.size();
        }

        const auto check_admission = [&](const char* checkpoint) {
            if (!admit_current()) {
                std::fprintf(stderr, "horus recovery admission: %s\n", checkpoint);
                need(false, Error::startup_mismatch);
            }
        };
        const auto guard_current = [&](const char* checkpoint) {
            guard.live(window);
            const auto fresh = capture_linux_emmc_boot(policy, window);
            need(fresh.boot && unchanged(facts, fresh.boot->facts()) &&
                slot_a.check(window) == ReleaseVerifyError::none && slot_b.check(window) == ReleaseVerifyError::none,
                Error::changed);
            check_admission(checkpoint);
        };
        constexpr std::int64_t recovery_poll_ms = 200;
        std::int64_t next_poll{};
        std::function<void()> progress;
        if (confirming) {
            progress = [&] {
                const auto now = window.sample();
                need(now.has_value(), Error::window_closed);
                if (now->monotonic_ms < next_poll) { return; }
                check_admission("readback");
                next_poll = now->monotonic_ms + recovery_poll_ms;
            };
        }
        const std::array<const SignatureVerifiedRelease*, 2> releases{&slot_a, &slot_b};
        for (std::size_t index = 0; index < releases.size(); ++index) {
            const auto measured = measure_pair_slot(media, policy.slots[index], index, *releases[index], guard, window, progress);
            const auto& expected = source.slots[index];
            need(measured.slot == expected.slot && measured.release_sha256 == expected.release_sha256 &&
                measured.fit_partition_sha256 == expected.fit_partition_sha256 &&
                measured.rootfs_partition_sha256 == expected.rootfs_partition_sha256, Error::changed);
        }
        const auto proposal = std::span(changes).first(count);
        auto after = journal;
        for (const auto& change : proposal) { after[change.index] = change.value; }
        const EmmcBootEffect effect{facts.boot, before, emmc_image_detail::hash_boot_journal(after), EmmcBootSlot::a,
            source.stable_generation};
        guard_current("before_intent");
        need(persist_intent(effect), Error::io);
        guard_current("before_dispatch");
        result.effect_possible = true;
        emmc_image_detail::commit_boot_changes(misc.get(), journal, proposal, guard, window);
        result.readback = effect;
    } catch (const Fault& fault) {
        result.error = fault.error;
    } catch (...) {
        result.error = Error::io;
    }
    return result;
}

} // namespace sbk::edge::platform::linux
