#include "ipc/fixture.hpp"
#include "status_state.hpp"
#include <limits>

namespace sbk::edge::ipc::test {
namespace {
constexpr std::int64_t start = 1'000'000'000;
Message base(std::uint64_t sequence = 1, std::int64_t time = start) {
    auto value = snapshot_reply(); value.header.sequence = sequence; value.header.sampled_ns = time; value.header.deadline_ns = time + 500'000'000; return value;
}
Message event(std::uint64_t sequence, std::int64_t time = start) {
    auto value = base(sequence, time); value.header.kind = MessageKind::status_event;
    value.header.request_id.reset(); value.header.client_instance.reset(); value.header.deadline_ns.reset(); return value;
}
Message hello(std::int64_t time = start) {
    auto h = reply_header(); h.sampled_ns = time; h.deadline_ns = time + 500'000'000;
    HelloReply body; body.selected_features = {"snapshot.full", "service_status.read", "status.subscribe"}; body.build_id = "fixture";
    return {h, body};
}
transport::StatusState state() { auto h = request_header(); return {h.host_boot, h.clock}; }
void bootstrap(transport::StatusState& state) {
    ASSERT_TRUE(state.hello(hello(), start)); ASSERT_TRUE(state.snapshot(base(), start));
}
}
TEST(IpcStatusState, BuffersOnlyLatestBeforeBootstrap) {
    auto s = state(); EXPECT_FALSE(s.event(event(1), start)); EXPECT_FALSE(s.event(event(2, start + 100), start + 100));
    EXPECT_EQ(s.buffered_events(), 1); EXPECT_FALSE(s.read(start).sample);
    ASSERT_TRUE(s.hello(hello(), start + 100)); ASSERT_TRUE(s.snapshot(base(2, start + 100), start + 100));
    EXPECT_EQ(s.buffered_events(), 0); EXPECT_EQ(s.read(start + 100).state, ConsumerState::synced);
}
TEST(IpcStatusState, RequiresHelloAndFullSnapshot) {
    auto s = state(); EXPECT_FALSE(s.snapshot(base(), start)); ASSERT_TRUE(s.hello(hello(), start));
    EXPECT_FALSE(s.read(start).sample); ASSERT_TRUE(s.snapshot(base(), start));
    auto view = s.read(start); ASSERT_NE(view.sample, nullptr); const auto key = std::get<Snapshot>(view.sample->payload).resources.front().key;
    EXPECT_TRUE(view.usable(key)); EXPECT_FALSE(s.read(start + 700'000'000).usable(key));
    EXPECT_FALSE(s.read(start + 1'000'000'000).sample);
}
TEST(IpcStatusState, ContiguousEventAdvancesAndLateRpcCannotRollBack) {
    auto s = state(); bootstrap(s); ASSERT_TRUE(s.event(event(2, start + 200'000'000), start + 200'000'000));
    ASSERT_TRUE(s.snapshot(base(), start + 300'000'000)); EXPECT_EQ(s.read(start + 300'000'000).sample->header.sequence, 2);
}
TEST(IpcStatusState, OlderStaleRpcCannotInvalidateFreshEvent) {
    auto s = state(); bootstrap(s);
    ASSERT_TRUE(s.event(event(2, start + 200'000'000), start + 210'000'000));
    auto delayed = base(); delayed.header.deadline_ns = start + 600'000'000;
    auto& data = std::get<Snapshot>(delayed.payload); data.snapshot_age_ns = 800'000'000;
    for (auto& r : data.resources) {
        r.observation_age_ns = 800'000'000;
        if (r.last_progress_age_ns) { r.last_progress_age_ns = 800'000'000; }
    }
    ASSERT_FALSE(validate_message(delayed, Channel::rpc_reply));
    ASSERT_TRUE(s.snapshot(std::move(delayed), start + 300'000'000));
    const auto current = s.read(start + 300'000'000); ASSERT_NE(current.sample, nullptr);
    EXPECT_EQ(current.state, ConsumerState::synced); EXPECT_EQ(current.sample->header.sequence, 2);
}
TEST(IpcStatusState, OlderViewRpcCannotInvalidateNewerCursor) {
    auto s = state(); ASSERT_TRUE(s.hello(hello(), start));
    auto newer = base(); ++std::get<Snapshot>(newer.payload).view.generation;
    ASSERT_TRUE(s.snapshot(newer, start)); newer = event(2, start + 200'000'000);
    ++std::get<Snapshot>(newer.payload).view.generation;
    ASSERT_TRUE(s.event(std::move(newer), start + 210'000'000));
    ASSERT_TRUE(s.snapshot(base(), start + 300'000'000));
    EXPECT_FALSE(s.hello_required()); ASSERT_NE(s.read(start + 300'000'000).sample, nullptr);
    EXPECT_EQ(s.read(start + 300'000'000).sample->header.sequence, 2);
}
TEST(IpcStatusState, NewerStaleRpcCannotReplaceCurrent) {
    auto s = state(); bootstrap(s); auto stale = base(2);
    EXPECT_FALSE(s.snapshot(std::move(stale), start + 1'100'000'000));
    EXPECT_FALSE(s.read(start + 1'100'000'000).sample);
}
TEST(IpcStatusState, GapNeedsSnapshotAndRetainsOnlyOneCandidate) {
    auto s = state(); bootstrap(s); EXPECT_FALSE(s.event(event(3, start + 200'000'000), start + 200'000'000));
    EXPECT_EQ(s.read(start + 200'000'000).state, ConsumerState::desynced); EXPECT_FALSE(s.read(start + 200'000'000).sample);
    EXPECT_FALSE(s.event(event(4, start + 400'000'000), start + 400'000'000)); EXPECT_EQ(s.buffered_events(), 1);
    ASSERT_TRUE(s.snapshot(base(4, start + 400'000'000), start + 500'000'000)); EXPECT_EQ(s.read(start + 500'000'000).state, ConsumerState::synced);
}
TEST(IpcStatusState, SameCursorMustKeepKnownPayloadAndCaptureTime) {
    auto s = state(); bootstrap(s); auto changed = event(1); ++std::get<Snapshot>(changed.payload).status_revision;
    EXPECT_FALSE(s.event(changed, start)); EXPECT_TRUE(s.hello_required()); EXPECT_FALSE(s.read(start).sample);
    auto t = state(); bootstrap(t); auto retimed = event(1, start + 1); EXPECT_FALSE(t.event(retimed, start + 1)); EXPECT_TRUE(t.hello_required());
}
TEST(IpcStatusState, RpcSuccessDoesNotHidePublisherSilence) {
    auto s = state(); bootstrap(s); ASSERT_TRUE(s.snapshot(base(2, start + 900'000'000), start + 900'000'000));
    s.tick(start + 1'500'000'001); ASSERT_TRUE(s.snapshot(base(3, start + 1'600'000'000), start + 1'600'000'000));
    EXPECT_EQ(s.read(start + 1'600'000'000).state, ConsumerState::desynced); EXPECT_FALSE(s.read(start + 1'600'000'000).sample);
    EXPECT_TRUE(s.event(event(4, start + 1'800'000'000), start + 1'800'000'000)); EXPECT_EQ(s.read(start + 1'800'000'000).state, ConsumerState::synced);
}
TEST(IpcStatusState, DuplicateDoesNotRefreshLiveness) {
    auto s = state(); bootstrap(s); EXPECT_FALSE(s.event(event(1), start + 100'000'000));
    ASSERT_TRUE(s.snapshot(base(2, start + 900'000'000), start + 900'000'000));
    EXPECT_FALSE(s.event(event(2, start + 900'000'000), start + 1'400'000'000));
    EXPECT_EQ(s.read(start + 1'500'000'001).state, ConsumerState::desynced);
}
TEST(IpcStatusState, BufferedEventKeepsOriginalReceiveTime) {
    auto s = state(); EXPECT_FALSE(s.event(event(2, start + 200'000'000), start + 200'000'000));
    ASSERT_TRUE(s.hello(hello(), start + 600'000'000)); ASSERT_TRUE(s.snapshot(base(), start + 600'000'000));
    ASSERT_TRUE(s.snapshot(base(3, start + 1'000'000'000), start + 1'000'000'000));
    EXPECT_EQ(s.read(start + 1'710'000'000).state, ConsumerState::desynced);
}
TEST(IpcStatusState, ReconciledImmutableViewSurvivesFurtherProgressAndStateDestruction) {
    ConsumerView retained;
    {
        auto s = state(); EXPECT_FALSE(s.event(event(2, start + 200'000'000), start + 210'000'000));
        ASSERT_TRUE(s.hello(hello(), start + 220'000'000)); ASSERT_TRUE(s.snapshot(base(), start + 230'000'000));
        retained = s.read(start + 240'000'000); ASSERT_NE(retained.sample, nullptr); EXPECT_EQ(retained.sample->header.sequence, 2);
        ASSERT_TRUE(s.event(event(3, start + 300'000'000), start + 310'000'000));
        EXPECT_EQ(s.read(start + 320'000'000).sample->header.sequence, 3); EXPECT_EQ(retained.sample->header.sequence, 2);
    }
    ASSERT_NE(retained.sample, nullptr); EXPECT_EQ(retained.sample->header.sequence, 2);
    EXPECT_TRUE(retained.usable(std::get<Snapshot>(retained.sample->payload).resources.front().key));
}
TEST(IpcStatusState, ServerChangeRequiresHelloAndDoesNotCompareOldSequence) {
    auto s = state(); ASSERT_TRUE(s.hello(hello(), start)); ASSERT_TRUE(s.snapshot(base(100), start));
    auto next = event(1, start + 100); next.header.server_instance = uuid(9);
    EXPECT_FALSE(s.event(next, start + 100)); EXPECT_TRUE(s.hello_required()); EXPECT_FALSE(s.read(start + 100).sample);
    auto welcome = hello(start + 100); welcome.header.server_instance = uuid(9); ASSERT_TRUE(s.hello(welcome, start + 100));
    auto snapshot = base(1, start + 100); snapshot.header.server_instance = uuid(9); ASSERT_TRUE(s.snapshot(snapshot, start + 100));
    EXPECT_EQ(s.read(start + 100).sample->header.sequence, 1);
}
TEST(IpcStatusState, EpochGenerationAndProfileChangeInvalidateImmediately) {
    for (unsigned field = 0; field < 3; ++field) {
        auto s = state(); bootstrap(s); auto next = event(2, start + 100); auto& view = std::get<Snapshot>(next.payload).view;
        if (field == 0) { view.epoch = uuid(8); } else if (field == 1) { ++view.generation; } else { view.profile_hash[0] ^= 1; }
        EXPECT_FALSE(s.event(next, start + 100)); EXPECT_TRUE(s.hello_required()); EXPECT_FALSE(s.read(start + 100).sample);
    }
}
TEST(IpcStatusState, NoViewNeedsFreshRpcBeforeUsingReturnedView) {
    auto s = state(); bootstrap(s); auto absent = event(2, start + 200'000'000); absent.payload = ViewUnavailable{};
    ASSERT_TRUE(s.event(absent, start + 200'000'000)); EXPECT_EQ(s.read(start + 200'000'000).state, ConsumerState::no_view);
    EXPECT_FALSE(s.event(event(3, start + 400'000'000), start + 400'000'000)); EXPECT_FALSE(s.read(start + 400'000'000).sample);
    ASSERT_TRUE(s.snapshot(base(3, start + 400'000'000), start + 400'000'000)); EXPECT_NE(s.read(start + 400'000'000).sample, nullptr);
}
TEST(IpcStatusState, ClockMismatchAndFutureSampleCannotBecomeCurrent) {
    auto s = state(); bootstrap(s); auto next = event(2); ++*next.header.clock.namespace_inode;
    EXPECT_FALSE(s.event(next, start)); EXPECT_FALSE(s.read(start).sample);
    auto t = state(); bootstrap(t); EXPECT_FALSE(t.event(event(2, start + 1), start)); EXPECT_FALSE(t.read(start).sample);
}
TEST(IpcStatusState, RpcMinorDoesNotChangeBaseFeedVersion) {
    auto s = state(); auto welcome = hello(); std::get<HelloReply>(welcome.payload).selected_minor = 1;
    ASSERT_TRUE(s.hello(welcome, start)); auto snapshot = base(); snapshot.header.minor = 1; ASSERT_TRUE(s.snapshot(snapshot, start));
    EXPECT_TRUE(s.event(event(2, start + 100), start + 100));
}
TEST(IpcStatusState, BackoffIsBoundedAndDoesNotRetryFasterThanOncePerSecond) {
    auto s = state(); std::int64_t now = start;
    for (const auto delay : {1'100'000'000LL, 2'100'000'000LL, 4'100'000'000LL, 5'000'000'000LL, 5'000'000'000LL}) {
        EXPECT_TRUE(s.due(now)); s.attempt_started(now); s.attempt_completed(false, now, 100);
        EXPECT_FALSE(s.due(now + delay - 1)); now += delay; EXPECT_TRUE(s.due(now));
    }
    s.attempt_completed(true, now, 100); EXPECT_FALSE(s.due(now + 999'999'999)); EXPECT_TRUE(s.due(now + 1'000'000'000));
    s.attempt_completed(false, std::numeric_limits<std::int64_t>::max() - 1, 100); EXPECT_TRUE(s.due(std::numeric_limits<std::int64_t>::max()));
}
TEST(IpcStatusState, DisconnectClearsCandidateAndUsability) {
    auto s = state(); bootstrap(s); EXPECT_FALSE(s.event(event(3, start + 100), start + 100));
    s.invalidate(true, ConsumerState::disconnected); EXPECT_EQ(s.buffered_events(), 0); EXPECT_FALSE(s.read(start + 100).sample);
}
TEST(IpcStatusState, TerminalViewIsReadableButNeverResourceUsable) {
    auto s = state(); ASSERT_TRUE(s.hello(hello(), start)); auto terminal = base(); auto& data = std::get<Snapshot>(terminal.payload);
    data.lifecycle = domain::RuntimeLifecycle::stopped;
    for (auto& resource : data.resources) { if (resource.health != domain::ResourceHealth::not_applicable) { resource.health = domain::ResourceHealth::stopped; } }
    ASSERT_TRUE(s.snapshot(terminal, start)); const auto view = s.read(start); ASSERT_NE(view.sample, nullptr);
    EXPECT_FALSE(view.usable(data.resources.front().key));
}
TEST(IpcStatusState, OlderGetterSampleDoesNotInvalidateNewerOwnerAdmission) {
    auto s = state(); bootstrap(s); ASSERT_TRUE(s.event(event(2, start + 100), start + 200));
    EXPECT_FALSE(s.read(start + 150).sample); EXPECT_NE(s.read(start + 201).sample, nullptr);
    EXPECT_TRUE(s.event(event(3, start + 300), start + 300)); EXPECT_FALSE(s.hello_required());
}
TEST(IpcStatusState, FixedFeedRequiresItsFullFrameBudget) {
    auto s = state(); auto welcome = hello(); --std::get<HelloReply>(welcome.payload).frame_limits.status_bytes;
    EXPECT_FALSE(s.hello(welcome, start)); EXPECT_FALSE(s.read(start).sample);
}
}  // namespace sbk::edge::ipc::test
