#pragma once

#include <sbk_edge/domain/storage_feedback.hpp>

#include <compare>
#include <cstdint>
#include <optional>

namespace sbk::edge::domain {

enum class StorageCommandProgress { accepted, dispatched, readback_verified, effect_observed, expired, cancelled };

struct StorageCommandOwner {
    DeviceSnapshotBinding binding;
    std::uint64_t generation;
    auto operator<=>(const StorageCommandOwner&) const = default;
};

struct StorageCommandRequest {
    StorageCommandOwner owner;
    std::uint64_t command_id;
    std::int32_t target_w;
    double effect_tolerance_w;
    DeviceSnapshot::TimePoint deadline;
};

struct StorageCommandReadback {
    std::uint64_t command_id;
    std::int32_t target_w;
    DeviceSnapshot::TimePoint observed_at;
};

struct StorageObservedEffect {
    DeviceSnapshotStamp snapshot;
    DeviceSnapshot::TimePoint oldest_sample_at;
    DeviceSnapshot::TimePoint verified_at;
};

// The Runtime owner maintains one trace for each admitted command. The caller
// supplies trusted current ownership and dispatch/readback evidence. This
// object tracks evidence and has no authority to issue or retry writes.
class StorageCommandTrace final {
public:
    [[nodiscard]] static std::optional<StorageCommandTrace> accept(StorageCommandRequest, const DeviceSnapshot& initial,
        StoragePowerLimits, DeviceSnapshot::TimePoint now, DeviceSnapshot::Duration max_age) noexcept;

    [[nodiscard]] StorageCommandProgress progress() const noexcept { return progress_; }
    [[nodiscard]] const StorageCommandRequest& request() const noexcept { return request_; }
    [[nodiscard]] std::uint64_t initial_sequence() const noexcept { return initial_sequence_; }
    [[nodiscard]] const std::optional<StorageObservedEffect>& effect() const noexcept { return effect_; }
    void refresh(const StorageCommandOwner& current, DeviceSnapshot::TimePoint now) noexcept;
    [[nodiscard]] bool mark_dispatched(const StorageCommandOwner& current, DeviceSnapshot::TimePoint now) noexcept;
    [[nodiscard]] bool verify_readback(const StorageCommandOwner& current, StorageCommandReadback, DeviceSnapshot::TimePoint now) noexcept;
    [[nodiscard]] bool observe_effect(const StorageCommandOwner& current, const DeviceSnapshot&, DeviceSnapshot::TimePoint now) noexcept;

private:
    StorageCommandTrace(StorageCommandRequest, StoragePowerLimits, DeviceSnapshot::Duration max_age,
        std::uint64_t initial_sequence, DeviceSnapshot::TimePoint now) noexcept;

    [[nodiscard]] bool active_at(const StorageCommandOwner&, DeviceSnapshot::TimePoint) noexcept;

    StorageCommandRequest request_;
    StoragePowerLimits configured_limits_;
    DeviceSnapshot::Duration max_age_;
    std::uint64_t initial_sequence_;
    DeviceSnapshot::TimePoint last_step_at_;
    DeviceSnapshot::TimePoint readback_at_{};
    StorageCommandProgress progress_{StorageCommandProgress::accepted};
    std::optional<StorageObservedEffect> effect_;
};

}  // namespace sbk::edge::domain
