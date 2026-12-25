#include "test_support.hpp"

#include <sbk_edge/manager/config_owner.hpp>
#include <sbk_edge/manager/confirmed_observation_mailbox.hpp>
#include <sbk_edge/manager/confirmed_event_projection.hpp>
#include <sbk_edge/manager/confirmed_journal_service.hpp>
#include <sbk_edge/manager/config_apply_alarm_source.hpp>

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <fstream>
#include <iostream>
#include <latch>
#include <limits>
#include <string_view>
#include <thread>
#include <vector>
#include <sys/stat.h>

namespace obs = sbk::edge::observability;
namespace storage = sbk::edge::storage;
using namespace sbk::edge::manager;

namespace {

constexpr std::int64_t fixture_utc_ms = 1'799'000'000'000;
constexpr auto largest_revision = std::numeric_limits<std::uint64_t>::max();

OwnerResult confirmed_result(std::uint64_t revision = largest_revision) {
    OwnerResult result;
    result.action = OwnerAction::confirm;
    result.outcome = OwnerOutcome::saved;
    result.store_outcome = storage::StoreOutcome::saved;
    result.store_state = storage::StoreState::ready;
    result.version = storage::ConfigVersion{"11111111111111111111111111111111", "local",
        "22222222222222222222222222222222", revision, "33333333333333333333333333333333"};
    return result;
}

ConfirmedObservation observation(std::uint64_t revision = largest_revision) {
    std::optional<ConfirmedObservation> output;
    CHECK(ConfirmedObservation::capture(confirmed_result(revision), fixture_utc_ms, output) == ConfirmationCapture::observed);
    return *output;
}

class Writer final : public ProjectionWriter {
public:
    obs::JournalError append(const obs::Event& event, obs::AppendReceipt& receipt) noexcept override {
        ++calls;
        observed = event;
        receipt = supplied_receipt;
        return result;
    }

    unsigned calls{};
    obs::Event observed;
    obs::JournalError result{};
    obs::AppendReceipt supplied_receipt{1, 1, 0};
};

void confirmation() {
    auto output = std::optional{observation()};
    for (const auto action : {OwnerAction::save, OwnerAction::receive_receipt, OwnerAction::start_apply,
                              OwnerAction::query_operation}) {
        auto input = confirmed_result();
        input.action = action;
        CHECK(ConfirmedObservation::capture(input, fixture_utc_ms, output) == ConfirmationCapture::ignored && !output);
    }
    for (const auto outcome : {OwnerOutcome::accepted, OwnerOutcome::no_change, OwnerOutcome::indeterminate}) {
        auto input = confirmed_result();
        input.outcome = outcome;
        CHECK(ConfirmedObservation::capture(input, fixture_utc_ms, output) == ConfirmationCapture::ignored && !output);
    }
    auto input = confirmed_result();
    input.store_outcome = storage::StoreOutcome::commit_indeterminate;
    CHECK(ConfirmedObservation::capture(input, fixture_utc_ms, output) == ConfirmationCapture::invalid && !output);
    input = confirmed_result();
    input.version.reset();
    CHECK(ConfirmedObservation::capture(input, fixture_utc_ms, output) == ConfirmationCapture::invalid && !output);
    input = confirmed_result(0);
    CHECK(ConfirmedObservation::capture(input, fixture_utc_ms, output) == ConfirmationCapture::invalid && !output);
    input = confirmed_result();
    CHECK(ConfirmedObservation::capture(input, std::nullopt, output) == ConfirmationCapture::invalid && !output);
    CHECK(ConfirmedObservation::capture(input, -1, output) == ConfirmationCapture::invalid && !output);
    input.store_state = storage::StoreState::reconcile_required;
    CHECK(ConfirmedObservation::capture(input, fixture_utc_ms, output) == ConfirmationCapture::invalid && !output);
}

void slot() {
    ConfirmedEventProjection projection;
    CHECK(projection.offer(observation()) == ProjectionOffer::queued);
    const auto next = observation(2);
    for (unsigned i = 0; i < 2048; ++i) { CHECK(projection.offer(next) == ProjectionOffer::full); }
    CHECK(projection.dropped_events() == 2048);

    Writer writer;
    for (const auto error : {obs::JournalError::busy, obs::JournalError::capacity}) {
        writer.result = error;
        const auto result = projection.flush_once(writer);
        CHECK(result.outcome == ProjectionFlush::deferred && result.error == error && !result.sequence);
        CHECK(projection.has_pending() && writer.observed.revision == largest_revision);
        CHECK(writer.observed.observed_utc_ms == fixture_utc_ms && !writer.observed.generation);
    }
    writer.result = obs::JournalError::none;
    const auto flushed = projection.flush_once(writer);
    CHECK(flushed.outcome == ProjectionFlush::written && flushed.sequence == 1 && !projection.has_pending());
    CHECK(writer.calls == 3 && writer.observed.revision == largest_revision);
    CHECK(projection.flush_once(writer).outcome == ProjectionFlush::empty && writer.calls == 3);
}

void stop() {
    ConfirmedEventProjection projection;
    const auto event = observation();
    CHECK(projection.offer(event) == ProjectionOffer::queued);
    projection.stop_accepting();
    CHECK(projection.offer(event) == ProjectionOffer::stopped && projection.has_pending());
    Writer writer;
    CHECK(projection.flush_once(writer).outcome == ProjectionFlush::written && !projection.has_pending());
    CHECK(projection.offer(event) == ProjectionOffer::stopped && projection.dropped_events() == 2);
}

void fence() {
    for (const auto error : {obs::JournalError::commit_unknown, obs::JournalError::io, obs::JournalError::none}) {
        ConfirmedEventProjection projection;
        const auto event = observation();
        CHECK(projection.offer(event) == ProjectionOffer::queued);
        Writer writer;
        writer.result = error;
        writer.supplied_receipt = {}; // Also test a reported success without a valid sequence.
        const auto effective = error == obs::JournalError::none ? obs::JournalError::commit_unknown : error;
        auto flushed = projection.flush_once(writer);
        CHECK(flushed.outcome == ProjectionFlush::fenced && flushed.error == effective && !flushed.sequence);
        CHECK(projection.has_pending() && projection.offer(event) == ProjectionOffer::fenced);
        writer.result = obs::JournalError::none;
        writer.supplied_receipt = {1, 1, 0};
        flushed = projection.flush_once(writer);
        CHECK(flushed.outcome == ProjectionFlush::fenced && flushed.error == effective && writer.calls == 1);
    }
}

void reopen() {
    const TempDirectory work;
    const auto db = work.path() / "confirmation.db";
    {
        obs::EventJournal journal;
        CHECK(journal.open(db, obs::JournalOpenMode::create_new, {8, 16}) == obs::JournalError::none);
        EventJournalWriter writer{journal};
        ConfirmedEventProjection projection;
        CHECK(projection.offer(observation()) == ProjectionOffer::queued);
        projection.stop_accepting();
        const auto flushed = projection.flush_once(writer);
        CHECK(flushed.outcome == ProjectionFlush::written && flushed.sequence == 1 && !projection.has_pending());
    }
    obs::EventJournal journal;
    CHECK(journal.open(db, obs::JournalOpenMode::open_existing, {8, 16}) == obs::JournalError::none);
    obs::JournalPage page;
    CHECK(journal.read_after(0, 2, page) == obs::JournalError::none && page.count == 1);
    const obs::Event expected{obs::EventSource::manager, obs::EventCode::config_applied, obs::Severity::info,
        fixture_utc_ms, largest_revision, std::nullopt};
    CHECK(page.records().front().event == expected && page.records().front().sequence == 1);
}

void mailbox() {
    ConfirmedObservationMailbox queue;
    constexpr std::size_t producers = 8;
    std::barrier start{static_cast<std::ptrdiff_t>(producers)};
    std::array<MailboxOffer, producers> offers{};
    std::vector<ConfirmedObservation> events;
    events.reserve(producers);
    for (std::size_t index = 0; index < producers; ++index) { events.push_back(observation(index + 1)); }
    std::vector<std::thread> threads;
    threads.reserve(producers);
    for (std::size_t index = 0; index < producers; ++index) {
        threads.emplace_back([&, index] {
            start.arrive_and_wait();
            offers[index] = queue.try_offer(events[index]);
        });
    }
    for (auto& thread : threads) { thread.join(); }
    unsigned queued = 0;
    unsigned full = 0;
    for (const auto offer : offers) {
        queued += offer == MailboxOffer::queued;
        full += offer == MailboxOffer::full;
    }
    CHECK(queued == 1 && full == producers - 1 && queue.dropped_events() == full);

    std::optional<ConfirmedObservation> delivered;
    CHECK(queue.try_take(delivered) && delivered);
    ConfirmedEventProjection projection;
    CHECK(projection.offer(*delivered) == ProjectionOffer::queued);
    Writer writer;
    CHECK(projection.flush_once(writer).outcome == ProjectionFlush::written);
    CHECK(writer.observed.revision && *writer.observed.revision >= 1 &&
          *writer.observed.revision <= producers);
    CHECK(!queue.try_take(delivered) && !delivered);
    CHECK(!queue.wait_until(std::chrono::steady_clock::now() + std::chrono::milliseconds{5}, delivered));

    std::latch waiting{1};
    std::atomic<bool> woke{};
    std::thread waiter{[&] {
        std::optional<ConfirmedObservation> received;
        waiting.count_down();
        woke = !queue.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds{2}, received) && !received;
    }};
    waiting.wait();
    queue.close();
    waiter.join();
    CHECK(woke && queue.try_offer(observation()) == MailboxOffer::closed);
    CHECK(queue.dropped_events() == full + 1);

    ConfirmedObservationMailbox drain_after_close;
    CHECK(drain_after_close.try_offer(observation(42)) == MailboxOffer::queued);
    drain_after_close.close();
    CHECK(drain_after_close.wait_until(std::chrono::steady_clock::now(), delivered) && delivered);
    ConfirmedEventProjection drained_projection;
    CHECK(drained_projection.offer(*delivered) == ProjectionOffer::queued);
    CHECK(drained_projection.flush_once(writer).outcome == ProjectionFlush::written);
    CHECK(writer.observed.revision == 42 && !drain_after_close.try_take(delivered));
}

void service() {
    const TempDirectory work;
    ConfirmedJournalService stopped;
    CHECK(stopped.stop(std::chrono::milliseconds{0}).state == JournalServiceState::stopped);
    CHECK(!stopped.start(work.path()));

    {
        ConfirmedJournalService first;
        CHECK(first.start(work.path(), {8, 16}));
        CHECK(first.wait_ready(std::chrono::steady_clock::now() + std::chrono::seconds{2}) == JournalServiceState::running);
        CHECK(first.try_offer(observation(7)) == MailboxOffer::queued);
        const auto done = first.stop(std::chrono::milliseconds{500});
        CHECK(done.state == JournalServiceState::stopped && done.written == 1 && !done.pending);
        CHECK(first.try_offer(observation(8)) == MailboxOffer::closed);
    }
    {
        ConfirmedJournalService reopened;
        CHECK(reopened.start(work.path(), {8, 16}));
        CHECK(reopened.wait_ready(std::chrono::steady_clock::now() + std::chrono::seconds{2}) == JournalServiceState::running);
        CHECK(reopened.try_offer(observation(8)) == MailboxOffer::queued);
        CHECK(reopened.stop(std::chrono::milliseconds{500}).written == 1);
    }
    obs::EventJournal reader;
    CHECK(reader.open(work.path() / "events.db", obs::JournalOpenMode::open_existing, {8, 16}) == obs::JournalError::none);
    obs::JournalPage page;
    CHECK(reader.read_after(0, 3, page) == obs::JournalError::none && page.count == 2);
    CHECK(page.records()[0].event.revision == 7 && page.records()[1].event.revision == 8);
}

void service_path() {
    const TempDirectory work;
    CHECK(::chmod(work.path().c_str(), 0755) == 0);
    ConfirmedJournalService invalid;
    CHECK(invalid.start(work.path()));
    CHECK(invalid.wait_ready(std::chrono::steady_clock::now() + std::chrono::seconds{2}) == JournalServiceState::failed);
    CHECK(invalid.status().error == obs::JournalError::invalid &&
          invalid.try_offer(observation()) == MailboxOffer::closed);
    CHECK(invalid.stop(std::chrono::milliseconds{0}).state == JournalServiceState::failed);
    CHECK(!std::filesystem::exists(work.path() / "events.db"));
    CHECK(::chmod(work.path().c_str(), 0700) == 0);

    const auto file = work.path() / "events.db";
    { std::ofstream foreign{file}; foreign << "foreign"; }
    CHECK(::chmod(file.c_str(), 0644) == 0);
    ConfirmedJournalService wrong_db;
    CHECK(wrong_db.start(work.path()));
    CHECK(wrong_db.wait_ready(std::chrono::steady_clock::now() + std::chrono::seconds{2}) == JournalServiceState::failed);
    CHECK(wrong_db.status().error == obs::JournalError::invalid);
    CHECK(wrong_db.stop(std::chrono::milliseconds{0}).state == JournalServiceState::failed);
}

void service_alarm_version() {
    const TempDirectory work;
    ConfirmedJournalService journal;
    CHECK(journal.start(work.path(), {8, 16}));
    CHECK(journal.wait_ready(std::chrono::steady_clock::now() + std::chrono::seconds{2}) == JournalServiceState::running);
    OwnerStatus status;
    status.lifecycle = OwnerLifecycle::running;
    status.readiness = ConfigReadiness::ready;
    status.apply_phase = ApplyPhase::failed;
    auto version = *confirmed_result(42).version;
    const auto sample = [&] {
        const auto mono = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return ConfigApplyAlarmSource::capture(&status, &version, true, mono, fixture_utc_ms);
    };
    CHECK(journal.try_offer_alarm(sample()) == MailboxOffer::queued);
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    version.config_epoch = "44444444444444444444444444444444";
    version.revision = 43;
    CHECK(journal.try_offer_alarm(sample()) == MailboxOffer::queued);
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    CHECK(journal.status().alarms_written == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    CHECK(journal.try_offer_alarm(sample()) == MailboxOffer::queued);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (journal.status().alarms_written == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    CHECK(journal.status().alarms_written == 1);
    CHECK(journal.stop(std::chrono::milliseconds{500}).state == JournalServiceState::stopped);
    obs::EventJournal reader;
    CHECK(reader.open(work.path() / "events.db", obs::JournalOpenMode::open_existing, {8, 16}) == obs::JournalError::none);
    obs::JournalPage page;
    CHECK(reader.read_after(0, 4, page) == obs::JournalError::none && page.count == 1);
    CHECK(page.records()[0].event.code == obs::EventCode::alarm_raised &&
          page.records()[0].event.revision == 43);
}

void alarm_source() {
    OwnerStatus status;
    status.lifecycle = OwnerLifecycle::running;
    status.readiness = ConfigReadiness::ready;
    status.apply_phase = ApplyPhase::failed;
    const auto version = *confirmed_result(42).version;
    auto sample = ConfigApplyAlarmSource::capture(&status, &version, true, 100, fixture_utc_ms);
    CHECK(sample.version == version && sample.observation.state == obs::ConditionObservation::active &&
          sample.observation.revision == 42 && sample.observation.observed_utc_ms == fixture_utc_ms);
    status.apply_phase = ApplyPhase::applied;
    sample = ConfigApplyAlarmSource::capture(&status, &version, true, 200, fixture_utc_ms + 100);
    CHECK(sample.observation.state == obs::ConditionObservation::clear);
    status.apply_phase = ApplyPhase::applying;
    sample = ConfigApplyAlarmSource::capture(&status, &version, true, 300, fixture_utc_ms + 200);
    CHECK(sample.observation.state == obs::ConditionObservation::unavailable);
    status.apply_phase = ApplyPhase::failed;
    for (const auto& unavailable : {
             ConfigApplyAlarmSource::capture(&status, &version, false, 400, fixture_utc_ms),
             ConfigApplyAlarmSource::capture(&status, &version, true, 400, std::nullopt),
             ConfigApplyAlarmSource::capture(nullptr, nullptr, false, 400, fixture_utc_ms)}) {
        CHECK(unavailable.observation.state == obs::ConditionObservation::unavailable);
    }
    status.reset.phase = ResetRunPhase::pending;
    CHECK(ConfigApplyAlarmSource::capture(&status, &version, true, 500, fixture_utc_ms).observation.state ==
          obs::ConditionObservation::unavailable);

    AlarmSampleMailbox mailbox;
    const auto first = ConfigApplyAlarmSource::capture(&status, &version, true, 600, fixture_utc_ms);
    CHECK(mailbox.try_offer(first) == MailboxOffer::queued);
    CHECK(mailbox.try_offer(first) == MailboxOffer::full && mailbox.dropped_events() == 1);
    std::optional<ConfigApplyAlarmSample> delivered;
    CHECK(mailbox.try_take(delivered) && delivered && delivered->version == version);
    CHECK(!mailbox.try_take(delivered) && !delivered);
    mailbox.close();
    CHECK(mailbox.try_offer(first) == MailboxOffer::closed && mailbox.dropped_events() == 2);
}

void alarm_projection() {
    ConfirmedEventProjection projection;
    const obs::AlarmTransition raised{obs::EventSource::manager, obs::AlarmCondition::config_apply, true,
        100, fixture_utc_ms, 42, std::nullopt};
    CHECK(projection.offer_alarm(raised) == ProjectionOffer::queued);
    Writer writer;
    writer.result = obs::JournalError::capacity;
    CHECK(projection.flush_once(writer).outcome == ProjectionFlush::deferred && projection.has_pending());
    CHECK(writer.observed.code == obs::EventCode::alarm_raised &&
          writer.observed.alarm_condition == obs::AlarmCondition::config_apply &&
          writer.observed.revision == 42 && writer.observed.observed_utc_ms == fixture_utc_ms);
    writer.result = obs::JournalError::none;
    CHECK(projection.flush_once(writer).outcome == ProjectionFlush::written && !projection.has_pending());
    auto invalid = raised;
    invalid.observed_utc_ms.reset();
    CHECK(projection.offer_alarm(invalid) == ProjectionOffer::invalid);
    const obs::AlarmTransition cleared{obs::EventSource::manager, obs::AlarmCondition::config_apply, false,
        200, fixture_utc_ms + 100, 42, std::nullopt};
    CHECK(projection.offer_alarm(cleared) == ProjectionOffer::queued);
    CHECK(projection.flush_once(writer).outcome == ProjectionFlush::written);
    CHECK(writer.observed.code == obs::EventCode::alarm_cleared && writer.observed.severity == obs::Severity::info);

    ConfirmedEventProjection uncertain;
    CHECK(uncertain.offer_alarm(raised) == ProjectionOffer::queued);
    writer.result = obs::JournalError::commit_unknown;
    const auto calls_before = writer.calls;
    CHECK(uncertain.flush_once(writer).outcome == ProjectionFlush::fenced && uncertain.has_pending());
    writer.result = obs::JournalError::none;
    CHECK(uncertain.flush_once(writer).outcome == ProjectionFlush::fenced && writer.calls == calls_before + 1);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        CHECK(argc == 2);
        const std::pair<std::string_view, void (*)()> cases[] = {
            {"confirmation", confirmation}, {"slot", slot}, {"stop", stop}, {"fence", fence}, {"reopen", reopen},
            {"mailbox", mailbox},
            {"service", service}, {"service_path", service_path}, {"service_alarm_version", service_alarm_version},
            {"alarm_source", alarm_source}, {"alarm_projection", alarm_projection},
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
