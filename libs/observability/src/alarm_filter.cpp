#include <sbk_edge/observability/alarm_filter.hpp>

#include <limits>

namespace sbk::edge::observability {
namespace {

constexpr std::int64_t max_policy_interval_ms = 60'000;

}  // namespace

AlarmFilter::AlarmFilter(AlarmPolicy policy) noexcept : policy_(policy), policy_valid_(
    policy.debounce_ms >= 0 && policy.debounce_ms <= max_policy_interval_ms &&
    policy.publish_interval_ms > 0 && policy.publish_interval_ms <= max_policy_interval_ms) {}

AlarmError AlarmFilter::advance_clock(std::int64_t now) noexcept {
    if (!policy_valid_) { return AlarmError::invalid_policy; }
    if (now < 0 || (last_mono_ms_ && now < *last_mono_ms_)) { return AlarmError::clock_regressed; }
    last_mono_ms_ = now;
    return AlarmError::none;
}

AlarmError AlarmFilter::observe(const AlarmObservation& observation) noexcept {
    const auto source = static_cast<std::size_t>(observation.source);
    const auto condition = static_cast<std::size_t>(observation.condition);
    if (source == 0 || source > source_count || condition == 0 || condition > condition_count ||
        observation.state > ConditionObservation::unavailable ||
        (observation.observed_utc_ms && *observation.observed_utc_ms < 0) ||
        (observation.revision && *observation.revision == 0) ||
        (observation.generation && *observation.generation == 0)) { return AlarmError::invalid_observation; }
    const auto now = observation.observed_mono_ms;
    const auto status = advance_clock(now);
    if (status != AlarmError::none) { return status; }

    auto& state = states_[(source - 1) * condition_count + condition - 1];
    if (observation.state == ConditionObservation::unavailable) {
        state.candidate.reset();
        return AlarmError::none;
    }
    const bool active = observation.state == ConditionObservation::active;
    if (state.candidate != active) {
        state.candidate = active;
        state.candidate_since_ms = now;
        return AlarmError::none;
    }
    if (state.stable == active || now - state.candidate_since_ms < policy_.debounce_ms) {
        return AlarmError::none;
    }
    if (state.stable != state.published && coalesced_ != std::numeric_limits<std::uint64_t>::max()) { ++coalesced_; }
    state.stable = active;
    state.confirmed_ms = now;
    state.observed_utc_ms = observation.observed_utc_ms;
    state.revision = observation.revision;
    state.generation = observation.generation;
    return AlarmError::none;
}

AlarmError AlarmFilter::drain(std::int64_t now, std::optional<AlarmTransition>& transition) noexcept {
    transition.reset();
    const auto status = advance_clock(now);
    if (status != AlarmError::none) { return status; }
    if (last_published_ms_ && now - *last_published_ms_ < policy_.publish_interval_ms) { return AlarmError::none; }

    for (std::size_t checked = 0; checked < key_count; ++checked) {
        const auto key = (next_key_ + checked) % key_count;
        auto& state = states_[key];
        if (state.stable == state.published) { continue; }
        state.published = state.stable;
        transition = AlarmTransition{static_cast<EventSource>(key / condition_count + 1),
            static_cast<AlarmCondition>(key % condition_count + 1), state.published, state.confirmed_ms,
            state.observed_utc_ms, state.revision, state.generation};
        last_published_ms_ = now;
        next_key_ = (key + 1) % key_count;
        break;
    }
    return AlarmError::none;
}

bool AlarmFilter::has_pending() const noexcept {
    for (const auto& state : states_) {
        if (state.stable != state.published) { return true; }
    }
    return false;
}

}  // namespace sbk::edge::observability
