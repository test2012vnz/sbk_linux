#include "status_state.hpp"
#include <sbk_edge/ipc/compatibility.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <algorithm>
#include <limits>

namespace sbk::edge::ipc {
bool ConsumerView::usable(const domain::ResourceKey& key) const noexcept {
    if (state != ConsumerState::synced || !sample) { return false; }
    const auto* snapshot = std::get_if<Snapshot>(&sample->payload); if (!snapshot) { return false; }
    const auto found = std::find_if(snapshot->resources.begin(), snapshot->resources.end(), [&](const auto& record) { return record.key == key; });
    return found != snapshot->resources.end() && resource_usable(*snapshot, *found, sample->header.sampled_ns, evaluated_ns);
}
namespace transport {
namespace {
constexpr std::int64_t second_ns = 1'000'000'000, silence_ns = 1'500'000'000;
std::int64_t after(std::int64_t now, std::int64_t delay) {
    return now > std::numeric_limits<std::int64_t>::max() - delay ? std::numeric_limits<std::int64_t>::max() : now + delay;
}
bool feature(const HelloReply& hello, std::string_view id) {
    return std::find(hello.selected_features.begin(), hello.selected_features.end(), id) != hello.selected_features.end();
}
}
bool StatusState::local(const Message& message, Channel channel, std::int64_t now) const {
    return !validate_message(message, channel) && message.header.host_boot == boot_ && message.header.clock == clock_ &&
        clock_.mode == ClockMode::time_namespace && now >= 0 && message.header.sampled_ns <= now;
}
void StatusState::invalidate(bool hello_required, ConsumerState state) {
    state_ = state; snapshot_needed_ = true; hello_needed_ = hello_needed_ || hello_required;
    if (state == ConsumerState::disconnected) { buffered_.reset(); }
    // last_ remains private history for equality/cursor checks, never current.
}
bool StatusState::same_sample(const Message& message) const {
    return last_ && last_->header.server_instance == message.header.server_instance && last_->header.host_boot == message.header.host_boot &&
        last_->header.clock == message.header.clock && last_->header.sampled_ns == message.header.sampled_ns &&
        last_->header.sequence == message.header.sequence && last_->payload == message.payload;
}
bool StatusState::hello(const Message& message, std::int64_t now) {
    const auto* selected = std::get_if<HelloReply>(&message.payload);
    if (!local(message, Channel::rpc_reply, now) || !selected || validate_hello_reply(*selected) ||
        !feature(*selected, feature_id::status_subscribe) || !feature(*selected, feature_id::snapshot_full) ||
        selected->frame_limits.status_bytes != limits::reply_bytes) { invalidate(true); return false; }
    if (buffered_ && buffered_->header.server_instance != message.header.server_instance) { invalidate(true); return false; }
    if (!server_ || server_ != message.header.server_instance) {
        origin_ns_ = now; last_pub_ns_.reset(); silence_latched_ = false;
    }
    server_ = message.header.server_instance; rpc_minor_ = selected->selected_minor;
    hello_needed_ = false; snapshot_needed_ = true; view_.reset(); cursor_ = 0; last_.reset(); state_ = ConsumerState::bootstrapping;
    return true;
}
bool StatusState::snapshot(Message message, std::int64_t now) {
    const auto* data = std::get_if<Snapshot>(&message.payload);
    if (hello_needed_ || !server_ || !local(message, Channel::rpc_reply, now) || !data ||
        message.header.server_instance != server_ || message.header.minor != rpc_minor_) { return false; }
    // A correlated older reply cannot replace this cursor, even if its sample
    // has since expired or came from a prior view. Keep envelope/binding checks.
    const auto sequence = *message.header.sequence;
    if (sequence < cursor_) { return !snapshot_needed_; }
    if (sequence == cursor_ && !same_sample(message)) { invalidate(true); return false; }
    const auto age = effective_age(data->snapshot_age_ns, message.header.sampled_ns, now);
    if (!age.successful() || *age.value > data->snapshot_max_age_ns) { invalidate(false); return false; }
    if ((view_ && *view_ != data->view) || (buffered_ && std::holds_alternative<Snapshot>(buffered_->payload) &&
        std::get<Snapshot>(buffered_->payload).view != data->view)) { invalidate(true); return false; }
    view_ = data->view; cursor_ = sequence; last_ = std::make_shared<const Message>(std::move(message));
    snapshot_needed_ = false; state_ = silence_latched_ ? ConsumerState::desynced : ConsumerState::synced;
    if (buffered_) {
        auto pending = buffered_; buffered_.reset();
        if (*pending->header.sequence > cursor_) { (void)apply_event(std::move(pending), now, buffered_received_ns_); }
        else if (*pending->header.sequence == cursor_ && !same_sample(*pending)) { invalidate(true); }
    }
    tick(now); return !hello_needed_ && !snapshot_needed_;
}
bool StatusState::event(Message message, std::int64_t now) {
    return apply_event(std::move(message), now, now);
}
bool StatusState::apply_event(EventCandidate candidate, std::int64_t now, std::int64_t received) {
    const auto& message = std::holds_alternative<Message>(candidate) ? std::get<Message>(candidate) :
        *std::get<std::shared_ptr<const Message>>(candidate);
    // Keep incoming moves lazy: discarded events allocate nothing; buffered
    // immutable candidates can be promoted without copying their DTO again.
    const auto retain = [&]() -> std::shared_ptr<const Message> {
        if (auto* kept = std::get_if<std::shared_ptr<const Message>>(&candidate)) { return std::move(*kept); }
        return std::make_shared<const Message>(std::move(std::get<Message>(candidate)));
    };
    const auto buffer = [&] {
        if (buffered_ && buffered_->header.server_instance == message.header.server_instance &&
            *buffered_->header.sequence >= *message.header.sequence) { return; }
        buffered_ = retain(); buffered_received_ns_ = received;
    };
    if (!local(message, Channel::status_feed, now)) { invalidate(true); return false; }
    const auto* data = std::get_if<Snapshot>(&message.payload);
    if (data) {
        const auto age = effective_age(data->snapshot_age_ns, message.header.sampled_ns, now);
        if (!age.successful() || *age.value > data->snapshot_max_age_ns) { invalidate(false); return false; }
    }
    if (!server_ || hello_needed_) { buffer(); return false; }
    if (message.header.server_instance != server_ || (data && view_ && data->view != *view_)) {
        invalidate(true); buffer(); return false;
    }
    const auto sequence = *message.header.sequence;
    if (sequence <= cursor_) {
        if (sequence == cursor_ && !same_sample(message)) { invalidate(true); }
        return false;
    }
    last_pub_ns_ = received; silence_latched_ = false;
    if (std::holds_alternative<ViewUnavailable>(message.payload)) {
        cursor_ = sequence; last_ = retain(); buffered_.reset();
        invalidate(false, ConsumerState::no_view); return true;
    }
    if (snapshot_needed_ || cursor_ == 0 || sequence - cursor_ != 1) {
        invalidate(false); buffer(); return false;
    }
    cursor_ = sequence; view_ = data->view; last_ = retain();
    state_ = ConsumerState::synced; return true;
}
void StatusState::rpc_error(ErrorCode code) {
    if (code == ErrorCode::view_unavailable) { invalidate(false, ConsumerState::no_view); }
    else { invalidate(code == ErrorCode::server_changed || code == ErrorCode::bad_request || code == ErrorCode::clock_domain_mismatch); }
}
void StatusState::tick(std::int64_t now) {
    const auto progress = last_pub_ns_ ? last_pub_ns_ : origin_ns_;
    if (progress && (now < *progress || now - *progress > silence_ns) && !silence_latched_) {
        silence_latched_ = true; invalidate(false);
    }
    if (state_ == ConsumerState::synced && last_) {
        const auto* data = std::get_if<Snapshot>(&last_->payload);
        const auto age = data ? effective_age(data->snapshot_age_ns, last_->header.sampled_ns, now) : Result<std::int64_t>{};
        if (!data || !age.successful() || *age.value > data->snapshot_max_age_ns) { invalidate(false); }
    }
}
ConsumerView StatusState::read(std::int64_t now) {
    // A getter samples the OS clock outside the state lock. The owner may
    // admit a newer event before that getter obtains the lock; this is not a
    // clock rollback and must not latch a resync on the shared state.
    if ((last_pub_ns_ && now < *last_pub_ns_) || (origin_ns_ && now < *origin_ns_) ||
        (last_ && now < last_->header.sampled_ns)) { return {ConsumerState::desynced, {}, now}; }
    tick(now); return {state_, state_ == ConsumerState::synced ? last_ : nullptr, now};
}
void StatusState::attempt_started(std::int64_t now) {
    next_attempt_ns_ = after(now, second_ns);
    if (state_ == ConsumerState::disconnected) { state_ = ConsumerState::bootstrapping; }
}
void StatusState::attempt_completed(bool success, std::int64_t now, unsigned jitter_ms) {
    if (success) { failures_ = 0; next_attempt_ns_ = after(now, second_ns); return; }
    failures_ = std::min(failures_ + 1, 4U);
    const std::int64_t delay = failures_ == 1 ? second_ns : failures_ == 2 ? 2 * second_ns : failures_ == 3 ? 4 * second_ns : 5 * second_ns;
    const auto jitter = static_cast<std::int64_t>(std::min(jitter_ms, 100U)) * 1'000'000;
    next_attempt_ns_ = after(now, std::min(5 * second_ns, delay + jitter));
}
}  // namespace transport
}  // namespace sbk::edge::ipc
