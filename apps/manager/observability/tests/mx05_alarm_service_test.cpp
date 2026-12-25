#include <sbk_edge/manager/mx05_alarm_service.hpp>
#include <sbk_edge/manager/mx05_alarm_ipc.hpp>

#include <atomic>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::manager;
using namespace std::chrono_literals;
using northbound::EvnProjection;
using observability::AlarmChange;
using Result = Mx05CommandResult;
constexpr auto power = static_cast<std::size_t>(northbound::EvnMetric::production_kw);

void check(bool test, const char* message) {
    if (!test) { throw std::runtime_error(message); }
}

Mx05Clock::time_point tick(int ms) { return Mx05Clock::time_point{} + std::chrono::milliseconds{ms}; }

EvnProjection projection(std::uint64_t sequence, int sampled, int captured, domain::RuntimeEpoch epoch = {{1}},
    std::uint64_t revision = 1) {
    EvnProjection view{};
    view.capture = {{epoch, revision}, sequence, tick(captured), 1000ms, 500ms};
    view.fields[power] = {
        domain::PointQuality::good, 80, tick(sampled), tick(sampled)};
    return view;
}

void telemetry() {
    observability::AlarmLifecycle lifecycle;
    check(lifecycle.set_rule(mx05_production_rule, 0).outcome == observability::AlarmLifecycleOutcome::accepted, "rule setup");
    Mx05TelemetryInput input;
    check(!input.update(lifecycle, projection(1, 1000, 1001), tick(1002)), "first sample starts delay");
    check(!input.update(lifecycle, projection(2, 1000, 1400), tick(1400)) && input.reading()->capture.sequence == 1,
        "new capture of cached point cannot advance delay");
    check(!input.update(lifecycle, projection(3, 1500, 1501), tick(1502)), "middle sample");
    check(!input.update(lifecycle, projection(2, 1400, 1401), tick(1503)) && input.reading()->capture.sequence == 3,
        "reordered capture");
    check(!input.update(lifecycle, projection(20, 1501, 1600, {{1}}, 0), tick(1600)) && !input.reading(), "invalid scope");
    check(!input.update(lifecycle, projection(4, 2000, 2001), tick(2002)), "invalid capture reset candidate");
    auto stale = projection(5, 2400, 2401);
    stale.fields[power].oldest_sample_at = tick(1799);
    check(!input.update(lifecycle, stale, tick(2401)) && !input.reading(), "oldest contributor stale");
    auto reversed = projection(6, 2450, 2500);
    reversed.fields[power].oldest_sample_at = tick(2480);
    check(!input.update(lifecycle, reversed, tick(2500)) && !input.reading(), "reversed sample range");
    auto missing = projection(7, 2500, 2500);
    missing.fields[power] = {};
    check(!input.update(lifecycle, missing, tick(2500)) && !input.reading(), "missing field");
    check(!input.update(lifecycle, projection(1, 2600, 2601, {{2}}), tick(2602)), "new epoch starts delay");
    check(!input.update(lifecycle, projection(8, 2550, 2551), tick(2650)) && input.reading()->capture.scope.runtime_epoch.bytes[0] == 2,
        "old epoch replay cannot replace new epoch");
    check(!input.update(lifecycle, projection(2, 3100, 3101, {{2}}), tick(3102)), "new epoch intermediate sample");
    const auto active = input.update(lifecycle, projection(3, 3600, 3601, {{2}}), tick(3602));
    check(active && active->change == AlarmChange::raised && active->confirmed_mono_ms == 3602, "aligned fresh samples raise");
    check(!input.update(lifecycle, std::nullopt, tick(3650)) && !input.reading() && lifecycle.active(mx05_production_rule.id),
        "failed poll keeps active occurrence");
    check(!input.update(lifecycle, projection(4, 3600, 3700, {{2}}), tick(3701)) && !input.reading(),
        "old point cannot recover availability");
    std::cout << "adapter: sample ordering, freshness, epoch, loss and recovery passed\n";
}

void worker() {
    const domain::RuntimeEpoch epoch{{1}};
    auto no_data = [](auto) -> std::optional<EvnProjection> { return {}; };
    Mx05AlarmService reader{epoch, std::nullopt, no_data};
    check(reader.acknowledge({epoch, 1, 1}, Mx05Clock::now() + 1s) == Result::forbidden, "read-only actor");
    check(reader.set_maintenance(true, Mx05Clock::now() + 1s) == Result::forbidden, "read-only maintenance");
    reader.stop();
    check(!reader.view().running && reader.acknowledge({epoch, 1, 1}, Mx05Clock::now() + 1s) == Result::stopped,
        "stop closes admission");

    std::promise<void> entered, release;
    auto polling = entered.get_future();
    auto gate = release.get_future();
    bool first = true;
    Mx05AlarmService service{epoch, 12, [&](auto) -> std::optional<EvnProjection> {
        if (std::exchange(first, false)) {
            entered.set_value();
            (void)gate.wait_for(2s);
        }
        return {};
    }};
    check(polling.wait_for(1s) == std::future_status::ready, "fake poll entered");
    const auto deadline = Mx05Clock::now() + 700ms;
    std::vector<std::future<Result>> jobs;
    for (std::size_t i = 0; i < mx05_command_limit; ++i) {
        jobs.push_back(std::async(std::launch::async, [&] { return service.set_maintenance(true, deadline); }));
    }
    while (service.view().queue_depth < mx05_command_limit && Mx05Clock::now() < deadline) { std::this_thread::sleep_for(1ms); }
    check(service.view().queue_depth == mx05_command_limit, "concurrent commands admitted while poll waits");
    check(service.acknowledge({epoch, 1, 1}, Mx05Clock::now() + 1s) == Result::busy, "queue full fails closed");
    for (auto& job : jobs) { check(job.get() == Result::deadline_expired, "expired queued commands"); }
    release.set_value();
    const auto later = Mx05Clock::now() + 1s;
    while (service.view().queue_depth && Mx05Clock::now() < later) { std::this_thread::sleep_for(1ms); }
    const auto state = service.view();
    check(!state.maintenance && state.queue_depth == 0 && state.acknowledged == 0 && state.queue_peak == mx05_command_limit,
        "expired jobs have zero effects");
    check(service.acknowledge({{{2}}, 1, 1}, later) == Result::stale_manager, "old Manager token");
    check(service.acknowledge({epoch, 1, 1}, later) == Result::occurrence_not_active, "unknown occurrence");
    std::cout << "worker: read-only actor, queue peak " << state.queue_peak << ", expiry and shutdown passed\n";
}

void ipc_boundary() {
    namespace mc = ipc::manager_config;
    std::promise<void> entered, release;
    auto started = entered.get_future();
    auto gate = release.get_future();
    bool first = true;
    auto service = std::make_shared<Mx05AlarmService>(domain::RuntimeEpoch{{1}}, std::nullopt,
        [&](auto) -> std::optional<EvnProjection> {
            if (std::exchange(first, false)) { entered.set_value(); (void)gate.wait_for(1s); }
            return {};
        });
    Mx05AlarmIpc adapter(service, {{"operator", 12}});
    check(started.wait_for(1s) == std::future_status::ready, "IPC fake poll entered");
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Mx05Clock::now().time_since_epoch()).count();
    mc::RequestContext context{"foreign", {{1}}, {{1}}, now, now + 500'000'000};
    const mc::AlarmAckRequest ack{{{2}}, 1, 1, "operator"};
    check(std::get<mc::Error>(*adapter.handle(context, ack)).code == ipc::ErrorCode::forbidden, "foreign IPC peer");
    context.principal = mx05_web_principal;
    auto unknown = ack;
    unknown.account = "unprovisioned";
    check(std::get<mc::Error>(*adapter.handle(context, unknown)).code == ipc::ErrorCode::forbidden, "unprovisioned actor");
    check(!adapter.handle(context, ack) && !adapter.handle(context, ack) && service->view().queue_depth == 1,
        "request polled twice but queued once");
    check(std::holds_alternative<mc::AlarmView>(*adapter.handle(context, mc::GetAlarmView{})), "read while ACK pending");
    release.set_value();
    const auto until = Mx05Clock::now() + 250ms;
    std::optional<mc::Payload> response;
    do {
        response = adapter.handle(context, ack);
        if (!response) { std::this_thread::sleep_for(1ms); }
    } while (!response && Mx05Clock::now() < until);
    check(response && std::get<mc::AlarmAckReply>(*response).outcome == mc::AlarmAckOutcome::stale_manager,
        "old Manager token forwarded once");
    context.now_ns = context.deadline_ns;
    check(std::get<mc::Error>(*adapter.handle(context, ack)).code == ipc::ErrorCode::deadline_expired, "IPC expired request");
    adapter.closed();
    service->stop();
    check(service->view().acknowledged == 0 && !service->view().running, "expired and denied ACK have no effects");
    std::cout << "IPC: principal, actor, pending, stale epoch and expiry passed\n";
}

void pending_ack(bool stop_owner) {
    const domain::RuntimeEpoch epoch{{1}};
    std::atomic_bool hold_poll{false};
    std::promise<void> entered, release;
    auto held = entered.get_future();
    auto gate = release.get_future();
    std::uint64_t sequence = 0;
    Mx05AlarmService service{epoch, std::nullopt, [&](auto) -> std::optional<EvnProjection> {
        if (hold_poll.exchange(false)) {
            entered.set_value();
            (void)gate.wait_for(3s);
        }
        const auto now = Mx05Clock::now();
        auto sample = projection(++sequence, 0, 0);
        sample.capture.captured_at = now;
        sample.fields[power].oldest_sample_at = now;
        sample.fields[power].newest_sample_at = now;
        return sample;
    }};
    const auto raised_by = Mx05Clock::now() + 5s;
    auto view = service.view();
    while (!view.active && Mx05Clock::now() < raised_by) {
        std::this_thread::sleep_for(5ms);
        view = service.view();
    }
    check(view.active.has_value(), "fixture raised actual occurrence");
    const auto token = Mx05Ack{epoch, view.active->rule, view.active->id};
    hold_poll = true;
    check(held.wait_for(2s) == std::future_status::ready, "poll held for pending ACK");
    const auto deadline = Mx05Clock::now() + (stop_owner ? 1200ms : 80ms);
    auto reply = std::get<std::future<Result>>(service.queue_ack(token, 12, deadline));
    check(service.view().queue_depth == 1 && !service.view().active->acknowledgment, "valid ACK pending in owner queue");

    if (stop_owner) {
        // Fill the queue while poll is gated. A rejected probe can then distinguish
        // stopping from busy without adding more work.
        for (std::size_t i = 1; i < mx05_command_limit; ++i) {
            auto additional = service.queue_ack(token, 23, deadline);
            check(std::holds_alternative<std::future<Result>>(additional), "fill ACK queue");
        }
        auto stop = std::async(std::launch::async, [&] { service.stop(); });
        const auto stop_by = Mx05Clock::now() + 750ms;
        auto admitted_after = Result::busy;
        while (admitted_after == Result::busy && Mx05Clock::now() < stop_by) {
            admitted_after = std::get<Result>(service.queue_ack(token, 23, deadline));
            if (admitted_after == Result::busy) { std::this_thread::sleep_for(2ms); }
        }
        release.set_value();
        stop.get();
        check(admitted_after == Result::stopped, "owner closes admission before releasing poll");
        check(reply.wait_for(250ms) == std::future_status::ready && reply.get() == Result::stopped,
            "pending ACK gets terminal stopped reply");
    } else {
        check(reply.wait_until(deadline) == std::future_status::timeout, "queued ACK remained pending through deadline");
        release.set_value();
        check(reply.wait_for(1s) == std::future_status::ready && reply.get() == Result::deadline_expired,
            "expired ACK gets terminal reply");
    }
    const auto final = service.view();
    check(final.active && !final.active->acknowledgment && !final.acknowledged && !final.queue_depth,
        "pending ACK produced no change");
    std::cout << "pending ACK: " << (stop_owner ? "stop" : "expiry") << ", terminal reply and zero state changes passed\n";
}
}  // namespace

int main() {
    try {
        telemetry();
        worker();
        ipc_boundary();
        pending_ack(false);
        pending_ack(true);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
