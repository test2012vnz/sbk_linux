#include "outbox_retry_dispatcher.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace sbk::edge::connector {
namespace {

constexpr std::size_t max_tracked_streams = 256;

}  // namespace

std::string_view to_string(DispatchAction action) noexcept {
    switch (action) {
    case DispatchAction::idle_empty: return "idle_empty";
    case DispatchAction::offline_paused: return "offline_paused";
    case DispatchAction::backoff_waiting: return "backoff_waiting";
    case DispatchAction::rate_limited: return "rate_limited";
    case DispatchAction::published: return "published";
    case DispatchAction::waiting_ack: return "waiting_ack";
    case DispatchAction::ack_timed_out: return "ack_timed_out";
    case DispatchAction::retry_scheduled: return "retry_scheduled";
    case DispatchAction::storage_unavailable: return "storage_unavailable";
    case DispatchAction::storage_error: return "storage_error";
    }
    return "unknown";
}

OutboxRetryDispatcher::OutboxRetryDispatcher(TelemetryOutbox& outbox, OutboxTransport& transport, RetryPolicy policy)
    : outbox_(outbox), transport_(transport), policy_(policy) {
    if (policy.initial_backoff_ms <= 0 || policy.max_backoff_ms < policy.initial_backoff_ms ||
        policy.ack_timeout_ms <= 0 || policy.max_replay_per_window == 0 || policy.replay_window_ms <= 0) {
        throw std::invalid_argument("retry_policy");
    }
}

OutboxRetryDispatcher::State* OutboxRetryDispatcher::state(std::string_view stream) {
    if (const auto found = streams_.find(stream); found != streams_.end()) { return &found->second; }
    if (streams_.size() >= max_tracked_streams) { return nullptr; }
    return &streams_.emplace(std::string{stream}, State{}).first->second;
}

// min(initial * 2^(failures-1), max) without overflow.
std::int64_t OutboxRetryDispatcher::backoff_ms(std::uint32_t failures) const noexcept {
    auto delay = policy_.initial_backoff_ms;
    for (std::uint32_t i = 1; i < failures && delay < policy_.max_backoff_ms; ++i) {
        delay = delay > policy_.max_backoff_ms / 2 ? policy_.max_backoff_ms : delay * 2;
    }
    return std::min(delay, policy_.max_backoff_ms);
}

void OutboxRetryDispatcher::fail(State& s, std::int64_t now_ms) noexcept {
    if (s.metrics.consecutive_failures < std::numeric_limits<std::uint32_t>::max()) { ++s.metrics.consecutive_failures; }
    const auto delay = backoff_ms(s.metrics.consecutive_failures);
    s.metrics.next_attempt_at_ms = now_ms > std::numeric_limits<std::int64_t>::max() - delay ?
        std::numeric_limits<std::int64_t>::max() : now_ms + delay;
}

DispatchAction OutboxRetryDispatcher::step(std::string_view stream, std::int64_t now_ms) {
    const std::lock_guard lock(mutex_);
    auto* s = state(stream);
    if (!s) { return DispatchAction::storage_error; }
    auto& m = s->metrics;
    if (s->in_flight) {
        if (!transport_.connected()) {
            // The record stays queued; only the in-flight claim is dropped.
            s->in_flight.reset();
            m.next_attempt_at_ms = now_ms + policy_.initial_backoff_ms;
            return DispatchAction::offline_paused;
        }
        if (now_ms - s->in_flight->sent_at_ms >= policy_.ack_timeout_ms) {
            ++m.ack_timeouts;
            s->in_flight.reset();
            fail(*s, now_ms);
            return DispatchAction::ack_timed_out;
        }
        return DispatchAction::waiting_ack;
    }
    if (!transport_.connected()) { return DispatchAction::offline_paused; }
    if (now_ms < m.next_attempt_at_ms) { return DispatchAction::backoff_waiting; }
    if (now_ms - s->window_start_ms >= policy_.replay_window_ms || now_ms < s->window_start_ms) {
        s->window_start_ms = now_ms;
        s->window_count = 0;
    }
    if (s->window_count >= policy_.max_replay_per_window) {
        ++m.rate_limited;
        return DispatchAction::rate_limited;
    }
    OutboxMessage message;
    switch (outbox_.peek(stream, message)) {
    case OutboxResult::ok: break;
    case OutboxResult::empty: return DispatchAction::idle_empty;
    case OutboxResult::unavailable: return DispatchAction::storage_unavailable;
    default: return DispatchAction::storage_error;
    }
    const auto attempt = transport_.publish(stream, message, now_ms);
    if (attempt.accepted && attempt.packet_id != 0 && !attempt.transport_offline) {
        s->in_flight = InFlight{std::move(message), attempt.packet_id, now_ms};
        ++m.published;
        ++s->window_count;
        return DispatchAction::published;
    }
    ++m.retried;
    fail(*s, now_ms);
    return DispatchAction::retry_scheduled;
}

bool OutboxRetryDispatcher::on_puback(std::string_view stream, std::uint32_t packet_id, std::int64_t now_ms) {
    const std::lock_guard lock(mutex_);
    const auto found = streams_.find(stream);
    if (found == streams_.end()) { return false; }
    auto& s = found->second;
    if (!s.in_flight || s.in_flight->packet_id != packet_id) {
        ++s.metrics.ack_mismatches;
        return false;
    }
    if (outbox_.ack(stream, s.in_flight->message) != OutboxResult::ok) {
        // Not acknowledged: the record stays queued and is sent again later. Never report a false ack.
        ++s.metrics.ack_failures;
        s.in_flight.reset();
        fail(s, now_ms);
        return false;
    }
    ++s.metrics.acked;
    s.metrics.consecutive_failures = 0;
    s.metrics.next_attempt_at_ms = now_ms;
    s.in_flight.reset();
    return true;
}

void OutboxRetryDispatcher::on_disconnect(std::string_view stream, std::int64_t now_ms) {
    const std::lock_guard lock(mutex_);
    const auto found = streams_.find(stream);
    if (found == streams_.end()) { return; }
    found->second.in_flight.reset();
    found->second.metrics.next_attempt_at_ms = now_ms;
}

void OutboxRetryDispatcher::on_disconnect_all(std::int64_t now_ms) {
    const std::lock_guard lock(mutex_);
    for (auto& [name, s] : streams_) {
        s.in_flight.reset();
        s.metrics.next_attempt_at_ms = now_ms;
    }
}

DeliveryMetrics OutboxRetryDispatcher::metrics(std::string_view stream) const {
    const std::lock_guard lock(mutex_);
    const auto found = streams_.find(stream);
    if (found == streams_.end()) { return {}; }
    auto result = found->second.metrics;
    result.has_in_flight = found->second.in_flight.has_value();
    return result;
}

}  // namespace sbk::edge::connector
