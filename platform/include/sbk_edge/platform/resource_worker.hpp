#pragma once

#include <sbk_edge/domain/resource_status.hpp>
#include <sbk_edge/platform/resource_owner.hpp>

namespace sbk::edge::platform {

struct ProbeResult {
    domain::Availability availability{domain::Availability::unknown};
    std::optional<domain::ResourceErrorCode> error;
    std::optional<domain::LinkState> simulated_link;
    std::optional<domain::EthernetObservation> ethernet{};
};

// Called only by the owning worker, outside state locks. Implementations must
// honor both the deadline and stop token; no uninterruptible external callback.
class ResourceProbe {
public:
    virtual ~ResourceProbe() = default;
    [[nodiscard]] virtual ProbeResult probe(const ResourceOwner& owner,
        const ResourceOperation& operation) const = 0;
};

struct WorkerPolicy {
    std::chrono::milliseconds interval{100};
    std::chrono::milliseconds probe_timeout{200};
    std::size_t queue_capacity{16};
};
enum class ProbeEnqueueResult { accepted, full, stopped, expired };
struct WorkerObservation {
    domain::ResourceStatus status;
    std::size_t queued{};
    std::uint64_t completed{};
    std::uint64_t discarded{};
    bool started{false};
    bool finished{false};
};

class ResourceWorker {
public:
    virtual ~ResourceWorker() = default;
    [[nodiscard]] virtual bool start() = 0;
    [[nodiscard]] virtual ProbeEnqueueResult enqueue_probe(domain::MonotonicTime deadline) = 0;
    [[nodiscard]] virtual WorkerObservation observation() const = 0;
    virtual void request_stop() noexcept = 0;
    [[nodiscard]] virtual bool wait_stopped(domain::MonotonicTime deadline) = 0;
    virtual void join() = 0;
};

class ResourceWorkerFactory {
public:
    virtual ~ResourceWorkerFactory() = default;
    [[nodiscard]] virtual std::unique_ptr<ResourceWorker> create(std::unique_ptr<ResourceOwner> owner,
        std::shared_ptr<const ResourceProbe> probe, WorkerPolicy policy, std::stop_token parent_stop) const = 0;
};

// Thread/queue engine, reusable by mock adapters; does not open field devices.
class ThreadResourceWorkerFactory final : public ResourceWorkerFactory {
public:
    [[nodiscard]] std::unique_ptr<ResourceWorker> create(std::unique_ptr<ResourceOwner> owner,
        std::shared_ptr<const ResourceProbe> probe, WorkerPolicy policy, std::stop_token parent_stop) const override;
};

}  // namespace sbk::edge::platform
