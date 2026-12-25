#pragma once

#include <sbk_edge/domain/hardware_registry.hpp>

#include <chrono>

namespace sbk::edge::domain {

using MonotonicTime = std::chrono::steady_clock::time_point;
using MonotonicDuration = std::chrono::steady_clock::duration;
enum class Availability { unknown, available, unavailable, not_applicable };
enum class ResourceHealth { not_started, starting, healthy, degraded, failed, stopped, not_applicable };
enum class RuntimeLifecycle { created, starting, running, degraded, stopping, stopped, failed };

struct ResourceStatus {
    ResourceKey key;
    Availability availability{Availability::unknown};
    ResourceHealth health{ResourceHealth::not_started};
    std::optional<ResourceErrorCode> reason;
    MonotonicTime observed_at{};
    std::optional<MonotonicTime> last_progress_at;
    std::optional<LinkState> simulated_link;
    std::optional<EthernetObservation> ethernet{};
};

struct StatusUpdate {
    RegistryVersion version;
    RuntimeLifecycle lifecycle{RuntimeLifecycle::created};
    MonotonicTime observed_at{};
    std::vector<ResourceStatus> resources;
};

[[nodiscard]] StatusUpdate initial_status(const HardwareRegistry& registry, MonotonicTime now);
[[nodiscard]] bool lifecycle_transition_allowed(RuntimeLifecycle from, RuntimeLifecycle to) noexcept;

class ResourceStatusSnapshot;
struct StatusBuildResult {
    std::shared_ptr<const ResourceStatusSnapshot> snapshot;
    std::optional<RegistryError> error;
    [[nodiscard]] bool successful() const noexcept { return snapshot && !error; }
};

[[nodiscard]] StatusBuildResult build_status_snapshot(const HardwareRegistry& registry,
    const StatusUpdate& update, std::uint64_t revision, MonotonicTime now);

class ResourceStatusSnapshot final {
public:
    ResourceStatusSnapshot(const ResourceStatusSnapshot&) = delete;
    ResourceStatusSnapshot& operator=(const ResourceStatusSnapshot&) = delete;
    [[nodiscard]] RegistryVersion version() const noexcept { return data_.version; }
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    [[nodiscard]] RuntimeLifecycle lifecycle() const noexcept { return data_.lifecycle; }
    [[nodiscard]] MonotonicTime observed_at() const noexcept { return data_.observed_at; }
    [[nodiscard]] std::span<const ResourceStatus> resources() const noexcept { return data_.resources; }
    [[nodiscard]] const ResourceStatus* find(const ResourceKey& key) const noexcept;
    [[nodiscard]] bool fresh(MonotonicTime now, MonotonicDuration max_age) const noexcept;
    [[nodiscard]] bool resource_fresh(const ResourceKey& key, MonotonicTime now,
                                    MonotonicDuration max_age) const noexcept;
private:
    ResourceStatusSnapshot(const StatusUpdate& update, std::uint64_t revision);
    const StatusUpdate data_;
    const std::uint64_t revision_;
    friend StatusBuildResult build_status_snapshot(const HardwareRegistry&, const StatusUpdate&,
        std::uint64_t, MonotonicTime);
};

}  // namespace sbk::edge::domain
