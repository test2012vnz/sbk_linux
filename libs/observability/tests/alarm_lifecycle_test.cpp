#include <sbk_edge/observability/alarm_lifecycle.hpp>

#include "test_support.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <string_view>
#include <utility>

namespace {
using namespace sbk::edge::observability;
using Outcome = AlarmLifecycleOutcome;
using Quality = AlarmSampleQuality;

constexpr AlarmRule standard_rule{1, 1, 8, 75, 70, 1'000, 2'000, 600, 250};

void outcome(const AlarmLifecycleResult& result, Outcome expected = Outcome::accepted) {
    CHECK(result.outcome == expected);
    CHECK(!result.event);
}

AlarmLifecycleEvent change(const AlarmLifecycleResult& result, AlarmChange kind, std::int64_t at) {
    CHECK(result.outcome == Outcome::accepted);
    CHECK(result.event);
    CHECK(result.event->change == kind);
    CHECK(result.event->confirmed_mono_ms == at);
    return *result.event;
}

AlarmSample sample(std::uint64_t sequence, std::int64_t at, std::optional<double> value,
    Quality quality = Quality::good, std::uint8_t epoch = 1, std::uint64_t revision = 1) {
    return {standard_rule.source, {epoch}, revision, sequence, at, quality, value};
}

struct Fixture {
    AlarmLifecycle lifecycle;
    std::uint64_t sequence{};

    explicit Fixture(const AlarmRule& rule = standard_rule) { outcome(lifecycle.set_rule(rule, 0)); }

    AlarmLifecycleResult observe(std::int64_t now, std::optional<double> value, Quality quality = Quality::good) {
        return lifecycle.observe(1, sample(++sequence, now, value, quality), now);
    }

    AlarmOccurrence raise() {
        outcome(observe(0, 75));
        outcome(observe(500, 75));
        return change(observe(1000, 75), AlarmChange::raised, 1000).occurrence;
    }
};

void thresholds() {
    Fixture f;
    outcome(f.observe(0, 74.99));
    outcome(f.observe(500, 74.99));
    outcome(f.observe(1000, 74.99));
    CHECK(!f.lifecycle.active(1));
    outcome(f.observe(1100, 75));
    outcome(f.observe(1600, 74.99));
    outcome(f.observe(2100, 75));
    outcome(f.observe(2600, 75));
    const auto open = change(f.observe(3100, 75), AlarmChange::raised, 3100).occurrence;
    outcome(f.observe(3200, 70));
    outcome(f.observe(3600, 70.01));
    outcome(f.observe(4100, 70));
    outcome(f.observe(4600, 70));
    outcome(f.observe(5100, 70));
    outcome(f.observe(5600, 70));
    CHECK(f.lifecycle.active(1) == open);
    CHECK(change(f.observe(6100, 70), AlarmChange::cleared, 6100).occurrence == open);
    CHECK(!f.lifecycle.active(1));
}

void delay() {
    Fixture f;
    outcome(f.observe(0, 80));
    outcome(f.observe(500, 80));
    outcome(f.observe(999, 80));
    CHECK(!f.lifecycle.active(1));
    const auto open = change(f.observe(1000, 80), AlarmChange::raised, 1000).occurrence;
    outcome(f.observe(1001, 0));
    for (const auto time : {1500, 2000, 2500, 3000}) { outcome(f.observe(time, 0)); }
    CHECK(f.lifecycle.active(1) == open);
    CHECK(change(f.observe(3001, 0), AlarmChange::cleared, 3001).occurrence == open);

    auto instant_rule = standard_rule;
    instant_rule.raise_delay_ms = 0;
    instant_rule.clear_delay_ms = 0;
    Fixture instant{instant_rule};
    outcome(instant.observe(1, 80));
    outcome(instant.observe(1, 80), Outcome::ignored);
    (void)change(instant.observe(2, 80), AlarmChange::raised, 2);
    outcome(instant.observe(3, 0));
    (void)change(instant.observe(4, 0), AlarmChange::cleared, 4);
}

void freshness() {
    Fixture f;
    const auto initial = sample(1, 0, 80);
    outcome(f.lifecycle.observe(1, initial, 0));
    outcome(f.lifecycle.observe(1, initial, 250), Outcome::ignored);
    outcome(f.lifecycle.observe(1, initial, 251)); // current snapshot is now stale
    outcome(f.lifecycle.observe(1, sample(2, 500, 80), 750)); // age is exactly allowed
    outcome(f.lifecycle.observe(1, sample(3, 500, 80), 751)); // re-projection has no fresh sample
    outcome(f.lifecycle.observe(1, sample(4, 800, 80), 800));
    outcome(f.lifecycle.observe(1, sample(7, 900, 80), 900));
    outcome(f.lifecycle.observe(1, sample(6, 950, 60), 950), Outcome::ignored);
    outcome(f.lifecycle.observe(1, sample(8, 850, 60), 950), Outcome::ignored);
    outcome(f.lifecycle.observe(1, sample(8, 951, 60), 950), Outcome::invalid_sample);
    outcome(f.lifecycle.observe(1, sample(8, 949, 60), 949), Outcome::clock_regressed);
    outcome(f.lifecycle.observe(1, sample(8, 1300, 80), 1300));
    outcome(f.lifecycle.observe(1, sample(9, 1799, 80), 1799));
    CHECK(!f.lifecycle.active(1));
    (void)change(f.lifecycle.observe(1, sample(10, 1800, 80), 1800), AlarmChange::raised, 1800);
}

void quality() {
    Fixture f;
    const auto active = f.raise();
    outcome(f.observe(1200, 0));
    outcome(f.observe(1700, 0));
    outcome(f.observe(2000, 0, Quality::stale));
    outcome(f.observe(2200, 0, Quality::unavailable));
    outcome(f.observe(2400, 0, Quality::invalid));
    outcome(f.observe(2600, std::nullopt));
    outcome(f.observe(2800, std::numeric_limits<double>::quiet_NaN()));
    outcome(f.observe(3000, -std::numeric_limits<double>::infinity()));
    CHECK(f.lifecycle.active(1) == active);
    for (const auto time : {3100, 3600, 4100, 4600, 5099}) { outcome(f.observe(time, 0)); }
    CHECK(change(f.observe(5100, 0), AlarmChange::cleared, 5100).occurrence == active);
}

void continuity() {
    Fixture f;
    outcome(f.lifecycle.observe(1, sample(1, 0, 80), 0));
    outcome(f.lifecycle.observe(1, sample(2, 600, 80), 600)); // gap boundary
    outcome(f.lifecycle.observe(1, sample(3, 1201, 80), 1201)); // gap just outside
    outcome(f.lifecycle.observe(1, sample(4, 1500, 80), 1500));
    outcome(f.lifecycle.observe(1, sample(1, 1700, 80, Quality::good, 2), 1700));
    outcome(f.lifecycle.observe(1, sample(5, 1699, 80), 1700), Outcome::ignored);
    outcome(f.lifecycle.observe(1, sample(2, 2200, 80, Quality::good, 2), 2200));
    const auto active = change(f.lifecycle.observe(1, sample(3, 2700, 80, Quality::good, 2), 2700),
        AlarmChange::raised, 2700).occurrence;
    outcome(f.lifecycle.observe(1, sample(4, 2800, 0, Quality::good, 2), 2800));
    outcome(f.lifecycle.observe(1, sample(1, 3200, 0, Quality::good, 2, 2), 3200));
    outcome(f.lifecycle.observe(1, sample(5, 3300, 0, Quality::good, 2), 3300), Outcome::ignored);
    outcome(f.lifecycle.observe(1, sample(2, 3700, 0, Quality::good, 2, 2), 3700));
    outcome(f.lifecycle.observe(1, sample(3, 4200, 0, Quality::good, 2, 2), 4200));
    outcome(f.lifecycle.observe(1, sample(4, 4700, 0, Quality::good, 2, 2), 4700));
    CHECK(f.lifecycle.active(1) == active);
    CHECK(change(f.lifecycle.observe(1, sample(5, 5200, 0, Quality::good, 2, 2), 5200),
        AlarmChange::cleared, 5200).occurrence == active);
}

void acknowledgment() {
    Fixture f;
    const auto first = f.raise();
    outcome(f.lifecycle.acknowledge(1, first.id, std::nullopt, 1010), Outcome::forbidden);
    outcome(f.lifecycle.acknowledge(1, first.id, 0, 1010), Outcome::forbidden);
    outcome(f.lifecycle.acknowledge(1, first.id + 1, 12, 1010), Outcome::occurrence_not_active);
    CHECK(f.lifecycle.active(1) == first);
    const auto acked = change(f.lifecycle.acknowledge(1, first.id, 12, 1020), AlarmChange::acknowledged, 1020).occurrence;
    const AlarmAcknowledgment original_ack{12, 1020};
    CHECK(acked.acknowledgment == original_ack);
    outcome(f.lifecycle.acknowledge(1, first.id, 99, 1020), Outcome::already_acknowledged);
    outcome(f.lifecycle.acknowledge(1, first.id, 12, 1030), Outcome::already_acknowledged);
    CHECK(f.lifecycle.active(1) == acked);
    for (const auto time : {1100, 1600, 2100, 2600}) { outcome(f.observe(time, 70)); }
    CHECK(change(f.observe(3100, 70), AlarmChange::cleared, 3100).occurrence == acked);
    outcome(f.lifecycle.acknowledge(1, first.id, 12, 3110), Outcome::occurrence_not_active);
    outcome(f.observe(3200, 75));
    outcome(f.observe(3700, 75));
    const auto second = change(f.observe(4200, 75), AlarmChange::raised, 4200).occurrence;
    CHECK(second.id != first.id && !second.acknowledgment);
    outcome(f.lifecycle.acknowledge(1, first.id, 12, 4201), Outcome::occurrence_not_active);
    CHECK(f.lifecycle.active(1) == second);
}

void maintenance() {
    Fixture f;
    outcome(f.observe(0, 80));
    outcome(f.observe(500, 80));
    outcome(f.lifecycle.set_maintenance(true, 900));
    outcome(f.observe(1000, 80));
    outcome(f.observe(1500, 80));
    outcome(f.lifecycle.set_maintenance(false, 1600));
    outcome(f.lifecycle.observe(1, sample(5, 1599, 80), 1600), Outcome::ignored);
    outcome(f.observe(1601, 80));
    outcome(f.observe(2101, 80));
    const auto active = change(f.observe(2601, 80), AlarmChange::raised, 2601).occurrence;
    outcome(f.lifecycle.set_maintenance(true, 2602));
    const auto acked = change(f.lifecycle.acknowledge(1, active.id, 44, 2603), AlarmChange::acknowledged, 2603).occurrence;
    for (const auto time : {2700, 3200, 3700, 4200, 4700}) { outcome(f.observe(time, 0)); }
    CHECK(f.lifecycle.active(1) == acked);
    outcome(f.lifecycle.set_maintenance(false, 4701));
    for (const auto time : {4800, 5300, 5800, 6300}) { outcome(f.observe(time, 0)); }
    CHECK(change(f.observe(6800, 0), AlarmChange::cleared, 6800).occurrence == acked);
}

void rule_revision() {
    Fixture f;
    const auto old = f.raise();
    auto change_rule = standard_rule;
    change_rule.high = 90;
    outcome(f.lifecycle.set_rule(change_rule, 1001), Outcome::obsolete_rule);
    CHECK(f.lifecycle.active(1) == old);
    change_rule.revision = 2;
    CHECK(change(f.lifecycle.set_rule(change_rule, 1100), AlarmChange::rule_replaced, 1100).occurrence == old);
    outcome(f.lifecycle.set_rule(change_rule, 1101), Outcome::ignored);
    outcome(f.lifecycle.acknowledge(1, old.id, 12, 1110), Outcome::occurrence_not_active);
    outcome(f.lifecycle.observe(1, sample(4, 1099, 95), 1110), Outcome::ignored);
    outcome(f.observe(1200, 90));
    outcome(f.observe(1700, 90));
    const auto replacement = change(f.observe(2200, 90), AlarmChange::raised, 2200).occurrence;
    CHECK(replacement.id > old.id && replacement.rule_revision == 2);
    outcome(f.lifecycle.remove_rule(1, 2, 2201), Outcome::obsolete_rule);
    CHECK(change(f.lifecycle.remove_rule(1, 3, 2202), AlarmChange::rule_removed, 2202).occurrence == replacement);
    CHECK(!f.lifecycle.active(1));
    outcome(f.observe(2300, 95), Outcome::unknown_rule);
}

void capacity() {
    AlarmLifecycle lifecycle;
    auto rule = standard_rule;
    rule.high = rule.low;
    outcome(lifecycle.set_rule(rule, 0), Outcome::invalid_rule);
    rule = standard_rule;
    rule.high = std::numeric_limits<double>::infinity();
    outcome(lifecycle.set_rule(rule, 0), Outcome::invalid_rule);
    rule = standard_rule;
    rule.max_gap_ms = 0;
    outcome(lifecycle.set_rule(rule, 0), Outcome::invalid_rule);
    rule = standard_rule;
    rule.clear_delay_ms = -1;
    outcome(lifecycle.set_rule(rule, 0), Outcome::invalid_rule);
    rule = standard_rule;
    const auto limit = static_cast<AlarmRuleId>(max_alarm_rules);
    for (AlarmRuleId id = 1; id <= limit; ++id) {
        rule.id = id;
        outcome(lifecycle.set_rule(rule, 0));
    }
    rule.id = limit + 1;
    outcome(lifecycle.set_rule(rule, 0), Outcome::capacity);
    outcome(lifecycle.remove_rule(1, 2, 0));
    outcome(lifecycle.set_rule(rule, 0));
    outcome(lifecycle.observe(rule.id, sample(1, 0, 80, Quality::good, 0), 0), Outcome::invalid_sample);
    auto wrong_source = sample(1, 0, 80);
    wrong_source.source += 1;
    outcome(lifecycle.observe(rule.id, wrong_source, 0), Outcome::invalid_sample);
    outcome(lifecycle.observe(1, sample(1, 0, 80), 0), Outcome::unknown_rule);
}

void storm() {
    AlarmLifecycle lifecycle;
    auto rule = standard_rule;
    rule.raise_delay_ms = 1;
    rule.clear_delay_ms = 1;
    const auto limit = static_cast<AlarmRuleId>(max_alarm_rules);
    for (AlarmRuleId id = 1; id <= limit; ++id) {
        rule.id = id;
        outcome(lifecycle.set_rule(rule, 0));
    }
    AlarmOccurrenceId last_id{};
    std::uint64_t sequence{};
    std::int64_t clock{};
    constexpr unsigned cycles = 4096;
    for (unsigned cycle = 0; cycle < cycles; ++cycle) {
        for (AlarmRuleId id = 1; id <= limit; ++id) {
            ++clock;
            outcome(lifecycle.observe(id, sample(++sequence, clock, 80), clock));
            ++clock;
            const auto open = change(lifecycle.observe(id, sample(++sequence, clock, 80), clock),
                AlarmChange::raised, clock).occurrence;
            CHECK(open.id > last_id);
            last_id = open.id;
            (void)change(lifecycle.acknowledge(id, open.id, id, clock), AlarmChange::acknowledged, clock);
            outcome(lifecycle.acknowledge(id, open.id, id, clock), Outcome::already_acknowledged);
            ++clock;
            outcome(lifecycle.observe(id, sample(++sequence, clock, 0), clock));
            ++clock;
            const auto closed = change(lifecycle.observe(id, sample(++sequence, clock, 0), clock), AlarmChange::cleared, clock);
            CHECK(closed.occurrence.id == open.id && closed.occurrence.acknowledgment);
            CHECK(!lifecycle.active(id));
        }
    }
    CHECK(last_id == static_cast<AlarmOccurrenceId>(cycles) * limit);
    std::cout << "rules=" << limit << " samples=" << sequence << " occurrences=" << last_id
        << " evaluator_bytes=" << sizeof(lifecycle) << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    constexpr std::pair<std::string_view, void (*)()> cases[] = {{"thresholds", thresholds}, {"delay", delay},
        {"freshness", freshness}, {"quality", quality}, {"continuity", continuity},
        {"acknowledgment", acknowledgment}, {"maintenance", maintenance}, {"rule_revision", rule_revision},
        {"capacity", capacity}, {"storm", storm}};
    try {
        CHECK(argc == 2);
        const auto entry = std::ranges::find_if(cases, [&](const auto& check) { return check.first == argv[1]; });
        CHECK(entry != std::end(cases));
        entry->second();
        std::cout << entry->first << " PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
