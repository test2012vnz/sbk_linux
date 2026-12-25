#pragma once

#include "config_branch_foreground.hpp"

#include <sbk_edge/update/horus_root_install.hpp>

#include <linux/magic.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/vfs.h>

namespace sbk::edge::manager::production_wan {
namespace boot = development::branch_foreground;
namespace native = platform::linux;

inline std::shared_ptr<const boot::BrokerDescriptor> revocation_descriptor(int fd) {
    struct stat metadata{};
    struct statfs filesystem{};
    const int flags = ::fcntl(fd, F_GETFL);
    if (fd <= STDERR_FILENO || flags < 0 || (flags & O_ACCMODE) != O_RDONLY ||
        !(flags & O_NONBLOCK) || ::fstat(fd, &metadata) || !S_ISFIFO(metadata.st_mode) ||
        metadata.st_uid != 0 || ::fstatfs(fd, &filesystem) || filesystem.f_type != PIPEFS_MAGIC ||
        ::fcntl(fd, F_SETFD, FD_CLOEXEC)) { return {}; }
    return std::make_shared<const boot::BrokerDescriptor>(fd);
}

inline bool root_present(const boot::BrokerDescriptor& revoke) noexcept {
    pollfd watcher{revoke.get(), POLLIN, 0};
    // Any data, hangup, invalid descriptor or interrupted poll fences writes.
    return ::poll(&watcher, 1, 0) == 0;
}

struct Archive {
    native::EmmcStorageVolume volume;
    std::string uuid;
};

inline Archive archive(const nlohmann::json& input) {
    boot::require(input.is_object() && input.size() == 3, "wan_archive_policy");
    const auto uuid = input.at("uuid").get<std::string>();
    boot::require(uuid.size() == 36, "wan_archive_uuid");
    return {{boot::emmc_partition(input.at("partition")), boot::path(input.at("mount"))}, uuid};
}

struct ConfirmedBoot {
    storage::ConfigInstalledSlot slot;
    std::unique_ptr<const native::HeldEmmcRetainedPair> media;
    std::unique_ptr<update::RootJobRecordStore> records;
};

// The installed pair can contain an older firmware that understands only WAN v1.
// Consult the authenticated, component-scoped storage declaration before issuing
// a v2 write lease. The current image also has to declare writer support.
inline bool supports_wan_schema2(const update::ReleaseManifest& manifest, bool writer) {
    if (!manifest.storage_support) { return false; }
    const auto& owners = manifest.storage_support->owners;
    const auto owner = std::ranges::find(owners, "manager.site", &update::OwnerStorageSupport::owner);
    if (owner == owners.end() || owner->component != "manager") { return false; }
    const auto network = std::ranges::find(owner->formats, "sbk.config.network", &update::StorageFormatSupport::id);
    return network != owner->formats.end() && network->read.minimum == 1 && network->read.maximum >= 2 &&
        (!writer || (network->write.minimum <= 2 && network->write.maximum >= 2));
}

inline std::optional<ConfirmedBoot> confirm(const Archive& provisioned, const boot::BootPolicy& policy,
    const linux::ConfigBranchNativeBootPaths& paths, const update::development::InstalledBootstrap& trust,
    const native::SignatureVerifiedRelease& current, const update::UpdateWindow& window) {
    const auto* emmc = std::get_if<native::EmmcBootPolicy>(&policy);
    if (!emmc || !trust.settings().slots || !current.horus_payloads() ||
        !supports_wan_schema2(current.document().manifest(), true)) { return {}; }
    const auto running = boot::capture_boot(policy, window);
    if (!running.boot || !running.boot->facts().emmc || running.boot->facts().emmc->selection.trial ||
        running.boot->facts().emmc->state.remaining_trials != 0) { return {}; }
    const auto context = linux::capture_root_install_context(paths.install_context, window);
    if (!context.context) { return {}; }
    const auto rows = context.context->slots();
    if (rows.size() != emmc->slots.size()) { return {}; }
    const auto active = std::ranges::find(rows, running.boot->facts().current_slot, &storage::ConfigInstalledSlot::slot);
    if (active == rows.end() || !active->job_id || !active->operation_id) { return {}; }
    const auto fallback = std::ranges::find_if(rows, [&](const auto& slot) { return slot.slot != active->slot; });
    const auto archived = update::development::resolve_installed_slot_archive(trust, *fallback,
        update::InstallationRole::fallback, window);
    if (!archived) { return {}; }
    const auto signed_fallback = update::development::verify_retained_slot_archive(trust.settings(),
        archived->stage_root, archived->identity, window);
    if (!signed_fallback.release || !supports_wan_schema2(signed_fallback.release->document().manifest(), false)) { return {}; }
    const bool active_a = active->slot == emmc->slots.front().id;
    const auto identity = native::capture_emmc_archive_identity(*running.boot, provisioned.volume, provisioned.uuid, window);
    if (!identity) { return {}; }
    auto files = native::open_emmc_archive_owner(*identity, "root-records");
    if (!files.ok()) { return {}; }
    auto records = std::make_unique<update::RootJobRecordStore>(std::move(files.files));
    auto media = native::measure_emmc_retained_pair(*emmc, active_a ? current : *signed_fallback.release,
        active_a ? *signed_fallback.release : current, window);
    const auto sample = window.sample();
    if (!media.media || !sample || media.media->facts().boot != running.boot->facts().boot ||
        media.media->facts().running_slot != active->slot) { return {}; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(window.deadline_ms - sample->monotonic_ms);
    if (!update::read_horus_last_good(media.media->facts(), current, *active, *records, {deadline, window.stop}) ||
        !media.media->check(window) || context.context->check(window) != native::ReleaseFilesError::none) { return {}; }
    return ConfirmedBoot{*active, std::move(media.media), std::move(records)};
}

class Lease final : public AdmissionLease {
public:
    Lease(ConfirmedBoot proof, std::shared_ptr<const ConfigBranchBootAuthority> selection,
        std::shared_ptr<const storage::BranchAbandonmentIndex> abandonment,
        std::shared_ptr<const boot::BrokerDescriptor> signal, update::UpdateWindow lifetime)
        : proof_(std::move(proof)), selection_(std::move(selection)), abandonment_(std::move(abandonment)),
          signal_(std::move(signal)), lifetime_(lifetime) {}

    bool valid() const noexcept override { return lifetime_.live() && root_present(*signal_); }

private:
    // Keep the misc, records and durable selection owner locks until the
    // ConfigOwner has quiesced, including on expiry/revocation.
    const ConfirmedBoot proof_;
    const std::shared_ptr<const ConfigBranchBootAuthority> selection_;
    const std::shared_ptr<const storage::BranchAbandonmentIndex> abandonment_;
    const std::shared_ptr<const boot::BrokerDescriptor> signal_;
    const update::UpdateWindow lifetime_;
};
}  // namespace sbk::edge::manager::production_wan
