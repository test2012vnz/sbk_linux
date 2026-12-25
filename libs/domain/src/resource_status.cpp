#include <sbk_edge/domain/resource_status.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace sbk::edge::domain {
namespace {
bool valid_availability(Availability value) {
    return value == Availability::unknown || value == Availability::available ||
        value == Availability::unavailable || value == Availability::not_applicable;
}
bool valid_health(ResourceHealth value) {
    return value == ResourceHealth::not_started || value == ResourceHealth::starting ||
        value == ResourceHealth::healthy || value == ResourceHealth::degraded ||
        value == ResourceHealth::failed || value == ResourceHealth::stopped || value == ResourceHealth::not_applicable;
}
bool valid_lifecycle(RuntimeLifecycle value) {
    return value == RuntimeLifecycle::created || value == RuntimeLifecycle::starting ||
        value == RuntimeLifecycle::running || value == RuntimeLifecycle::degraded || value == RuntimeLifecycle::stopping ||
        value == RuntimeLifecycle::stopped || value == RuntimeLifecycle::failed;
}
bool valid_reason(const std::optional<ResourceErrorCode>& reason) {
    return !reason || std::string_view(resource_error_code_name(*reason)) != "unknown";
}
bool recent(MonotonicTime timestamp, MonotonicTime now, MonotonicDuration max_age) noexcept {
    return timestamp >= MonotonicTime{} && now >= timestamp && max_age > MonotonicDuration::zero() &&
        now - timestamp <= max_age;
}
}  // namespace

StatusUpdate initial_status(const HardwareRegistry& registry, MonotonicTime now) {
    StatusUpdate update;
    update.version = registry.version();
    update.observed_at = now;
    update.resources.reserve(registry.entries().size());
    for (const auto& item : registry.entries()) {
        ResourceStatus status;
        status.key = item.key;
        status.observed_at = now;
        if (item.outcome == ResolutionOutcome::not_declared) {
            status.availability = Availability::not_applicable;
            status.health = ResourceHealth::not_applicable;
        } else if (item.outcome == ResolutionOutcome::unresolved) {
            status.availability = Availability::unavailable;
            status.reason = item.reason;
        } else if (item.binding) {
            status.simulated_link = item.binding->simulated_link;
        }
        update.resources.push_back(std::move(status));
    }
    return update;
}

bool lifecycle_transition_allowed(RuntimeLifecycle from, RuntimeLifecycle to) noexcept {
    if (!valid_lifecycle(from) || !valid_lifecycle(to)) { return false; }
    if (from == to) { return true; }
    switch (from) {
        case RuntimeLifecycle::created:
            return to == RuntimeLifecycle::starting || to == RuntimeLifecycle::stopping || to == RuntimeLifecycle::failed;
        case RuntimeLifecycle::starting:
            return to == RuntimeLifecycle::running || to == RuntimeLifecycle::degraded ||
                to == RuntimeLifecycle::stopping || to == RuntimeLifecycle::failed;
        case RuntimeLifecycle::running:
        case RuntimeLifecycle::degraded:
            return to == RuntimeLifecycle::running || to == RuntimeLifecycle::degraded ||
                to == RuntimeLifecycle::stopping || to == RuntimeLifecycle::failed;
        case RuntimeLifecycle::stopping: return to == RuntimeLifecycle::stopped || to == RuntimeLifecycle::failed;
        case RuntimeLifecycle::stopped:
        case RuntimeLifecycle::failed: return false;
    }
    return false;
}

ResourceStatusSnapshot::ResourceStatusSnapshot(const StatusUpdate& update, std::uint64_t revision)
    : data_([&update] {
        auto copy = update;
        const auto by_key = [](const auto& a, const auto& b) { return a.key < b.key; };
        if (!std::is_sorted(copy.resources.begin(), copy.resources.end(), by_key)) {
            std::sort(copy.resources.begin(), copy.resources.end(), by_key);
        }
        return copy;
    }()), revision_(revision) {}

const ResourceStatus* ResourceStatusSnapshot::find(const ResourceKey& key) const noexcept {
    const auto found = std::lower_bound(data_.resources.begin(), data_.resources.end(), key,
        [](const auto& item, const auto& lookup) { return item.key < lookup; });
    return found != data_.resources.end() && found->key == key ? &*found : nullptr;
}
bool ResourceStatusSnapshot::fresh(MonotonicTime now, MonotonicDuration max_age) const noexcept {
    return recent(data_.observed_at, now, max_age);
}
bool ResourceStatusSnapshot::resource_fresh(const ResourceKey& key, MonotonicTime now,
                                          MonotonicDuration max_age) const noexcept {
    const auto* status = find(key);
    return status && status->availability == Availability::available && status->health == ResourceHealth::healthy &&
        status->last_progress_at && fresh(now, max_age) && recent(status->observed_at, now, max_age) &&
        recent(*status->last_progress_at, now, max_age);
}

StatusBuildResult build_status_snapshot(const HardwareRegistry& registry, const StatusUpdate& update,
                                        std::uint64_t revision, MonotonicTime now) {
    if (update.version != registry.version()) { return {nullptr, RegistryError::registry_version_mismatch}; }
    if (revision == 0 || !valid_lifecycle(update.lifecycle) || update.observed_at < MonotonicTime{} ||
        now < update.observed_at || update.resources.size() != registry.entries().size()) {
        return {nullptr, RegistryError::invalid_status};
    }
    std::vector<std::uint8_t> seen(registry.entries().size(), 0);
    const bool must_be_ready = update.lifecycle == RuntimeLifecycle::running || update.lifecycle == RuntimeLifecycle::degraded;
    for (const auto& status : update.resources) {
        if (status.key.id.size() > 64) { return {nullptr, RegistryError::invalid_status}; }
        const auto* declared = registry.find(status.key);
        if (!declared) { return {nullptr, RegistryError::invalid_status}; }
        const bool linux_ethernet = declared->binding && declared->binding->linux_ethernet.has_value();
        if ((linux_ethernet && status.simulated_link) ||
            (status.ethernet && (!linux_ethernet || status.reason || status.health != ResourceHealth::healthy ||
             (status.ethernet->carrier != LinkState::unknown && status.ethernet->carrier != LinkState::up &&
              status.ethernet->carrier != LinkState::down))) ||
            (linux_ethernet && status.health == ResourceHealth::healthy && !status.ethernet)) {
            return {nullptr, RegistryError::invalid_status};
        }
        // Index is local to this immutable registry; ResourceKey remains identity.
        const auto index = static_cast<std::size_t>(declared - registry.entries().data());
        if (seen[index] != 0) { return {nullptr, RegistryError::invalid_status}; }
        seen[index] = 1;
        if (!valid_availability(status.availability) || !valid_health(status.health) || !valid_reason(status.reason) ||
            status.observed_at < MonotonicTime{} || status.observed_at > update.observed_at ||
            (status.last_progress_at && (*status.last_progress_at < MonotonicTime{} || *status.last_progress_at > status.observed_at)) ||
            (status.simulated_link && (status.key.kind != ResourceKind::ethernet ||
             (*status.simulated_link != LinkState::unknown && *status.simulated_link != LinkState::up && *status.simulated_link != LinkState::down)))) {
            return {nullptr, RegistryError::invalid_status};
        }
        if (declared->outcome == ResolutionOutcome::not_declared) {
            if (status.availability != Availability::not_applicable || status.health != ResourceHealth::not_applicable ||
                status.reason || status.last_progress_at || status.simulated_link) { return {nullptr, RegistryError::invalid_status}; }
            continue;
        }
        if (status.availability == Availability::not_applicable || status.health == ResourceHealth::not_applicable) {
            return {nullptr, RegistryError::invalid_status};
        }
        if (declared->outcome == ResolutionOutcome::unresolved &&
            (status.availability != Availability::unavailable || status.reason != declared->reason ||
             (status.health != ResourceHealth::not_started && status.health != ResourceHealth::failed && status.health != ResourceHealth::stopped) ||
             status.last_progress_at || status.simulated_link)) { return {nullptr, RegistryError::invalid_status}; }
        if (status.health == ResourceHealth::healthy &&
            (status.availability != Availability::available || !status.last_progress_at || status.reason)) {
            return {nullptr, RegistryError::invalid_status};
        }
        if ((status.health == ResourceHealth::failed || status.health == ResourceHealth::degraded) && !status.reason) {
            return {nullptr, RegistryError::invalid_status};
        }
        if ((status.health == ResourceHealth::not_started || status.health == ResourceHealth::starting) && status.last_progress_at) {
            return {nullptr, RegistryError::invalid_status};
        }
        if (must_be_ready && (declared->required || update.lifecycle == RuntimeLifecycle::running) &&
            status.health != ResourceHealth::healthy) { return {nullptr, RegistryError::invalid_status}; }
        if (update.lifecycle == RuntimeLifecycle::stopped && status.health != ResourceHealth::stopped) {
            return {nullptr, RegistryError::invalid_status};
        }
    }
    return {std::shared_ptr<const ResourceStatusSnapshot>(new ResourceStatusSnapshot(update, revision)), std::nullopt};
}

}  // namespace sbk::edge::domain
