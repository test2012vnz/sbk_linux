#pragma once

#include "telemetry_outbox.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::connector {

struct PublishAttemptResult {
    bool accepted{};            // The transport put the message on the wire and assigned packet_id (not a PUBACK).
    std::uint32_t packet_id{};  // Non-zero when accepted.
    bool transport_offline{};   // The connection is gone.
};

// The only thing the dispatcher knows about MQTT. A broker acknowledgment is reported later through
// OutboxRetryDispatcher::on_puback; accepting a publish never acknowledges the outbox.
class OutboxTransport {
public:
    virtual ~OutboxTransport() = default;
    [[nodiscard]] virtual bool connected() const noexcept = 0;
    [[nodiscard]] virtual PublishAttemptResult publish(std::string_view stream, const OutboxMessage& message,
        std::int64_t now_ms) = 0;
};

struct RetryPolicy {
    std::int64_t initial_backoff_ms{1'000};
    std::int64_t max_backoff_ms{60'000};
    std::int64_t ack_timeout_ms{10'000};
    std::uint32_t max_replay_per_window{8};
    std::int64_t replay_window_ms{1'000};
};

enum class DispatchAction {
    idle_empty, offline_paused, backoff_waiting, rate_limited, published, waiting_ack, ack_timed_out,
    retry_scheduled, storage_unavailable, storage_error
};

struct DeliveryMetrics {
    std::uint64_t published{};
    std::uint64_t acked{};
    std::uint64_t retried{};
    std::uint64_t ack_mismatches{};
    std::uint64_t ack_timeouts{};
    std::uint64_t rate_limited{};
    std::uint64_t ack_failures{};  // matching PUBACK whose outbox.ack failed; the record stays queued
    std::uint32_t consecutive_failures{};
    bool has_in_flight{};
    std::int64_t next_attempt_at_ms{};
};

[[nodiscard]] std::string_view to_string(DispatchAction) noexcept;

// One serial owner drives step/on_puback/on_disconnect; metrics() may be read from a monitor thread.
// At most one record per stream is in flight, so a PUBACK always refers to the head of that stream.
// Time is monotonic milliseconds supplied by the caller.
class OutboxRetryDispatcher {
public:
    OutboxRetryDispatcher(TelemetryOutbox&, OutboxTransport&, RetryPolicy = {});  // throws std::invalid_argument
    OutboxRetryDispatcher(const OutboxRetryDispatcher&) = delete;
    OutboxRetryDispatcher& operator=(const OutboxRetryDispatcher&) = delete;

    [[nodiscard]] DispatchAction step(std::string_view stream, std::int64_t now_ms);
    [[nodiscard]] bool on_puback(std::string_view stream, std::uint32_t packet_id, std::int64_t now_ms);
    void on_disconnect(std::string_view stream, std::int64_t now_ms);
    void on_disconnect_all(std::int64_t now_ms);
    [[nodiscard]] DeliveryMetrics metrics(std::string_view stream) const;

private:
    struct InFlight {
        OutboxMessage message;
        std::uint32_t packet_id{};
        std::int64_t sent_at_ms{};
    };
    struct State {
        std::optional<InFlight> in_flight;
        DeliveryMetrics metrics;
        std::int64_t window_start_ms{};
        std::uint32_t window_count{};
    };
    [[nodiscard]] State* state(std::string_view stream);
    [[nodiscard]] std::int64_t backoff_ms(std::uint32_t failures) const noexcept;
    void fail(State&, std::int64_t now_ms) noexcept;

    TelemetryOutbox& outbox_;
    OutboxTransport& transport_;
    RetryPolicy policy_;
    mutable std::mutex mutex_;
    std::map<std::string, State, std::less<>> streams_;
};

}  // namespace sbk::edge::connector
