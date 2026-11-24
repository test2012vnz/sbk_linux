#pragma once
#include <sbk_edge/ipc/codec.hpp>
#include <memory>

namespace sbk::edge::ipc {
enum class ConsumerState { disconnected, bootstrapping, synced, desynced, no_view };
struct ConsumerView {
    ConsumerState state{ConsumerState::disconnected};
    // Non-null only when Synced and fresh at evaluated_ns. Retaining this value
    // does not extend freshness: obtain a new view before each use.
    std::shared_ptr<const Message> sample;
    std::int64_t evaluated_ns{};
    [[nodiscard]] bool usable(const domain::ResourceKey& key) const noexcept;
};
struct ConsumerMetrics {
    std::uint64_t received_events{}, discarded_events{}, resync_attempts{}, resync_failures{};
    std::size_t encoded_peak{}, buffered_events{};
    bool clock_failed{}, failed{}, stopped{};
};
}  // namespace sbk::edge::ipc
