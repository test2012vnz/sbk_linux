#include "fixture.hpp"
#include <sbk_edge/ipc/resource_profile.hpp>
#include <sbk_edge/runtime/runtime_core.hpp>
#include <nlohmann/json.hpp>

namespace sbk::edge::ipc::test {
TEST(IpcProjection, PinnedSnapshotRetainsIdentityWithoutRawHardwareMetadata) {
    auto message = snapshot_reply(); const auto& snap = std::get<Snapshot>(message.payload);
    EXPECT_EQ(snap.resources.size(), 7U); EXPECT_EQ(snap.view.epoch, uuid(1)); EXPECT_EQ(snap.view.generation, 1U);
    EXPECT_EQ(snap.snapshot_age_ns, limits::age_guard_ns); EXPECT_EQ(snap.status_revision, 1U);
    auto encoded = encode(message, Channel::rpc_reply); ASSERT_TRUE(encoded.successful());
    for (auto forbidden : {"/dev/", "labeth", "mock:", "mock_rs485", "backend_context", "selector"}) {
        EXPECT_EQ(encoded.value->find(forbidden), std::string::npos) << forbidden;
    }
    EXPECT_TRUE(snap.provenance.simulated); EXPECT_FALSE(snap.provenance.resources_verified); EXPECT_FALSE(snap.provenance.ready_for_control);
}
TEST(IpcProjection, SortedAndReorderedResourcesHaveSameLogicalWireIdentity) {
    auto message = snapshot_reply(); auto original = encode(message, Channel::rpc_reply); ASSERT_TRUE(original.successful());
    auto& resources = std::get<Snapshot>(message.payload).resources; std::reverse(resources.begin(), resources.end());
    auto reordered = encode(message, Channel::rpc_reply); ASSERT_TRUE(reordered.successful()); EXPECT_EQ(original.value, reordered.value);
    auto decoded = decode(*reordered.value, Channel::rpc_reply); ASSERT_TRUE(decoded.successful());
    const auto& records = std::get<Snapshot>(decoded.value->payload).resources;
    EXPECT_TRUE(std::is_sorted(records.begin(), records.end(), [](const auto& a, const auto& b) { return a.key < b.key; }));
}
TEST(IpcProjection, Full64By64ProfileRoundTripsAll133Resources) {
    auto json = nlohmann::json::parse(sbk::edge::test::fixture_bytes());
    const auto rs = json["rs485_ports"][0], eth = json["ethernet_ports"][0];
    json["rs485_ports"] = nlohmann::json::array(); json["ethernet_ports"] = nlohmann::json::array();
    for (int i = 1; i <= 64; ++i) {
        auto port = rs; port["id"] = std::string(60, 'r') + std::to_string(1000 + i); port["device"] = "/dev/sbk-edge/lab-rs485-" + std::to_string(i);
        json["rs485_ports"].push_back(std::move(port));
        port = eth; port["id"] = std::string(60, 'e') + std::to_string(1000 + i); port["match"]["name"] = "labeth" + std::to_string(i);
        json["ethernet_ports"].push_back(std::move(port));
    }
    config::HardwareConfigLoader loader; auto loaded = loader.load_profile_text(json.dump()); ASSERT_TRUE(loaded.valid());
    auto catalog = platform::mock::MockResourceCatalog::from_inventory(loaded.profile->inventory()); ASSERT_TRUE(catalog.valid());
    sbk::edge::test::TestClock clock;
    auto report = platform::mock::MockResourceResolver(catalog.catalog).resolve(loaded.profile->inventory(), {clock, clock.now() + std::chrono::seconds(1)});
    auto registry = domain::build_registry(loaded.profile, report, {domain::RuntimeEpoch{uuid(1)}, 1}); ASSERT_TRUE(registry.successful());
    platform::HardwareRegistryStore store;
    ASSERT_FALSE(store.publish_initial(registry.registry, sbk::edge::test::progressed_status(*registry.registry, clock.now()), clock.now()));
    auto projected = project_snapshot(*store.acquire(), {0, 0, clock.now(), 600'000'000}); ASSERT_TRUE(projected.successful());
    EXPECT_EQ(projected.value->resources.size(), 133U);
    FrameLimits frame_limits;
    frame_limits.reply_bytes = low_memory::regular_reply_bytes;
    auto message = snapshot_reply();
    message.payload = std::move(*projected.value);
    auto bytes = encode(message, Channel::rpc_reply, frame_limits);
    ASSERT_TRUE(bytes.successful());
    auto decoded = decode(*bytes.value, Channel::rpc_reply, frame_limits);
    ASSERT_TRUE(decoded.successful());
    EXPECT_EQ(*decoded.value, message);
    RecordProperty("snapshot_wire_bytes", static_cast<int>(bytes.value->size()));
}
TEST(IpcProjection, DuplicateGlobalIdsMissingSingletonAndUnsafeProvenanceFail) {
    auto message = snapshot_reply(); auto& snap = std::get<Snapshot>(message.payload);
    snap.resources[1].key.id = snap.resources[0].key.id; EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
    message = snapshot_reply(); std::get<Snapshot>(message.payload).resources.pop_back(); EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
    message = snapshot_reply(); std::get<Snapshot>(message.payload).provenance.ready_for_control = true;
    EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
    message = snapshot_reply(); std::get<Snapshot>(message.payload).resources[0].last_progress_age_ns.reset();
    EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
    message = snapshot_reply(); std::get<Snapshot>(message.payload).resources[0].resolution_reason = domain::ResourceErrorCode::resource_not_found;
    EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
}
TEST(IpcProjection, OptionalUnresolvedResourceRetainsReasonAndAbsentProgress) {
    auto message = snapshot_reply(); auto& snap = std::get<Snapshot>(message.payload); snap.lifecycle = domain::RuntimeLifecycle::degraded;
    auto found = std::find_if(snap.resources.begin(), snap.resources.end(), [](const auto& item) { return item.key.kind == domain::ResourceKind::rtc; });
    ASSERT_NE(found, snap.resources.end());
    found->resolution = domain::ResolutionOutcome::unresolved; found->resolution_reason = domain::ResourceErrorCode::adapter_not_supported;
    found->availability = domain::Availability::unavailable; found->health = domain::ResourceHealth::not_started;
    found->status_reason = found->resolution_reason;
    auto encoded = encode(message, Channel::rpc_reply); ASSERT_TRUE(encoded.successful());
    auto decoded = decode(*encoded.value, Channel::rpc_reply); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, message);
    EXPECT_FALSE(found->last_progress_age_ns); found->required = true;
    EXPECT_FALSE(encode(message, Channel::rpc_reply).successful());
}
TEST(IpcProjection, CaptureBudgetFutureObservationAndPolicyBoundsFail) {
    sbk::edge::test::RegistryFixture fixture; const auto registry = fixture.registry();
    const auto now = domain::MonotonicTime{} + std::chrono::seconds(10); platform::HardwareRegistryStore store;
    ASSERT_FALSE(store.publish_initial(registry, sbk::edge::test::progressed_status(*registry, now), now)); const auto view = store.acquire();
    EXPECT_TRUE(project_snapshot(*view, {0, limits::capture_budget_ns, now, 600'000'000}).successful());
    EXPECT_EQ(project_snapshot(*view, {0, limits::capture_budget_ns + 1, now, 600'000'000}).error, CodecError::clock_unavailable);
    EXPECT_FALSE(project_snapshot(*view, {0, 0, now - std::chrono::nanoseconds(1), 600'000'000}).successful());
    EXPECT_FALSE(project_snapshot(*view, {0, 0, now, 0}).successful());
    EXPECT_FALSE(project_snapshot(*view, {0, 0, now, limits::max_ttl_ns + 1}).successful());
}
TEST(IpcProjection, ServiceDiagnosticsExposeOnlyScalarRedactedFailures) {
    runtime::RuntimeDiagnostics diagnostics; diagnostics.lifecycle = domain::RuntimeLifecycle::failed;
    diagnostics.failure = runtime::RuntimeFailure{runtime::RuntimeError::heartbeat_expired, domain::ResourceKey{domain::ResourceKind::rs485, "rs485_1"},
        domain::ResourceErrorCode::resource_deadline_exceeded};
    diagnostics.cleanup_failure = runtime::RuntimeFailure{runtime::RuntimeError::shutdown_timeout, std::nullopt, std::nullopt};
    diagnostics.profile_errors.push_back({domain::DiagnosticCode::input_io_error, "/secret/path", "secret-token"});
    auto status = project_service_status(diagnostics); ASSERT_TRUE(status.successful());
    EXPECT_EQ(status.value->failure->code, FailureCode::heartbeat_expired); EXPECT_EQ(status.value->cleanup_failure->code, FailureCode::shutdown_timeout);
    auto message = service_reply(); message.payload = *status.value; auto bytes = encode(message, Channel::rpc_reply); ASSERT_TRUE(bytes.successful());
    EXPECT_EQ(bytes.value->find("secret"), std::string::npos); EXPECT_EQ(bytes.value->find("/secret/path"), std::string::npos);
    auto decoded = decode(*bytes.value, Channel::rpc_reply); ASSERT_TRUE(decoded.successful()); EXPECT_EQ(*decoded.value, message);
    diagnostics.failure->code = static_cast<runtime::RuntimeError>(999); EXPECT_FALSE(project_service_status(diagnostics).successful());
}
}  // namespace sbk::edge::ipc::test
