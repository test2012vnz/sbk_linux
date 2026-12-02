#include <sbk_edge/update/trial_health.hpp>
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update {
namespace {
constexpr auto max_tick = std::numeric_limits<std::int64_t>::max() / 4;
template<class T> bool present(const T& value) noexcept {
    return std::any_of(value.begin(), value.end(), [](auto byte) { return byte != 0; });
}
bool binding_valid(const TrialBinding& x) noexcept {
    return present(x.job) && present(x.boot) && present(x.release) && present(x.hardware) && present(x.config) && present(x.data) &&
        x.attempt > 0 && x.attempt <= 32 && !x.slot.empty() && x.slot.size() <= 32 && x.slot != "." && x.slot != ".." &&
        std::all_of(x.slot.begin(), x.slot.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        });
}
bool clock_valid(ClockPair c) noexcept {
    return c.monotonic_ms >= 0 && c.monotonic_ms <= max_tick && c.boottime_ms >= 0 && c.boottime_ms <= max_tick &&
        c.boottime_ms - c.monotonic_ms >= -2;
}
bool policy_valid(const TrialPolicy& p) noexcept {
    return p.probation_ms >= 250 && p.probation_ms <= 60000 && p.deadline_ms >= 1000 && p.deadline_ms <= 86400000 &&
        p.max_age_ms >= 100 && p.max_age_ms <= 30000 && p.max_gap_ms >= 100 && p.max_gap_ms <= p.max_age_ms &&
        p.suspend_ms >= 1 && p.suspend_ms <= 1000 && p.deadline_ms >= p.probation_ms + p.max_age_ms;
}
}
TrialHealthGate::TrialHealthGate(TrialBinding binding, TrialPolicy policy, ClockPair begin)
    : binding_(std::move(binding)), policy_(policy), begin_(begin), previous_(begin) {
    if (!binding_valid(binding_) || !policy_valid(policy_) || !clock_valid(begin) || begin.monotonic_ms > max_tick - policy.deadline_ms) {
        throw std::invalid_argument("ota_trial_health_policy_or_binding");
    }
}
void TrialHealthGate::clear(TrialReason reason) noexcept { stable_.reset(); healthy_ = false; reason_ = reason; }
bool TrialHealthGate::advance(ClockPair now) noexcept {
    if (rejected_) { return false; }
    if (!clock_valid(now) || now.monotonic_ms < previous_.monotonic_ms || now.boottime_ms < previous_.boottime_ms ||
        std::abs((now.boottime_ms - now.monotonic_ms) - (begin_.boottime_ms - begin_.monotonic_ms)) > policy_.suspend_ms) {
        rejected_ = true; clear(TrialReason::clock_discontinuity); return false;
    }
    previous_ = now;
    if (now.monotonic_ms - begin_.monotonic_ms >= policy_.deadline_ms) {
        rejected_ = true; clear(TrialReason::deadline); return false;
    }
    if (healthy_ && (now.monotonic_ms - sampled_ >= policy_.max_age_ms || now.monotonic_ms - received_ >= policy_.max_gap_ms)) {
        clear(TrialReason::report_expired);
    }
    return true;
}
TrialAssessment TrialHealthGate::assessment(std::int64_t now) const noexcept {
    const auto elapsed = stable_ ? now - *stable_ : 0;
    const auto state = rejected_ ? TrialDecision::rejected : healthy_ && elapsed >= policy_.probation_ms ? TrialDecision::eligible : TrialDecision::waiting;
    const auto expiry = state == TrialDecision::eligible ? std::min({begin_.monotonic_ms + policy_.deadline_ms,
        sampled_ + policy_.max_age_ms, received_ + policy_.max_gap_ms}) : 0;
    return {state, state == TrialDecision::eligible ? TrialReason::healthy : reason_, elapsed, sequence_, expiry};
}
TrialAssessment TrialHealthGate::evaluate(ClockPair now) noexcept {
    (void)advance(now);
    return assessment(rejected_ ? previous_.monotonic_ms : now.monotonic_ms);
}
TrialAssessment TrialHealthGate::observe(const TrialHealthProof& proof, ClockPair now) noexcept {
    if (!advance(now)) { return assessment(previous_.monotonic_ms); }
    const auto finish = [&](TrialReason reason) { clear(reason); return assessment(now.monotonic_ms); };
    if (!binding_valid(proof.binding) || !present(proof.reporter) || !present(proof.graph) || !proof.sequence ||
        proof.sampled_ms < begin_.monotonic_ms || proof.sampled_ms > now.monotonic_ms) { return finish(TrialReason::invalid_proof); }
    if (proof.binding != binding_) { return finish(TrialReason::binding_mismatch); }
    if (now.monotonic_ms - proof.sampled_ms >= policy_.max_age_ms) { return finish(TrialReason::report_expired); }
    const bool same_reporter = sequence_ && proof.reporter == reporter_;
    if (same_reporter && (proof.sequence <= sequence_ || proof.sampled_ms < sampled_)) { return finish(TrialReason::nonmonotonic_proof); }
    if (!same_reporter || proof.graph != graph_) { clear(TrialReason::probation); }
    reporter_ = proof.reporter; graph_ = proof.graph; sequence_ = proof.sequence;
    sampled_ = proof.sampled_ms; received_ = now.monotonic_ms;
    if (!proof.services_healthy || !proof.config_current || !proof.io_progress || !proof.storage_healthy ||
        (policy_.require_time && !proof.time_valid)) { return finish(TrialReason::health_failed); }
    healthy_ = true;
    if (!stable_) { stable_ = now.monotonic_ms; }
    reason_ = TrialReason::probation;
    return assessment(now.monotonic_ms);
}
}
