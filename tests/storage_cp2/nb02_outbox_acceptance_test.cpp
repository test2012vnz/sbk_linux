// NB02 acceptance for the durable outbox and its retry dispatcher. Runner without GTest:
//   nb02_outbox_acceptance_test <case> <scratch parent>
// Cases: ack_ordering_and_mismatch duplicate_policy_and_capture_monotonic quota_full_drop_stats_and_recovery
// retry_exponential_backoff_and_rate_limit offline_reconnect_and_reboot_persistence control_command_isolation
// mount_change_and_concurrent_metrics_tsan.
// TelemetryOutbox and OutboxRetryDispatcher are the production sources. Only the mounted-volume gate is a test
// double (nb02_fake_storage_volume.cpp); real ext4 mount fencing is covered by the QEMU/HIL fixtures.
#include "nb02_fake_storage_volume.hpp"
#include "outbox_retry_dispatcher.hpp"
#include "telemetry_outbox.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::connector;
namespace fs = std::filesystem;

void expect(bool condition, std::string_view message) {
    if (!condition) { throw std::runtime_error(std::string{message}); }
}

struct Scratch {
    explicit Scratch(const fs::path& parent) {
        auto pattern = (parent / "nb02-XXXXXX").string();
        const auto* name = mkdtemp(pattern.data());
        expect(name != nullptr, "mkdtemp");
        path = name;
        fs::create_directories(path / "mount" / "outbox");
        nb02_fake_volume::reset();
    }
    ~Scratch() {
        nb02_fake_volume::reset();
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    [[nodiscard]] platform::linux::VolumeLocation volume() const { return {path / "mount", "/dev/fake-sd"}; }
    fs::path path;
};

std::vector<std::uint8_t> payload_for(std::uint64_t capture, std::size_t size = 24) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) { bytes[i] = static_cast<std::uint8_t>('a' + (capture * 7 + i) % 26); }
    return bytes;
}

OutboxResult put(TelemetryOutbox& outbox, std::string_view stream, std::uint64_t capture, std::size_t size = 24) {
    const auto bytes = payload_for(capture, size);
    return outbox.put(stream, capture, bytes);
}

struct Published {
    std::string stream;
    std::uint64_t sequence{}, capture{};
    std::vector<std::uint8_t> payload;
    std::uint32_t packet_id{};
    std::int64_t now_ms{};
};

// Scripted transport: publish is accepted unless told otherwise and never acknowledges anything by itself.
class FakeTransport final : public OutboxTransport {
public:
    bool connected() const noexcept override { return online_.load(); }
    PublishAttemptResult publish(std::string_view stream, const OutboxMessage& message, std::int64_t now_ms) override {
        if (!online_.load()) { return {false, 0, true}; }
        if (refuse_) { return {}; }
        const auto id = next_id_++;
        sent.push_back({std::string{stream}, message.sequence, message.capture, message.payload, id, now_ms});
        return {true, id, false};
    }
    void set_online(bool value) { online_.store(value); }
    void set_refuse(bool value) { refuse_ = value; }
    [[nodiscard]] std::uint32_t last_id() const { return sent.back().packet_id; }
    std::vector<Published> sent;

private:
    std::atomic<bool> online_{true};
    bool refuse_{false};
    std::uint32_t next_id_{100};
};

// Publish the head of a stream and acknowledge it with the matching packet id.
bool deliver_one(OutboxRetryDispatcher& dispatcher, FakeTransport& transport, std::string_view stream, std::int64_t now) {
    if (dispatcher.step(stream, now) != DispatchAction::published) { return false; }
    return dispatcher.on_puback(stream, transport.last_id(), now);
}

// ---- 1. ack_ordering_and_mismatch ----
void ack_ordering_and_mismatch(const fs::path& parent) {
    Scratch scratch(parent);
    TelemetryOutbox outbox(scratch.volume());
    FakeTransport transport;
    OutboxRetryDispatcher dispatcher(outbox, transport);
    for (std::uint64_t c = 1; c <= 3; ++c) { expect(put(outbox, "alpha", c) == OutboxResult::ok, "put alpha"); }
    for (std::uint64_t c = 1; c <= 2; ++c) { expect(put(outbox, "beta", c * 10) == OutboxResult::ok, "put beta"); }

    expect(dispatcher.step("alpha", 0) == DispatchAction::published, "publish alpha head");
    const auto first_id = transport.last_id();
    expect(transport.sent.size() == 1 && transport.sent[0].sequence == 1, "alpha seq 1 on the wire");
    // One in flight per stream: nothing else is sent while waiting.
    expect(dispatcher.step("alpha", 1) == DispatchAction::waiting_ack && transport.sent.size() == 1, "single in-flight");
    expect(dispatcher.metrics("alpha").has_in_flight, "in-flight visible");

    // Wrong, zero and neighbouring packet ids never acknowledge anything.
    expect(!dispatcher.on_puback("alpha", first_id + 1, 2), "wrong packet id refused");
    expect(!dispatcher.on_puback("alpha", 0, 2), "zero packet id refused");
    expect(!dispatcher.on_puback("alpha", first_id - 1, 2), "stale packet id refused");
    auto stats = outbox.stream_stats("alpha");
    expect(stats.second == OutboxResult::ok && stats.first.pending_records == 3 && stats.first.acknowledged_sequence == 0,
        "mismatched PUBACKs removed nothing");
    expect(dispatcher.metrics("alpha").ack_mismatches == 3 && dispatcher.metrics("alpha").acked == 0, "mismatch counted");

    // Beta advances independently of alpha.
    expect(deliver_one(dispatcher, transport, "beta", 3), "beta head acknowledged");
    expect(outbox.stream_stats("beta").first.pending_records == 1, "beta consumed one");
    expect(outbox.stream_stats("alpha").first.pending_records == 3, "alpha unaffected by beta ACK");
    expect(!dispatcher.on_puback("alpha", transport.sent[1].packet_id, 3), "a beta packet id cannot acknowledge alpha");

    // The matching PUBACK consumes only the head; a duplicate or late copy removes nothing more.
    expect(dispatcher.on_puback("alpha", first_id, 4), "matching PUBACK");
    expect(!dispatcher.on_puback("alpha", first_id, 4), "duplicate PUBACK refused");
    stats = outbox.stream_stats("alpha");
    expect(stats.first.pending_records == 2 && stats.first.acknowledged_sequence == 1, "exactly one record removed");
    expect(!dispatcher.metrics("alpha").has_in_flight, "in-flight cleared by the matching ACK");
    expect(dispatcher.step("alpha", 5) == DispatchAction::published && transport.sent.back().sequence == 2,
        "next record follows in order");
    expect(!dispatcher.on_puback("alpha", first_id, 5), "late PUBACK of the old record cannot hit the new head");
    expect(outbox.stream_stats("alpha").first.pending_records == 2, "late PUBACK removed nothing");

    // Direct outbox ACKs are strictly ordered and idempotent for the past.
    OutboxMessage head;
    expect(outbox.peek("alpha", head) == OutboxResult::ok && head.sequence == 2, "head is sequence 2");
    expect(outbox.ack("alpha", 3) == OutboxResult::conflict, "out-of-order ACK refused");
    expect(outbox.ack("alpha", 0) == OutboxResult::conflict, "ACK 0 refused");
    expect(outbox.ack("alpha", 1) == OutboxResult::ok, "ACK of the past is idempotent");
    OutboxMessage forged = head;
    forged.capture += 1;
    expect(outbox.ack("alpha", forged) == OutboxResult::conflict, "ACK with a different capture refused");
    forged = head;
    forged.mount_id += 1;
    expect(outbox.ack("alpha", forged) == OutboxResult::conflict, "ACK from another mount refused");
    expect(outbox.ack("alpha", head) == OutboxResult::ok, "ACK of the head");
    expect(outbox.stream_stats("alpha").first.pending_records == 1, "one record left");
    expect(outbox.stream_stats("unknown-stream").first.pending_records == 0, "other streams read empty");
    expect(outbox.ack("unknown-stream", 1) == OutboxResult::conflict, "ACK on a stream with no state refused");
    expect(!dispatcher.on_puback("never-stepped", 1, 6), "PUBACK for an unknown stream refused");
}

// ---- 2. duplicate_policy_and_capture_monotonic ----
void duplicate_policy_and_capture_monotonic(const fs::path& parent) {
    Scratch scratch(parent);
    {
        TelemetryOutbox outbox(scratch.volume());
        expect(put(outbox, "dup", 10) == OutboxResult::ok, "first put");
        expect(put(outbox, "dup", 10) == OutboxResult::ok, "same capture and payload is idempotent");
        expect(put(outbox, "dup", 10) == OutboxResult::ok, "idempotent again");
        auto stats = outbox.stream_stats("dup").first;
        expect(stats.pending_records == 1 && stats.duplicate_replays == 2 && stats.next_sequence == 2 &&
            stats.last_capture == 10, "no second record, duplicates counted");
        const auto other = payload_for(11);
        expect(outbox.put("dup", 10, other) == OutboxResult::conflict, "same capture, other payload");
        expect(put(outbox, "dup", 9) == OutboxResult::conflict, "capture moving backwards");
        expect(put(outbox, "dup", 0) == OutboxResult::conflict, "capture 0");
        expect(outbox.put("dup", 12, {}) == OutboxResult::conflict, "empty payload");
        expect(put(outbox, "dup", 12, 64 * 1024 + 1) == OutboxResult::conflict, "oversized payload");
        expect(put(outbox, "dup", 12, 64 * 1024) == OutboxResult::ok, "largest payload");
        expect(put(outbox, "Bad Stream", 1) == OutboxResult::conflict, "invalid stream name");
        stats = outbox.stream_stats("dup").first;
        expect(stats.pending_records == 2 && stats.duplicate_replays == 2 && stats.dropped_full == 0, "counters stable");
        expect(outbox.stream_stats("Bad Stream").second == OutboxResult::conflict, "stats refuse an invalid stream");
        expect(put(outbox, "dup", 11) == OutboxResult::conflict, "capture between two stored ones is behind last_capture");
    }

    // Lost ACK: the same sequence, capture and payload is sent again, also across a reboot of both objects.
    FakeTransport first_boot;
    std::vector<Published> before;
    {
        TelemetryOutbox outbox(scratch.volume());
        OutboxRetryDispatcher dispatcher(outbox, first_boot);
        expect(dispatcher.step("dup", 0) == DispatchAction::published, "publish before the ACK is lost");
        before = first_boot.sent;
        expect(dispatcher.step("dup", 20'000) == DispatchAction::ack_timed_out, "ACK never arrives");
    }
    TelemetryOutbox outbox(scratch.volume());
    FakeTransport second_boot;
    OutboxRetryDispatcher dispatcher(outbox, second_boot);
    expect(dispatcher.step("dup", 0) == DispatchAction::published, "republish after restart");
    const auto& again = second_boot.sent.at(0);
    expect(again.sequence == before.at(0).sequence && again.capture == before.at(0).capture &&
        again.payload == before.at(0).payload && again.sequence == 1 && again.capture == 10, "identical identity replayed");
    expect(dispatcher.on_puback("dup", again.packet_id, 1), "ACK after the replay");
    // A capture that was already acknowledged cannot come back.
    expect(put(outbox, "dup", 10) == OutboxResult::conflict, "acknowledged capture cannot be re-enqueued");
    expect(outbox.stream_stats("dup").first.acknowledged_sequence == 1, "acknowledged sequence kept");
}

// ---- 3. quota_full_drop_stats_and_recovery ----
void quota_full_drop_stats_and_recovery(const fs::path& parent) {
    {
        Scratch scratch(parent);
        TelemetryOutbox outbox(scratch.volume(), OutboxLimits{14'848, 24 * 1024 * 1024, 3});
        for (std::uint64_t c = 1; c <= 3; ++c) { expect(put(outbox, "q", c) == OutboxResult::ok, "fill records"); }
        expect(put(outbox, "q", 4) == OutboxResult::full, "record quota");
        expect(put(outbox, "q", 4) == OutboxResult::full, "record quota again");
        auto stats = outbox.stream_stats("q").first;
        expect(stats.dropped_full == 2 && stats.pending_records == 3 && stats.next_sequence == 4 && stats.last_capture == 3,
            "drops counted, pending intact");
        OutboxMessage head;
        expect(outbox.peek("q", head) == OutboxResult::ok && head.sequence == 1 && head.payload == payload_for(1), "head intact");
        expect(put(outbox, "other", 1) == OutboxResult::ok, "quota is per stream");
        expect(outbox.ack("q", head) == OutboxResult::ok, "ACK frees room");
        expect(put(outbox, "q", 4) == OutboxResult::ok, "put succeeds after the ACK");
        stats = outbox.stream_stats("q").first;
        expect(stats.pending_records == 3 && stats.dropped_full == 2 && stats.last_capture == 4, "recovered");
        // The record that was dropped is simply not stored; capture 4 now carries the later payload.
        expect(put(outbox, "q", 5) == OutboxResult::full, "full again");
        expect(outbox.stream_stats("q").first.dropped_full == 3, "third drop");
    }
    {
        Scratch scratch(parent);
        TelemetryOutbox outbox(scratch.volume(), OutboxLimits{14'848, 1000, 4096});
        expect(put(outbox, "b", 1, 400) == OutboxResult::ok && put(outbox, "b", 2, 400) == OutboxResult::ok, "bytes fit");
        expect(put(outbox, "b", 3, 400) == OutboxResult::full, "byte quota");
        auto stats = outbox.stream_stats("b").first;
        expect(stats.pending_bytes == 800 && stats.pending_records == 2 && stats.dropped_full == 1, "byte accounting");
        OutboxMessage head;
        expect(outbox.peek("b", head) == OutboxResult::ok && outbox.ack("b", head) == OutboxResult::ok, "ack head");
        expect(put(outbox, "b", 3, 400) == OutboxResult::ok, "bytes freed by the ACK");
        expect(outbox.stream_stats("b").first.pending_bytes == 800, "bytes after recovery");
    }
    {
        Scratch scratch(parent);
        TelemetryOutbox outbox(scratch.volume(), OutboxLimits{32, 24 * 1024 * 1024, 4096});
        std::uint64_t accepted = 0;
        OutboxResult result = OutboxResult::ok;
        for (std::uint64_t c = 1; c <= 16 && result == OutboxResult::ok; ++c) {
            result = put(outbox, "p", c, 60'000);
            if (result == OutboxResult::ok) { ++accepted; }
        }
        expect(result == OutboxResult::full && accepted >= 1 && accepted < 16, "page quota reached");
        auto stats = outbox.stream_stats("p");
        expect(stats.second == OutboxResult::ok && stats.first.pending_records == accepted &&
            stats.first.dropped_full == 1, "page quota counted as a drop, pending intact");
        for (std::uint64_t s = 1; s <= accepted; ++s) {
            OutboxMessage head;
            expect(outbox.peek("p", head) == OutboxResult::ok && head.sequence == s && head.payload == payload_for(s, 60'000),
                "records readable after the page-quota failure");
            expect(outbox.ack("p", head) == OutboxResult::ok, "drain");
        }
        expect(put(outbox, "p", 100, 60'000) == OutboxResult::ok, "page quota released after ACKs");
    }
}

// ---- 4. retry_exponential_backoff_and_rate_limit ----
void retry_exponential_backoff_and_rate_limit(const fs::path& parent) {
    Scratch scratch(parent);
    for (const auto& bad : {RetryPolicy{0}, RetryPolicy{1000, 999}, RetryPolicy{1000, 60'000, 0},
        RetryPolicy{1000, 60'000, 1000, 0}, RetryPolicy{1000, 60'000, 1000, 1, 0}, RetryPolicy{-1}}) {
        TelemetryOutbox probe(scratch.volume());
        FakeTransport transport;
        bool threw = false;
        try { OutboxRetryDispatcher rejected(probe, transport, bad); } catch (const std::invalid_argument&) { threw = true; }
        expect(threw, "invalid policy is rejected");
    }

    TelemetryOutbox outbox(scratch.volume());
    FakeTransport transport;
    transport.set_refuse(true);
    const RetryPolicy policy{1'000, 8'000, 5'000, 100, 1'000};
    OutboxRetryDispatcher dispatcher(outbox, transport, policy);
    expect(dispatcher.step("r", 0) == DispatchAction::idle_empty, "empty stream");
    for (std::uint64_t c = 1; c <= 4; ++c) { expect(put(outbox, "r", c) == OutboxResult::ok, "put"); }

    // Failures double the wait: 1 s, 2 s, 4 s, then the 8 s cap.
    std::int64_t now = 0;
    const std::int64_t expected_delay[] = {1'000, 2'000, 4'000, 8'000, 8'000, 8'000};
    for (const auto delay : expected_delay) {
        expect(dispatcher.step("r", now) == DispatchAction::retry_scheduled, "attempt fails");
        expect(dispatcher.metrics("r").next_attempt_at_ms == now + delay, "exponential delay");
        expect(dispatcher.step("r", now + delay - 1) == DispatchAction::backoff_waiting, "waits for the backoff");
        now += delay;
    }
    expect(dispatcher.metrics("r").consecutive_failures == 6 && dispatcher.metrics("r").retried == 6, "failure counters");
    expect(transport.sent.empty(), "nothing reached the wire");

    // Success resets the backoff to zero.
    transport.set_refuse(false);
    expect(dispatcher.step("r", now) == DispatchAction::published, "publish after the outage");
    expect(dispatcher.on_puback("r", transport.last_id(), now + 10), "ACK");
    auto metrics = dispatcher.metrics("r");
    expect(metrics.consecutive_failures == 0 && metrics.next_attempt_at_ms == now + 10 && metrics.acked == 1,
        "backoff reset by an ACK");
    expect(dispatcher.step("r", now + 10) == DispatchAction::published, "no waiting after a success");

    // ACK timeout re-sends exactly the record that was not acknowledged.
    const auto sent_at = now + 10;
    const auto seq = transport.sent.back().sequence;
    expect(dispatcher.step("r", sent_at + 4'999) == DispatchAction::waiting_ack, "before the timeout");
    expect(dispatcher.step("r", sent_at + 5'000) == DispatchAction::ack_timed_out, "timeout fires");
    metrics = dispatcher.metrics("r");
    expect(metrics.ack_timeouts == 1 && !metrics.has_in_flight && metrics.consecutive_failures == 1 &&
        metrics.next_attempt_at_ms == sent_at + 5'000 + 1'000, "timeout schedules backoff");
    expect(outbox.stream_stats("r").first.pending_records == 3, "timeout does not delete the record");
    expect(!dispatcher.on_puback("r", transport.last_id(), sent_at + 5'001), "late PUBACK after the timeout is not trusted");
    expect(dispatcher.step("r", sent_at + 5'500) == DispatchAction::backoff_waiting, "backoff after the timeout");
    expect(dispatcher.step("r", sent_at + 6'000) == DispatchAction::published && transport.sent.back().sequence == seq,
        "same record re-sent");
    expect(dispatcher.on_puback("r", transport.last_id(), sent_at + 6'001), "ACK after the retry");

    // No overflow with huge numbers: the delay saturates at the cap.
    {
        TelemetryOutbox big_outbox(scratch.volume());
        FakeTransport refusing;
        refusing.set_refuse(true);
        const auto huge = std::numeric_limits<std::int64_t>::max();
        OutboxRetryDispatcher big(big_outbox, refusing, RetryPolicy{std::int64_t{1} << 40, huge / 2, 1000, 1, 1000});
        expect(put(big_outbox, "huge", 1) == OutboxResult::ok, "put huge");
        std::int64_t t = 0;
        for (int i = 0; i < 200; ++i) {
            const auto action = big.step("huge", t);
            expect(action == DispatchAction::retry_scheduled || action == DispatchAction::backoff_waiting, "huge backoff");
            const auto next = big.metrics("huge").next_attempt_at_ms;
            expect(next >= t, "no negative or wrapped deadline");
            t = std::max(t, std::min(next, huge - 1));
            if (next >= huge / 2) { break; }
        }
        const auto near_end = huge - 5;
        const auto first = big.step("huge", near_end);
        expect(first == DispatchAction::backoff_waiting || first == DispatchAction::retry_scheduled, "step near the end of time");
        expect(big.step("huge", near_end) == DispatchAction::backoff_waiting, "saturated deadline keeps waiting");
        expect(big.metrics("huge").next_attempt_at_ms >= near_end - 1, "deadline saturates instead of wrapping");
    }

    // Replay rate limit: 3 per 1000 ms window.
    {
        TelemetryOutbox rate_outbox(scratch.volume());
        FakeTransport rate_transport;
        OutboxRetryDispatcher limited(rate_outbox, rate_transport, RetryPolicy{1'000, 8'000, 5'000, 3, 1'000});
        for (std::uint64_t c = 1; c <= 10; ++c) { expect(put(rate_outbox, "rate", c) == OutboxResult::ok, "put rate"); }
        for (int i = 0; i < 3; ++i) { expect(deliver_one(limited, rate_transport, "rate", 5'000 + i), "burst within the window"); }
        expect(limited.step("rate", 5'500) == DispatchAction::rate_limited, "burst blocked");
        expect(limited.step("rate", 5'999) == DispatchAction::rate_limited, "still blocked");
        expect(rate_transport.sent.size() == 3 && limited.metrics("rate").rate_limited == 2, "blocked steps send nothing");
        expect(deliver_one(limited, rate_transport, "rate", 6'000), "next window opens");
        expect(rate_transport.sent.size() == 4 && rate_transport.sent.back().sequence == 4, "replay continues in order");
        // Another stream has its own window.
        expect(put(rate_outbox, "rate2", 1) == OutboxResult::ok && deliver_one(limited, rate_transport, "rate2", 5'500),
            "rate limit is per stream");
    }
}

// ---- 5. offline_reconnect_and_reboot_persistence ----
void expect_in_order(const std::vector<Published>& sent, std::uint64_t first, std::uint64_t last, std::string_view where) {
    expect(sent.size() == last - first + 1, std::string{where} + ": count");
    for (std::size_t i = 0; i < sent.size(); ++i) {
        const auto n = first + i;
        expect(sent[i].sequence == n && sent[i].capture == n * 100 && sent[i].payload == payload_for(n * 100),
            std::string{where} + ": sequence/capture/payload");
    }
}

void offline_reconnect_and_reboot_persistence(const fs::path& parent) {
    Scratch scratch(parent);
    FakeTransport transport;
    transport.set_online(false);
    {
        TelemetryOutbox outbox(scratch.volume());
        OutboxRetryDispatcher dispatcher(outbox, transport);
        for (std::uint64_t n = 1; n <= 20; ++n) { expect(put(outbox, "off", n * 100) == OutboxResult::ok, "accumulate offline"); }
        for (int i = 0; i < 5; ++i) {
            expect(dispatcher.step("off", 1000 * i) == DispatchAction::offline_paused, "offline pauses");
        }
        expect(transport.sent.empty() && dispatcher.metrics("off").published == 0, "no publish while offline");
        expect(outbox.stream_stats("off").first.pending_records == 20, "everything retained");
    }
    // Clean close and reopen of both objects, then reconnect: delivery in order, nothing lost.
    {
        TelemetryOutbox outbox(scratch.volume());
        OutboxRetryDispatcher dispatcher(outbox, transport);
        transport.set_online(true);
        std::int64_t now = 0;
        std::size_t guard = 0;
        while (outbox.stream_stats("off").first.pending_records > 10 && guard++ < 100) {
            expect(deliver_one(dispatcher, transport, "off", now), "deliver after reconnect");
            now += 200;
        }
        expect_in_order(transport.sent, 1, 10, "after clean reboot");
        // Connection drops with one record in flight and unacknowledged.
        expect(dispatcher.step("off", now) == DispatchAction::published, "11th in flight");
        transport.set_online(false);
        expect(dispatcher.step("off", now + 1) == DispatchAction::offline_paused, "drop detected");
        expect(!dispatcher.metrics("off").has_in_flight, "in-flight claim dropped");
        expect(outbox.stream_stats("off").first.pending_records == 10, "the record is still queued");
    }
    // Reboot with 10 records still queued: resume at 11, not at 1 and not at 12.
    {
        TelemetryOutbox outbox(scratch.volume());
        OutboxRetryDispatcher dispatcher(outbox, transport);
        transport.sent.clear();
        transport.set_online(true);
        std::int64_t now = 0;
        for (std::uint64_t n = 11; n <= 20; ++n) { expect(deliver_one(dispatcher, transport, "off", now += 200), "resume"); }
        expect_in_order(transport.sent, 11, 20, "after second reboot");
        expect(dispatcher.step("off", now + 1) == DispatchAction::idle_empty, "drained");
        expect(outbox.stream_stats("off").first.acknowledged_sequence == 20, "all acknowledged");
    }

    // Unclean exit: a child commits records and leaves without closing anything, so the WAL stays on disk.
    const auto child = fork();
    expect(child >= 0, "fork");
    if (child == 0) {
        try {
            TelemetryOutbox outbox(scratch.volume());
            for (std::uint64_t n = 1; n <= 12; ++n) {
                if (put(outbox, "crash", n * 100) != OutboxResult::ok) { _exit(3); }
            }
            _exit(0);  // inside the scope: no destructor, no close, no checkpoint
        } catch (...) {
            _exit(5);
        }
    }
    int status{};
    expect(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "crash child");
    std::error_code wal_error;
    expect(fs::file_size(scratch.path / "mount/outbox/delivery.db-wal", wal_error) > 0 && !wal_error,
        "unclean exit left the WAL on disk");
    FakeTransport after_crash;
    TelemetryOutbox outbox(scratch.volume());
    OutboxRetryDispatcher dispatcher(outbox, after_crash);
    expect(outbox.stream_stats("crash").first.pending_records == 12, "committed records survived the crash");
    for (std::uint64_t n = 1; n <= 12; ++n) { expect(deliver_one(dispatcher, after_crash, "crash", 1000 * static_cast<std::int64_t>(n)), "deliver"); }
    expect_in_order(after_crash.sent, 1, 12, "after crash");
    // ACK before the crash is durable: deliver 3, ack 3, crash, resume at 4.
    const auto second = fork();
    expect(second >= 0, "fork 2");
    if (second == 0) {
        try {
            FakeTransport child_transport;
            TelemetryOutbox child_outbox(scratch.volume());
            OutboxRetryDispatcher child_dispatcher(child_outbox, child_transport);
            for (std::uint64_t n = 1; n <= 6; ++n) {
                if (put(child_outbox, "half", n * 100) != OutboxResult::ok) { _exit(3); }
            }
            for (std::int64_t i = 0; i < 3; ++i) {
                if (!deliver_one(child_dispatcher, child_transport, "half", i * 1000)) { _exit(4); }
            }
            if (child_dispatcher.step("half", 10'000) != DispatchAction::published) { _exit(6); }  // 4th: sent, no ACK
            _exit(0);
        } catch (...) {
            _exit(5);
        }
    }
    expect(waitpid(second, &status, 0) == second && WIFEXITED(status) && WEXITSTATUS(status) == 0, "half-acked child");
    FakeTransport resumed;
    OutboxRetryDispatcher resumed_dispatcher(outbox, resumed);
    for (std::int64_t i = 0; i < 3; ++i) { expect(deliver_one(resumed_dispatcher, resumed, "half", 20'000 + i * 1000), "resume half"); }
    expect(resumed.sent.size() == 3 && resumed.sent[0].sequence == 4 && resumed.sent[2].sequence == 6,
        "resumes at the first unacknowledged record");
    for (std::size_t i = 0; i < 3; ++i) {
        expect(resumed.sent[i].capture == (i + 4) * 100 && resumed.sent[i].payload == payload_for((i + 4) * 100), "identity");
    }
}

// ---- 6. control_command_isolation ----
void control_command_isolation(const fs::path& parent) {
    Scratch scratch(parent);
    const auto db = scratch.path / "mount/outbox/delivery.db";
    const auto command = payload_for(999);
    {
        TelemetryOutbox outbox(scratch.volume());
        expect(outbox.put_record("ctl", OutboxRecordKind::control_command, 1, command) == OutboxResult::control_forbidden,
            "control command refused");
        expect(!fs::exists(db), "refusal happens before SQLite is touched");
        expect(outbox.put_record("Bad Stream", OutboxRecordKind::control_command, 1, command) ==
            OutboxResult::control_forbidden, "invalid stream is still refused as control");
        expect(outbox.put_record("ctl", OutboxRecordKind::control_command, 0, {}) == OutboxResult::control_forbidden,
            "even malformed control records are refused");
        auto stats = outbox.stream_stats("ctl");
        expect(stats.second == OutboxResult::ok && stats.first.control_rejected == 2 && stats.first.pending_records == 0 &&
            stats.first.next_sequence == 1, "rejections counted, nothing stored");
        for (std::uint64_t n = 1; n <= 6; ++n) {
            expect(outbox.put_record("ctl", OutboxRecordKind::telemetry, n * 100, payload_for(n * 100)) == OutboxResult::ok,
                "telemetry accepted");
            if (n % 2 == 0) {
                expect(outbox.put_record("ctl", OutboxRecordKind::control_command, n * 100 + 1, command) ==
                    OutboxResult::control_forbidden, "interleaved control refused");
            }
        }
        stats = outbox.stream_stats("ctl");
        expect(stats.first.control_rejected == 5 && stats.first.pending_records == 6 && stats.first.last_capture == 600 &&
            stats.first.dropped_full == 0, "only telemetry stored");
        expect(outbox.put_record("ctl", OutboxRecordKind::telemetry, 100, payload_for(100)) == OutboxResult::ok,
            "telemetry duplicate through put_record is idempotent");
        expect(outbox.stream_stats("ctl").first.duplicate_replays == 1, "duplicate counted via put_record");
        expect(outbox.put_record("other", OutboxRecordKind::control_command, 1, command) == OutboxResult::control_forbidden,
            "other stream");
        expect(outbox.stream_stats("other").first.control_rejected == 1 && outbox.stream_stats("ctl").first.control_rejected == 5,
            "per-stream control counters");
    }
    // Reconnect and reboot replay only telemetry.
    FakeTransport transport;
    TelemetryOutbox outbox(scratch.volume());
    OutboxRetryDispatcher dispatcher(outbox, transport);
    std::int64_t now = 0;
    for (int i = 0; i < 6; ++i) { expect(deliver_one(dispatcher, transport, "ctl", now += 100), "replay"); }
    expect(dispatcher.step("ctl", now + 1) == DispatchAction::idle_empty, "nothing else to replay");
    expect(transport.sent.size() == 6, "six telemetry records and no command");
    for (std::size_t i = 0; i < transport.sent.size(); ++i) {
        expect(transport.sent[i].capture == (i + 1) * 100 && transport.sent[i].payload == payload_for((i + 1) * 100) &&
            transport.sent[i].payload != command, "replay carries telemetry only");
    }
    const auto after = outbox.stream_stats("ctl").first;
    expect(after.pending_records == 0 && after.control_rejected == 0, "counters are per process: reset by the reboot");
    expect(outbox.stream_stats("other").first.pending_records == 0, "no hidden record on the other stream");
}

// ---- 7. mount_change_and_concurrent_metrics_tsan ----
void mount_change_and_concurrent_metrics(const fs::path& parent) {
    {
        Scratch scratch(parent);
        const auto media_b = scratch.path / "media-b";
        fs::create_directories(media_b);
        FakeTransport transport;
        TelemetryOutbox outbox(scratch.volume());
        OutboxRetryDispatcher dispatcher(outbox, transport);
        for (std::uint64_t n = 1; n <= 3; ++n) { expect(put(outbox, "m", n) == OutboxResult::ok, "put on media A"); }
        expect(dispatcher.step("m", 0) == DispatchAction::published, "in flight from media A");
        const auto stale_id = transport.last_id();

        // Another card is mounted: new mount ID, empty directory.
        nb02_fake_volume::set_mount_id(2);
        nb02_fake_volume::redirect(media_b);
        expect(put(outbox, "m", 1) == OutboxResult::ok, "media B starts its own outbox");
        expect(outbox.stream_stats("m").first.pending_records == 1, "media B holds one record");
        expect(!dispatcher.on_puback("m", stale_id, 5), "ACK of a record from media A is not applied to media B");
        expect(dispatcher.metrics("m").ack_failures == 1 && dispatcher.metrics("m").acked == 0, "no false ACK");
        expect(outbox.stream_stats("m").first.pending_records == 1 && outbox.stream_stats("m").first.acknowledged_sequence == 0,
            "media B record 1 was not deleted by the stale ACK");
        expect(dispatcher.step("m", 6'000) == DispatchAction::published && transport.sent.back().capture == 1 &&
            transport.sent.back().payload == payload_for(1), "media B head is what gets sent");
        expect(dispatcher.on_puback("m", transport.last_id(), 6'001), "media B ACK");

        // Media removed: everything reports unavailable and nothing is created elsewhere.
        nb02_fake_volume::set_available(false);
        expect(put(outbox, "m", 2) == OutboxResult::unavailable, "put refused");
        expect(dispatcher.step("m", 20'000) == DispatchAction::storage_unavailable, "dispatcher reports unavailable");
        OutboxMessage ignored;
        expect(outbox.peek("m", ignored) == OutboxResult::unavailable, "peek refused");
        expect(outbox.stream_stats("m").second == OutboxResult::unavailable, "stats refused");
        expect(outbox.ack("m", 1) == OutboxResult::unavailable, "ack refused");

        // Media A comes back with its data intact: three pending, nothing acknowledged.
        nb02_fake_volume::set_available(true);
        nb02_fake_volume::set_mount_id(1);
        nb02_fake_volume::redirect(std::nullopt);
        const auto a = outbox.stream_stats("m");
        expect(a.second == OutboxResult::ok && a.first.pending_records == 3 && a.first.acknowledged_sequence == 0,
            "media A intact after the round trip");
        std::int64_t now = 100'000;
        for (std::uint64_t n = 1; n <= 3; ++n) { expect(deliver_one(dispatcher, transport, "m", now += 2'000), "deliver A"); }
        expect(outbox.stream_stats("m").first.pending_records == 0, "media A drained in order");
    }

    // Concurrency: one owner thread drives the pipeline while a monitor reads metrics continuously.
    Scratch scratch(parent);
    FakeTransport transport;
    TelemetryOutbox outbox(scratch.volume());
    OutboxRetryDispatcher dispatcher(outbox, transport, RetryPolicy{1, 8, 50, 1000, 1000});
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0}, inconsistent{0};
    std::thread monitor([&] {
        std::uint64_t last_acked = 0;
        while (!stop.load(std::memory_order_acquire)) {
            const auto m = dispatcher.metrics("live");
            if (m.acked < last_acked || m.acked > m.published) { inconsistent.fetch_add(1); }
            last_acked = m.acked;
            reads.fetch_add(1);
        }
    });
    constexpr std::uint64_t total = 400;
    std::uint64_t put_count = 0;
    std::int64_t now = 0;
    std::string failure;
    try {
        for (std::uint64_t i = 0; i < 20'000 && dispatcher.metrics("live").acked < total; ++i, now += 3) {
            if (put_count < total && i % 2 == 0) {
                expect(outbox.put_record("live", OutboxRecordKind::telemetry, put_count + 1, payload_for(put_count + 1)) ==
                    OutboxResult::ok, "concurrent put");
                ++put_count;
            }
            if (i % 7 == 0) {
                expect(outbox.put_record("live", OutboxRecordKind::control_command, 1, payload_for(1)) ==
                    OutboxResult::control_forbidden, "control refused under load");
            }
            const auto action = dispatcher.step("live", now);
            if (action == DispatchAction::published && i % 5 != 0) {
                expect(dispatcher.on_puback("live", transport.last_id(), now), "ACK under load");
            }
        }
    } catch (const std::exception& error) {
        failure = error.what();
    }
    stop.store(true, std::memory_order_release);
    monitor.join();
    expect(failure.empty(), failure);
    expect(inconsistent.load() == 0 && reads.load() > 0, "monitor saw consistent metrics");
    const auto m = dispatcher.metrics("live");
    expect(m.acked == total, "every record acknowledged exactly once");
    // Despite dropped ACKs (re-sent after timeouts) the order of first delivery never skipped a record.
    std::set<std::uint64_t> seen;
    std::uint64_t highest = 0;
    for (const auto& item : transport.sent) {
        expect(item.sequence <= highest + 1, "no sequence skipped on the wire");
        highest = std::max(highest, item.sequence);
        seen.insert(item.sequence);
    }
    expect(seen.size() == total, "all records reached the wire");
    expect(outbox.stream_stats("live").first.pending_records == 0 && outbox.stream_stats("live").first.control_rejected > 0,
        "queue drained, control commands counted");
    std::cout << "metrics_reads=" << reads.load() << " published=" << m.published << " ack_timeouts=" << m.ack_timeouts << '\n';
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc != 3) { throw std::runtime_error("usage: nb02_outbox_acceptance_test <case> <scratch parent>"); }
    const std::string_view name{argv[1]};
    const fs::path parent{argv[2]};
    if (name == "ack_ordering_and_mismatch") { ack_ordering_and_mismatch(parent); }
    else if (name == "duplicate_policy_and_capture_monotonic") { duplicate_policy_and_capture_monotonic(parent); }
    else if (name == "quota_full_drop_stats_and_recovery") { quota_full_drop_stats_and_recovery(parent); }
    else if (name == "retry_exponential_backoff_and_rate_limit") { retry_exponential_backoff_and_rate_limit(parent); }
    else if (name == "offline_reconnect_and_reboot_persistence") { offline_reconnect_and_reboot_persistence(parent); }
    else if (name == "control_command_isolation") { control_command_isolation(parent); }
    else if (name == "mount_change_and_concurrent_metrics_tsan") { mount_change_and_concurrent_metrics(parent); }
    else { throw std::runtime_error("unknown test case"); }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
