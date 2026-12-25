#include <sbk_edge/observability/alarm_lifecycle.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace sbk::edge::observability {
namespace {
using Outcome = AlarmLifecycleOutcome;

bool valid(const AlarmRule& rule) noexcept {
    return rule.id != 0 && rule.revision != 0 && rule.source != 0 &&
        std::isfinite(rule.high) && std::isfinite(rule.low) && rule.high > rule.low &&
        rule.raise_delay_ms >= 0 && rule.clear_delay_ms >= 0 && rule.max_gap_ms > 0 && rule.max_sample_age_ms > 0;
}

bool valid(const AlarmSample& sample, AlarmSourceId source, std::int64_t now) noexcept {
    return sample.source == source && sample.source_revision != 0 && sample.sequence != 0 &&
        sample.sampled_mono_ms >= 0 && sample.sampled_mono_ms <= now &&
        sample.quality >= AlarmSampleQuality::good && sample.quality <= AlarmSampleQuality::invalid &&
        std::ranges::any_of(sample.epoch, [](const auto byte) { return byte != 0; });
}

AlarmLifecycleEvent make_event(AlarmChange change, const AlarmOccurrence& occurrence, std::int64_t now) noexcept {
    return {change, occurrence, now};
}
}  // namespace

std::optional<std::size_t> AlarmLifecycle::find(AlarmRuleId id) const noexcept {
    if (id == 0) { return {}; }
    for (std::size_t i = 0; i < rules_.size(); ++i) {
        if (rules_[i].rule.id == id) { return i; }
    }
    return {};
}

bool AlarmLifecycle::advance_clock(std::int64_t now) noexcept {
    if (now < 0 || (last_mono_ms_ && now < *last_mono_ms_)) { return false; }
    last_mono_ms_ = now;
    return true;
}

AlarmLifecycleResult AlarmLifecycle::set_rule(const AlarmRule& rule, std::int64_t now) noexcept {
    if (!valid(rule)) { return {Outcome::invalid_rule}; }
    if (!advance_clock(now)) { return {Outcome::clock_regressed}; }
    const auto index = find(rule.id);
    auto slot = index ? rules_.begin() + static_cast<std::ptrdiff_t>(*index) :
        std::ranges::find_if(rules_, [](const Slot& item) { return item.rule.id == 0; });
    if (slot == rules_.end()) { return {Outcome::capacity}; }
    if (slot->rule == rule) { return {Outcome::ignored}; }
    if (slot->rule.revision >= rule.revision) { return {Outcome::obsolete_rule}; }
    AlarmLifecycleResult result;
    if (slot->occurrence) { result.event = make_event(AlarmChange::rule_replaced, *slot->occurrence, now); }
    *slot = Slot{rule, now, {}, {}, {}};
    return result;
}

AlarmLifecycleResult AlarmLifecycle::remove_rule(AlarmRuleId id, std::uint64_t revision, std::int64_t now) noexcept {
    const auto index = find(id);
    if (!index) { return {Outcome::unknown_rule}; }
    if (!advance_clock(now)) { return {Outcome::clock_regressed}; }
    auto& slot = rules_[*index];
    if (slot.rule.revision >= revision) { return {Outcome::obsolete_rule}; }
    AlarmLifecycleResult result;
    if (slot.occurrence) { result.event = make_event(AlarmChange::rule_removed, *slot.occurrence, now); }
    slot = {};
    return result;
}

AlarmLifecycleResult AlarmLifecycle::observe(AlarmRuleId id, const AlarmSample& sample, std::int64_t now) noexcept {
    const auto index = find(id);
    if (!index) { return {Outcome::unknown_rule}; }
    if (now < 0 || (last_mono_ms_ && now < *last_mono_ms_)) { return {Outcome::clock_regressed}; }
    auto& slot = rules_[*index];
    if (!valid(sample, slot.rule.source, now)) { return {Outcome::invalid_sample}; }
    last_mono_ms_ = now;
    if (sample.sampled_mono_ms < slot.sample_floor_ms) { return {Outcome::ignored}; }

    const auto previous = slot.cursor;
    const auto sampled = sample.sampled_mono_ms;
    const bool same_epoch = previous && previous->epoch == sample.epoch;
    const bool same_scope = same_epoch && previous->revision == sample.source_revision;
    const bool usable = sample.quality == AlarmSampleQuality::good && sample.value && std::isfinite(*sample.value) &&
        now - sampled <= slot.rule.max_sample_age_ms;
    // An exact re-read can report that the current snapshot lost freshness.
    // It can cancel a candidate, but it can never advance one.
    if (same_scope && sample.sequence == previous->sequence && sampled == previous->sampled_ms && !usable) {
        slot.candidate_since_ms.reset();
        return {};
    }
    if (previous && (sampled < previous->sampled_ms ||
        (same_epoch && sample.source_revision < previous->revision) ||
        (same_scope && sample.sequence <= previous->sequence) ||
        (!same_scope && sampled == previous->sampled_ms))) { return {Outcome::ignored}; }
    slot.cursor = Cursor{sample.epoch, sample.source_revision, sample.sequence, sampled};
    if (!same_scope || sampled - previous->sampled_ms > slot.rule.max_gap_ms) { slot.candidate_since_ms.reset(); }
    if (maintenance_ || !usable) {
        slot.candidate_since_ms.reset();
        return {};
    }
    if (previous && sampled == previous->sampled_ms) { return {Outcome::ignored}; }

    const bool clearing = slot.occurrence.has_value();
    const bool qualifies = clearing ? *sample.value <= slot.rule.low : *sample.value >= slot.rule.high;
    if (!qualifies) {
        slot.candidate_since_ms.reset();
        return {};
    }
    if (!slot.candidate_since_ms) {
        slot.candidate_since_ms = sampled;
        return {};
    }
    const auto delay = clearing ? slot.rule.clear_delay_ms : slot.rule.raise_delay_ms;
    if (sampled - *slot.candidate_since_ms < delay) { return {}; }
    slot.candidate_since_ms.reset();
    if (clearing) {
        const auto event = make_event(AlarmChange::cleared, *slot.occurrence, now);
        slot.occurrence.reset();
        return {Outcome::accepted, event};
    }
    if (last_occurrence_ == std::numeric_limits<AlarmOccurrenceId>::max()) { return {Outcome::capacity}; }
    slot.occurrence = AlarmOccurrence{++last_occurrence_, id, slot.rule.revision, now, {}};
    return {Outcome::accepted, make_event(AlarmChange::raised, *slot.occurrence, now)};
}

AlarmLifecycleResult AlarmLifecycle::set_maintenance(bool enabled, std::int64_t now) noexcept {
    if (!advance_clock(now)) { return {Outcome::clock_regressed}; }
    if (maintenance_ == enabled) { return {Outcome::ignored}; }
    maintenance_ = enabled;
    for (auto& slot : rules_) {
        slot.candidate_since_ms.reset();
        if (slot.rule.id != 0) { slot.sample_floor_ms = now; }
    }
    return {};
}

AlarmLifecycleResult AlarmLifecycle::acknowledge(AlarmRuleId id, AlarmOccurrenceId occurrence,
    std::optional<AlarmActorId> actor, std::int64_t now) noexcept {
    if (!actor || *actor == 0) { return {Outcome::forbidden}; }
    const auto index = find(id);
    if (!index) { return {Outcome::unknown_rule}; }
    if (!advance_clock(now)) { return {Outcome::clock_regressed}; }
    auto& current = rules_[*index].occurrence;
    if (!current || current->id != occurrence) { return {Outcome::occurrence_not_active}; }
    if (current->acknowledgment) { return {Outcome::already_acknowledged}; }
    current->acknowledgment = AlarmAcknowledgment{*actor, now};
    return {Outcome::accepted, make_event(AlarmChange::acknowledged, *current, now)};
}

std::optional<AlarmOccurrence> AlarmLifecycle::active(AlarmRuleId id) const noexcept {
    const auto index = find(id);
    return index ? rules_[*index].occurrence : std::nullopt;
}

AlarmCheckpoint AlarmLifecycle::checkpoint(AlarmRuleId id) const noexcept {
    return {last_occurrence_, active(id)};
}

bool AlarmLifecycle::restore(AlarmRuleId id, const AlarmCheckpoint& state) noexcept {
    const auto selected = find(id);
    if (!selected || std::ranges::any_of(rules_, [id](const Slot& slot) {
            return slot.rule.id != 0 && slot.rule.id != id;
        })) { return false; }
    auto& slot = rules_[*selected];
    if (const auto& active = state.active) {
        if (!active->id || active->id != state.last_occurrence || active->rule != id ||
            active->rule_revision != slot.rule.revision || active->raised_mono_ms < 0 ||
            (active->acknowledgment && (!active->acknowledgment->actor || active->acknowledgment->acknowledged_mono_ms < 0))) {
            return false;
        }
    }
    last_occurrence_ = state.last_occurrence;
    slot.occurrence = state.active;
    slot.cursor.reset();
    slot.candidate_since_ms.reset();
    return true;
}

}  // namespace sbk::edge::observability
