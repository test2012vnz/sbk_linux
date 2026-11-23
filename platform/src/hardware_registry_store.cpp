#include <sbk_edge/platform/hardware_registry_store.hpp>

#include <limits>

namespace sbk::edge::platform {
using namespace domain;

std::optional<std::uint64_t> next_status_revision(std::uint64_t current) noexcept {
    if (current == 0 || current == std::numeric_limits<std::uint64_t>::max()) { return std::nullopt; }
    return current + 1;
}

std::optional<RegistryError> HardwareRegistryStore::publish_initial(
    std::shared_ptr<const HardwareRegistry> registry, const StatusUpdate& update, MonotonicTime now) {
    if (!registry) { return RegistryError::invalid_profile; }
    auto built = build_status_snapshot(*registry, update, 1, now);
    if (!built.successful()) { return built.error; }
    auto view = std::shared_ptr<const HardwareViewEnvelope>(new HardwareViewEnvelope(std::move(registry), std::move(built.snapshot)));
    std::lock_guard lock(writer_mutex_);
    if (closed_) { return RegistryError::store_closed; }
    if (current_.load()) { return RegistryError::already_published; }
    current_.store(std::move(view));
    return std::nullopt;
}

std::optional<RegistryError> HardwareRegistryStore::update_status(
    const StatusUpdate& update, std::uint64_t expected_revision, MonotonicTime now) {
    const auto previous = current_.load();
    if (!previous) { return RegistryError::store_closed; }
    if (update.version != previous->registry().version()) { return RegistryError::registry_version_mismatch; }
    if (expected_revision != previous->status().revision()) { return RegistryError::status_revision_conflict; }
    const auto revision = next_status_revision(expected_revision);
    if (!revision) { return RegistryError::status_revision_exhausted; }
    auto built = build_status_snapshot(previous->registry(), update, *revision, now);
    if (!built.successful()) { return built.error; }
    if (update.observed_at < previous->status().observed_at() ||
        !lifecycle_transition_allowed(previous->status().lifecycle(), update.lifecycle)) { return RegistryError::invalid_status; }
    for (const auto& status : built.snapshot->resources()) {
        const auto* old = previous->status().find(status.key);
        if (!old || status.observed_at < old->observed_at ||
            (old->last_progress_at && (!status.last_progress_at || *status.last_progress_at < *old->last_progress_at))) {
            return RegistryError::invalid_status;
        }
    }
    auto view = std::shared_ptr<const HardwareViewEnvelope>(
        new HardwareViewEnvelope(previous->registry_, std::move(built.snapshot)));
    std::lock_guard lock(writer_mutex_);
    if (closed_) { return RegistryError::store_closed; }
    if (current_.load() != previous) { return RegistryError::status_revision_conflict; }
    current_.store(std::move(view));
    return std::nullopt;
}

std::shared_ptr<const HardwareViewEnvelope> HardwareRegistryStore::acquire() const noexcept { return current_.load(); }
std::shared_ptr<const HardwareViewEnvelope> HardwareRegistryStore::acquire(RegistryVersion expected) const noexcept {
    auto view = acquire();
    return view && view->registry().version() == expected ? view : nullptr;
}
void HardwareRegistryStore::close() noexcept {
    std::shared_ptr<const HardwareViewEnvelope> previous;
    {
        std::lock_guard lock(writer_mutex_);
        closed_ = true;
        previous = current_.exchange(nullptr);
    }
    // Release outside the state lock. Views never own I/O resources.
}

}  // namespace sbk::edge::platform
