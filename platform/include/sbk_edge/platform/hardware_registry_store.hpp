#pragma once

#include <sbk_edge/domain/resource_status.hpp>

#include <atomic>
#include <memory>
#include <mutex>

namespace sbk::edge::platform {

class HardwareViewEnvelope final {
public:
    HardwareViewEnvelope(const HardwareViewEnvelope&) = delete;
    HardwareViewEnvelope& operator=(const HardwareViewEnvelope&) = delete;
    [[nodiscard]] const domain::HardwareRegistry& registry() const noexcept { return *registry_; }
    [[nodiscard]] const domain::ResourceStatusSnapshot& status() const noexcept { return *status_; }
private:
    HardwareViewEnvelope(std::shared_ptr<const domain::HardwareRegistry> registry,
                         std::shared_ptr<const domain::ResourceStatusSnapshot> status)
        : registry_(std::move(registry)), status_(std::move(status)) {}
    const std::shared_ptr<const domain::HardwareRegistry> registry_;
    const std::shared_ptr<const domain::ResourceStatusSnapshot> status_;
    friend class HardwareRegistryStore;
};

[[nodiscard]] std::optional<std::uint64_t> next_status_revision(std::uint64_t current) noexcept;

// One topology per store. Writes use expected-revision conflict checks. Readers
// pin an immutable envelope; the store retains no history or resource handles.
class HardwareRegistryStore final {
public:
    [[nodiscard]] std::optional<domain::RegistryError> publish_initial(
        std::shared_ptr<const domain::HardwareRegistry> registry, const domain::StatusUpdate& update,
        domain::MonotonicTime now);
    [[nodiscard]] std::optional<domain::RegistryError> update_status(const domain::StatusUpdate& update,
        std::uint64_t expected_revision, domain::MonotonicTime now);
    [[nodiscard]] std::shared_ptr<const HardwareViewEnvelope> acquire() const noexcept;
    [[nodiscard]] std::shared_ptr<const HardwareViewEnvelope> acquire(domain::RegistryVersion expected) const noexcept;
    void close() noexcept;  // Terminal, idempotent; existing pinned views remain metadata only.
private:
    mutable std::mutex writer_mutex_;
    std::atomic<std::shared_ptr<const HardwareViewEnvelope>> current_{};
    bool closed_{false};
};

}  // namespace sbk::edge::platform
