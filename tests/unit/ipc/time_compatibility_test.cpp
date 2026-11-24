#include "fixture.hpp"

namespace sbk::edge::ipc::test {
TEST(IpcTime, ProducerAndConsumerAgeGuardsAreAppliedOnce) {
    const auto snapshot_age = seal_age(500'000'000, 480'000'000);
    const auto progress_age = seal_age(500'000'000, 50'000'000);
    ASSERT_TRUE(snapshot_age.successful()); ASSERT_TRUE(progress_age.successful());
    EXPECT_EQ(*snapshot_age.value, 27'000'000); EXPECT_EQ(*progress_age.value, 457'000'000);
    EXPECT_EQ(effective_age(*snapshot_age.value, 500'000'000, 700'000'000).value, 234'000'000);
    EXPECT_EQ(effective_age(*progress_age.value, 500'000'000, 700'000'000).value, 664'000'000);
    EXPECT_EQ(effective_age(*progress_age.value, 500'000'000, 800'000'000).value, 764'000'000);
}
TEST(IpcTime, InvalidFutureNegativeAndOverflowNeverBecomeFreshZero) {
    EXPECT_FALSE(seal_age(1, 2).successful()); EXPECT_FALSE(seal_age(1, -1).successful());
    EXPECT_FALSE(seal_age(std::numeric_limits<std::int64_t>::max(), 0).successful());
    EXPECT_FALSE(effective_age(limits::age_guard_ns, 2, 1).successful());
    EXPECT_FALSE(effective_age(0, 0, 0).successful());
    EXPECT_FALSE(effective_age(std::numeric_limits<std::int64_t>::max(), 0, 1).successful());
}
TEST(IpcTime, DeadlineEqualityAndMaximumTtlHaveDefinedBoundaries) {
    EXPECT_FALSE(check_deadline(0, limits::max_ttl_ns, 0));
    EXPECT_EQ(check_deadline(0, limits::max_ttl_ns + 1, 0), CodecError::invalid_message);
    EXPECT_EQ(check_deadline(0, 100, 100), CodecError::deadline_expired);
    EXPECT_EQ(check_deadline(0, 0, 0), CodecError::invalid_message);
    EXPECT_EQ(check_deadline(10, 20, 9), CodecError::invalid_message);
}
TEST(IpcTime, OffsetEqualityDoesNotLatchButOneNanosecondBeyondDoes) {
    ClockGuard positive;
    ASSERT_FALSE(positive.observe({10'000'000, 20'000'000, 11'000'000}));
    EXPECT_FALSE(positive.observe({20'000'000, 36'000'000, 21'000'000}));
    EXPECT_EQ(positive.observe({20'000'000, 36'000'001, 21'000'000}), CodecError::clock_discontinuity);
    EXPECT_TRUE(positive.discontinuity_latched());
    EXPECT_EQ(positive.observe({10'000'000, 20'000'000, 11'000'000}), CodecError::clock_discontinuity);
    ClockGuard negative;
    ASSERT_FALSE(negative.observe({10'000'000, 20'000'000, 11'000'000}));
    EXPECT_FALSE(negative.observe({20'000'000, 24'000'000, 21'000'000}));
    EXPECT_EQ(negative.observe({20'000'000, 23'999'999, 21'000'000}), CodecError::clock_discontinuity);
}
TEST(IpcTime, BaselineDoesNotCreepAndBadBracketCannotInitializeIt) {
    ClockGuard guard;
    EXPECT_EQ(guard.observe({0, 0, limits::bracket_ns + 1}), CodecError::clock_unavailable);
    EXPECT_FALSE(guard.observe({0, 0, 0}));
    EXPECT_FALSE(guard.observe({10'000'000, 14'000'000, 10'000'000}));
    EXPECT_EQ(guard.observe({20'000'000, 26'000'000, 20'000'000}), CodecError::clock_discontinuity);
    ClockGuard invalid;
    EXPECT_EQ(invalid.observe({-1, 0, 0}), CodecError::clock_unavailable);
    EXPECT_EQ(invalid.observe({2, 2, 1}), CodecError::clock_unavailable);
    ClockGuard overflow;
    EXPECT_FALSE(overflow.observe({0, std::numeric_limits<std::int64_t>::max(), 0}));
    EXPECT_EQ(overflow.observe({0, std::numeric_limits<std::int64_t>::max(), 0}), CodecError::clock_unavailable);
}
TEST(IpcTime, FreshSnapshotDoesNotHideStaleOrAbsentWorkerProgress) {
    auto snap = snapshot(); auto& port = snap.resources.front();
    EXPECT_TRUE(resource_usable(snap, port, 0, 0));
    port.last_progress_age_ns = 457'000'000;
    EXPECT_FALSE(resource_usable(snap, port, 0, 200'000'000));
    port.last_progress_age_ns.reset(); EXPECT_FALSE(resource_usable(snap, port, 0, 0));
    port.last_progress_age_ns = limits::age_guard_ns; snap.lifecycle = domain::RuntimeLifecycle::stopped;
    EXPECT_FALSE(resource_usable(snap, port, 0, 0));
}
TEST(IpcReceive, ValidRequestRequiresSameBootClockAndCurrentServer) {
    auto message = request(); auto context = receiver(message); context.server_instance = uuid(3);
    EXPECT_TRUE(assess_received(message, Channel::rpc_request, context).successful());
    context.host_boot = uuid(99); EXPECT_EQ(assess_received(message, Channel::rpc_request, context).error, CodecError::clock_mismatch);
    context.host_boot = message.header.host_boot; context.clock.namespace_inode = 99;
    EXPECT_EQ(assess_received(message, Channel::rpc_request, context).error, CodecError::clock_mismatch);
    context.clock = message.header.clock; context.server_instance = uuid(99);
    EXPECT_EQ(assess_received(message, Channel::rpc_request, context).error, CodecError::server_changed);
}
TEST(IpcReceive, LegacyModeRequiresExplicitLocalAdmission) {
    auto message = request(); message.header.clock = {ClockMode::host_boot_only, std::nullopt, std::nullopt};
    auto context = receiver(message); context.server_instance = uuid(3);
    EXPECT_EQ(assess_received(message, Channel::rpc_request, context).error, CodecError::clock_mismatch);
    context.allow_host_boot_only = true; EXPECT_TRUE(assess_received(message, Channel::rpc_request, context).successful());
    message.header.clock.namespace_inode = 1; EXPECT_FALSE(encode(message, Channel::rpc_request).successful());
}
TEST(IpcReceive, ReplyCorrelationDeadlineAndExpectedViewAreChecked) {
    auto message = snapshot_reply(); auto context = receiver(message, Query::snapshot);
    EXPECT_TRUE(assess_received(message, Channel::rpc_reply, context).successful());
    context.pending->request_id = uuid(99);
    EXPECT_EQ(assess_received(message, Channel::rpc_reply, context).error, CodecError::correlation_mismatch);
    context = receiver(message, Query::snapshot); context.now_ns = *message.header.deadline_ns;
    EXPECT_EQ(assess_received(message, Channel::rpc_reply, context).error, CodecError::deadline_expired);
    context = receiver(message, Query::service_status);
    EXPECT_EQ(assess_received(message, Channel::rpc_reply, context).error, CodecError::correlation_mismatch);
    context = receiver(message, Query::snapshot); context.expected_view = std::get<Snapshot>(message.payload).view;
    ++context.expected_view->generation;
    EXPECT_EQ(assess_received(message, Channel::rpc_reply, context).error, CodecError::view_changed);
}
TEST(IpcReceive, CachedReplyCaptureTimeDoesNotRedefineOriginalRequestTtl) {
    auto message = snapshot_reply(); message.header.sampled_ns = 0; message.header.deadline_ns = limits::max_ttl_ns + 200'000'000;
    auto context = receiver(message, Query::snapshot); context.now_ns = 300'000'000;
    // The original request started at 200 ms. Cache capture preceded it; its
    // timestamp must not impose a second, shorter five-second deadline.
    const auto accepted = assess_received(message, Channel::rpc_reply, context);
    ASSERT_TRUE(accepted.successful()); EXPECT_EQ(accepted.value->snapshot_effective_age_ns, 314'000'000);
}
TEST(IpcReceive, SuccessfulReplyAndEventNeedAnEstablishedServerBinding) {
    auto message = service_reply(); auto context = receiver(message); context.server_instance.reset();
    EXPECT_EQ(assess_received(message, Channel::rpc_reply, context).error, CodecError::server_changed);
    message = status_event(); context = receiver(message); context.server_instance.reset();
    EXPECT_EQ(assess_received(message, Channel::status_feed, context).error, CodecError::server_changed);
}
TEST(IpcReceive, DiagnosticErrorIsNeverSuccessfulCurrentData) {
    auto message = service_reply(); message.payload = ErrorPayload{ErrorCode::clock_domain_mismatch, 0};
    auto context = receiver(message); context.host_boot = uuid(99); context.clock.namespace_inode = 99;
    auto accepted = assess_received(message, Channel::rpc_reply, context); ASSERT_TRUE(accepted.successful());
    EXPECT_TRUE(accepted.value->diagnostic_error); EXPECT_FALSE(accepted.value->snapshot_effective_age_ns);
    context.pending->client_instance = uuid(99);
    EXPECT_EQ(assess_received(message, Channel::rpc_reply, context).error, CodecError::correlation_mismatch);
}
TEST(IpcTime, ForeignRecordCannotBorrowFreshnessFromAnotherSnapshot) {
    auto snap = snapshot(); auto foreign = snap.resources.front(); foreign.key.id = "other_bus";
    EXPECT_FALSE(resource_usable(snap, foreign, 0, 0));
    foreign = snap.resources.front(); foreign.last_progress_age_ns = 0;
    EXPECT_FALSE(resource_usable(snap, foreign, 0, 0));
}
TEST(IpcCompatibility, BaselineFeatureIdsRemainStable) {
    const std::array<std::string_view, 3> expected{"snapshot.full", "service_status.read", "status.subscribe"};
    const auto catalog = baseline_features(); ASSERT_EQ(catalog.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) { EXPECT_EQ(catalog[i].id, expected[i]); EXPECT_EQ(catalog[i].minimum_minor, 0U); }
}
TEST(IpcCompatibility, AdditiveMinorSupportsOldClientAndOldServer) {
    const std::array catalog{Feature{"snapshot.full", 0}, Feature{"runtime.extra.optional", 1}};
    HelloRequest old{0, 0, {"snapshot.full"}, {"snapshot.full"}};
    HelloRequest fresh{0, 1, {"snapshot.full", "runtime.extra.optional"}, {"snapshot.full"}};
    NegotiationPolicy server{fresh, catalog, "test-1"};
    auto forward = negotiate(old, server); ASSERT_TRUE(forward.successful()); EXPECT_EQ(forward.value->selected_minor, 0U);
    EXPECT_EQ(forward.value->selected_features, old.supported_features);
    server.offer = old; auto backward = negotiate(fresh, server); ASSERT_TRUE(backward.successful());
    EXPECT_EQ(backward.value->selected_minor, 0U); EXPECT_EQ(backward.value->selected_features, old.supported_features);
    server.offer = fresh; auto both = negotiate(fresh, server); ASSERT_TRUE(both.successful());
    EXPECT_EQ(both.value->selected_minor, 1U); EXPECT_EQ(both.value->feed_minor, 0U);
}
TEST(IpcCompatibility, UnknownOptionalIsSkippedButRequiredFailsBothDirections) {
    HelloRequest client{0, 0, {"snapshot.full", "future.unknown"}, {"snapshot.full"}};
    NegotiationPolicy server{{0, 0, {"snapshot.full"}, {}, {}}, baseline_features(), "test"};
    auto optional = negotiate(client, server); ASSERT_TRUE(optional.successful()); EXPECT_EQ(optional.value->selected_features.size(), 1U);
    client.required_features.push_back("future.unknown");
    EXPECT_EQ(negotiate(client, server).error, CodecError::unsupported_feature);
    client = {0, 0, {}, {}}; server.offer.required_features = {"snapshot.full"};
    EXPECT_EQ(negotiate(client, server).error, CodecError::unsupported_feature);
}
TEST(IpcCompatibility, RangesDuplicatesCapsAndUnselectedRequirementsFail) {
    HelloRequest offer{0, 0, {"snapshot.full"}, {"snapshot.full"}};
    NegotiationPolicy server{offer, baseline_features(), "test"};
    auto invalid = offer; invalid.min_minor = 1;
    EXPECT_EQ(negotiate(invalid, server).error, CodecError::invalid_message);
    invalid.max_minor = 1; EXPECT_EQ(negotiate(invalid, server).error, CodecError::unsupported_version);
    invalid = offer; invalid.supported_features.push_back(invalid.supported_features.front()); EXPECT_TRUE(validate_offer(invalid));
    invalid = offer; invalid.required_features.push_back("not.supported"); EXPECT_TRUE(validate_offer(invalid));
    invalid = offer; invalid.supported_features[0] = std::string(65, 'a'); EXPECT_TRUE(validate_offer(invalid));
    invalid = {0, 0, {}, {}};
    for (std::size_t i = 0; i <= limits::features; ++i) { invalid.supported_features.push_back("feature." + std::to_string(i)); }
    EXPECT_TRUE(validate_offer(invalid));
    auto selected = negotiate(offer, server); ASSERT_TRUE(selected.successful()); selected.value->selected_features.clear();
    EXPECT_EQ(validate_selection(offer, *selected.value, baseline_features()), CodecError::unsupported_feature);
}
TEST(IpcCompatibility, NewRpcMinorDoesNotLeakIntoBaseStatusFeed) {
    auto rpc = service_reply(); rpc.header.minor = 1;
    auto context = receiver(rpc); EXPECT_TRUE(assess_received(rpc, Channel::rpc_reply, context).successful());
    context.rpc_minor = 0; EXPECT_EQ(assess_received(rpc, Channel::rpc_reply, context).error, CodecError::unsupported_version);
    auto event = status_event(); context = receiver(event); context.rpc_minor = 1;
    EXPECT_TRUE(assess_received(event, Channel::status_feed, context).successful());
    event.header.minor = 1; EXPECT_EQ(encode(event, Channel::status_feed).error, CodecError::unsupported_version);
    HelloReply reply; reply.build_id = "test"; reply.feed_minor = 1; EXPECT_TRUE(validate_hello_reply(reply));
}
TEST(IpcCompatibility, FrameLimitsAreTheMinimumOfBothPeersAndCannotBeEnlarged) {
    HelloRequest client, local; client.frame_limits.reply_bytes = 1024; local.frame_limits.request_bytes = 2048;
    NegotiationPolicy server{local, baseline_features(), "test"};
    auto selected = negotiate(client, server); ASSERT_TRUE(selected.successful());
    EXPECT_EQ(selected.value->frame_limits.reply_bytes, 1024U); EXPECT_EQ(selected.value->frame_limits.request_bytes, 2048U);
    selected.value->frame_limits.reply_bytes = 2048;
    EXPECT_EQ(validate_selection(client, *selected.value, baseline_features()), CodecError::resource_limit);
}
}  // namespace sbk::edge::ipc::test
