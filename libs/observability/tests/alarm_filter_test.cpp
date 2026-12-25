#include "test_support.hpp"

#include <sbk_edge/observability/alarm_filter.hpp>

#include <iostream>
#include <set>
#include <string_view>

using namespace sbk::edge::observability;
namespace {

void observe(AlarmFilter& filter, ConditionObservation state, std::int64_t now,
             EventSource source = EventSource::runtime, AlarmCondition condition = AlarmCondition::service_health) {
    CHECK(filter.observe({source, condition, state, now, {}, {}, {}}) == AlarmError::none);
}

std::optional<AlarmTransition> drain(AlarmFilter& filter, std::int64_t now) {
    std::optional<AlarmTransition> output;
    CHECK(filter.drain(now, output) == AlarmError::none);
    return output;
}

void debounce() {
    AlarmFilter filter{{100, 20}};
    observe(filter, ConditionObservation::active, 0);
    observe(filter, ConditionObservation::clear, 30);
    observe(filter, ConditionObservation::active, 40);
    observe(filter, ConditionObservation::active, 139);
    CHECK(!drain(filter, 150)); // Silence does not confirm a transition.
    observe(filter, ConditionObservation::active, 151);
    CHECK((drain(filter, 151) == AlarmTransition{EventSource::runtime, AlarmCondition::service_health, true, 151, {}, {}, {}}));
    observe(filter, ConditionObservation::active, 155);
    observe(filter, ConditionObservation::clear, 160);
    observe(filter, ConditionObservation::clear, 260);
    CHECK((drain(filter, 260) == AlarmTransition{EventSource::runtime, AlarmCondition::service_health, false, 260, {}, {}, {}}));
    CHECK(!drain(filter, 1000));
}

void bounded() {
    AlarmFilter filter{{0, 10}};
    for (unsigned source = 1; source <= 5; ++source) {
        for (unsigned condition = 1; condition <= 3; ++condition) {
            const auto owner = static_cast<EventSource>(source);
            const auto key = static_cast<AlarmCondition>(condition);
            observe(filter, ConditionObservation::active, 0, owner, key);
            observe(filter, ConditionObservation::active, 0, owner, key);
        }
    }

    // Churn on an unpublished key updates its one slot. Other keys keep their turn.
    for (int i = 0; i < 500; ++i) {
        const auto state = (i % 2 == 0) ? ConditionObservation::clear : ConditionObservation::active;
        observe(filter, state, 1);
        observe(filter, state, 1);
    }
    CHECK(filter.coalesced_transitions() == 250);
    std::set<std::pair<EventSource, AlarmCondition>> reported;
    for (std::int64_t now = 1; now <= 141; now += 10) {
        const auto event = drain(filter, now);
        CHECK(event && event->active);
        CHECK(reported.emplace(event->source, event->condition).second);
        CHECK(!drain(filter, now + 9));
    }
    CHECK(reported.size() == 15);
    CHECK(!drain(filter, 155));
}

void recovery() {
    AlarmFilter filter{{10, 25}};
    observe(filter, ConditionObservation::active, 0);
    observe(filter, ConditionObservation::unavailable, 10);
    observe(filter, ConditionObservation::active, 11);
    CHECK(!drain(filter, 15));
    observe(filter, ConditionObservation::active, 21);
    const auto raised = drain(filter, 21);
    CHECK(raised && raised->active);
    observe(filter, ConditionObservation::clear, 22);
    observe(filter, ConditionObservation::unavailable, 32);
    CHECK(!drain(filter, 50));
    observe(filter, ConditionObservation::clear, 51);
    observe(filter, ConditionObservation::clear, 61);
    const auto cleared = drain(filter, 61);
    CHECK(cleared && !cleared->active);

    observe(filter, ConditionObservation::active, 62);
    observe(filter, ConditionObservation::active, 72);
    CHECK(!drain(filter, 72));
    const auto delayed = drain(filter, 86);
    CHECK(delayed && delayed->active && delayed->confirmed_mono_ms == 72);
}

void validation() {
    AlarmFilter invalid{{0, 0}};
    std::optional<AlarmTransition> output{AlarmTransition{}};
    CHECK(invalid.drain(0, output) == AlarmError::invalid_policy && !output);
    AlarmFilter filter{{1, 1}};
    CHECK(filter.observe({EventSource{}, AlarmCondition::service_health, ConditionObservation::active, 100, {}, {}, {}}) ==
          AlarmError::invalid_observation);
    CHECK(filter.observe({EventSource::manager, static_cast<AlarmCondition>(64), ConditionObservation::active, 100, {}, {}, {}}) ==
          AlarmError::invalid_observation);
    CHECK(filter.observe({EventSource::manager, AlarmCondition::service_health,
                          static_cast<ConditionObservation>(20), 100, {}, {}, {}}) == AlarmError::invalid_observation);
    CHECK(filter.observe({EventSource::manager, AlarmCondition::service_health,
                          ConditionObservation::active, 100, -1, 1, {}}) == AlarmError::invalid_observation);
    CHECK(filter.observe({EventSource::manager, AlarmCondition::service_health,
                          ConditionObservation::active, 100, 10, 0, {}}) == AlarmError::invalid_observation);
    observe(filter, ConditionObservation::active, 10);
    CHECK(filter.drain(9, output) == AlarmError::clock_regressed && !output);
    CHECK(filter.observe({EventSource::runtime, AlarmCondition::service_health, ConditionObservation::clear, 9, {}, {}, {}}) ==
          AlarmError::clock_regressed);
    observe(filter, ConditionObservation::active, 11);
    CHECK(drain(filter, 11).has_value());
}

void context() {
    AlarmFilter filter{{10, 50}};
    CHECK(filter.observe({EventSource::manager, AlarmCondition::config_apply,
                          ConditionObservation::active, 0, 1000, 7, {}}) == AlarmError::none);
    CHECK(filter.observe({EventSource::manager, AlarmCondition::config_apply,
                          ConditionObservation::active, 10, 1010, 8, {}}) == AlarmError::none);
    auto raised = drain(filter, 10);
    CHECK(raised && raised->active && raised->observed_utc_ms == 1010 && raised->revision == 8);
    CHECK(filter.observe({EventSource::manager, AlarmCondition::config_apply,
                          ConditionObservation::clear, 11, 1011, 9, {}}) == AlarmError::none);
    CHECK(filter.observe({EventSource::manager, AlarmCondition::config_apply,
                          ConditionObservation::clear, 21, 1021, 10, {}}) == AlarmError::none);
    CHECK(filter.has_pending());
    CHECK(!drain(filter, 50));
    auto cleared = drain(filter, 60);
    CHECK(cleared && !cleared->active && cleared->confirmed_mono_ms == 21 &&
          cleared->observed_utc_ms == 1021 && cleared->revision == 10);
    CHECK(!filter.has_pending());
}

void integration() {
    const TempDirectory work;
    const auto path = work.path() / "journal.db";
    constexpr std::int64_t fixture_utc_ms = 1'799'000'000'000;
    const Event expected[] = {
        {EventSource::runtime, EventCode::alarm_raised, Severity::warning, fixture_utc_ms, 42, 7,
            AlarmCondition::service_health},
        {EventSource::runtime, EventCode::alarm_raised, Severity::warning, fixture_utc_ms + 50, 43, 7,
            AlarmCondition::resource_availability},
        {EventSource::runtime, EventCode::alarm_cleared, Severity::info, fixture_utc_ms + 100, 44, 7,
            AlarmCondition::service_health},
    };
    {
        EventJournal journal;
        CHECK(journal.open(path, JournalOpenMode::create_new) == JournalError::none);
        AlarmFilter filter{{10, 50}};
        observe(filter, ConditionObservation::active, 0);
        observe(filter, ConditionObservation::active, 10);
        auto alarm = drain(filter, 10);
        CHECK(alarm && alarm->active);
        const Event raised{alarm->source, EventCode::alarm_raised, Severity::warning, fixture_utc_ms, 42, 7, alarm->condition};
        AppendReceipt written;
        CHECK(journal.append(std::span{&raised, 1}, written) == JournalError::none && written.last_sequence == 1);
        observe(filter, ConditionObservation::active, 11, EventSource::runtime, AlarmCondition::resource_availability);
        observe(filter, ConditionObservation::active, 21, EventSource::runtime, AlarmCondition::resource_availability);
        alarm = drain(filter, 60);
        CHECK(alarm && alarm->active);
        const Event separate{alarm->source, EventCode::alarm_raised, Severity::warning, fixture_utc_ms + 50, 43, 7,
            alarm->condition};
        CHECK(journal.append(std::span{&separate, 1}, written) == JournalError::none && written.last_sequence == 2);
        observe(filter, ConditionObservation::clear, 70);
        observe(filter, ConditionObservation::clear, 80);
        alarm = drain(filter, 110);
        CHECK(alarm && !alarm->active);
        const Event cleared{alarm->source, EventCode::alarm_cleared, Severity::info, fixture_utc_ms + 100, 44, 7,
            alarm->condition};
        CHECK(journal.append(std::span{&cleared, 1}, written) == JournalError::none && written.last_sequence == 3);
    }
    EventJournal journal;
    CHECK(journal.open(path, JournalOpenMode::open_existing) == JournalError::none);
    JournalPage page;
    CHECK(journal.read_after(0, 8, page) == JournalError::none && page.count == 3);
    for (std::size_t i = 0; i < page.count; ++i) {
        CHECK(page.records()[i].sequence == i + 1 && page.records()[i].event == expected[i]);
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        CHECK(argc == 2);
        const std::pair<std::string_view, void (*)()> cases[] = {
            {"debounce", debounce}, {"bounded", bounded}, {"recovery", recovery},
            {"validation", validation}, {"context", context}, {"integration", integration},
        };
        for (const auto& [name, run] : cases) {
            if (name == argv[1]) { run(); return 0; }
        }
        CHECK(false);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
