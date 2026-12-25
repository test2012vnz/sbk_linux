#include <sbk_edge/update/development/service_health.hpp>
#include <nlohmann/json.hpp>
#include <gtest/gtest.h>
#include <string>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
using State = ServiceProjectionState;
Json snapshot(std::uint64_t sequence = 1, std::int64_t sampled = 1000) {
    Json config{{"config_epoch", std::string(32, '1')}, {"config_generation", std::string(32, '2')}, {"revision", 1}};
    Json m = config, r = config;
    m.update(Json{{"site_epoch", std::string(32, '3')}, {"site_generation", std::string(32, '4')}, {"site_revision", 1},
        {"hardware_sha256", std::string(64, '5')}, {"time_epoch", std::string(32, '6')}, {"time_generation", 1}});
    r.update(Json{{"hardware_sha256", std::string(64, '5')}, {"runtime_epoch", std::string(32, '7')}});
    Json c{{"runtime_epoch", std::string(32, '7')}, {"revision", 1}, {"time_epoch", std::string(32, '6')}, {"time_generation", 1},
        {"archive_schema", 1}, {"archive_identity", std::string(32, '8')}, {"archive_address", 4660}, {"archive_profile", "evn.2026-v1"}};
    const Json mc{{"owner_available", true}, {"polling_available", true}, {"reset_idle", true}, {"time_valid", true}};
    const Json rc{{"manager_connected", true}, {"config_current", true}, {"polling_running", true}, {"telemetry_fresh", true}, {"telemetry_good", true}};
    const Json cc{{"runtime_connected", true}, {"telemetry_fresh", true}, {"telemetry_good", true}, {"archive_ready", true}, {"time_ready", true}};
    Json services = Json::object(); int pid = 100;
    const auto add = [&](std::string name, Json scope, Json checks) {
        services[name] = {{"pid", ++pid}, {"ready", true}, {"paused", false}, {"health", {{"component", name}, {"sequence", sequence},
            {"sampled_ms", sampled}, {"scope", scope}, {"checks", checks}, {"state", "healthy"}, {"generation", "diagnostic"}}}};
    };
    add("manager", m, mc); add("runtime", r, rc); add("connector", c, cc);
    return {{"schema_version", 1}, {"supervisor_instance", std::string(32, '9')}, {"maintenance", nullptr}, {"services", services}};
}
TrialBinding binding(const Json& x) {
    const auto context = service_context(x.dump()).value();
    return {{1}, {2}, {3}, context.hardware, context.config, context.data, 1, "lab.1"};
}
class ServiceHealthTest : public ::testing::Test {
protected:
    Json x = snapshot();
    TrialBinding b = binding(x);
    TrialPolicy policy;
    ServiceHealthAdapter adapter{b, policy};
    ServiceProjection capture(std::int64_t now = 1000) { return adapter.capture(x.dump(), {now, now + 100}); }
    void advance(std::uint64_t sequence, std::int64_t now) {
        for (auto& service : x["services"]) { service["health"]["sequence"] = sequence; service["health"]["sampled_ms"] = now; }
    }
};
TEST_F(ServiceHealthTest, TypedMetadataIsStableAcrossProcessAndTimeGenerations) {
    const auto context = service_context(x.dump()); ASSERT_TRUE(context);
    x["supervisor_instance"] = std::string(32, 'a'); x["services"]["manager"]["pid"] = 999;
    for (const auto name : {"manager", "connector"}) { x["services"][name]["health"]["scope"]["time_epoch"] = std::string(32, 'b'); }
    EXPECT_EQ(service_context(x.dump()), context);
    x["services"]["manager"]["health"]["scope"]["site_revision"] = 2;
    EXPECT_NE(service_context(x.dump())->config, context->config);
}
TEST_F(ServiceHealthTest, HeldSourceRequiresThePinnedFallbackPlanAndOtherChecks) {
    const auto digest = std::string(64, 'a');
    auto& health = x["services"]["manager"]["health"];
    health["state"] = "degraded";
    health["checks"]["owner_available"] = false;
    health["scope"]["held_source_plan"] = digest;
    const auto fallback = decode_health_plan_digest(digest);
    ASSERT_TRUE(fallback);
    EXPECT_EQ(capture().state, State::unhealthy);
    ServiceHealthAdapter reader{b, policy, fallback};
    EXPECT_EQ(reader.capture(x.dump(), {1000,1100}).state, State::fresh);
    advance(2, 1100);
    health["scope"]["held_source_plan"] = std::string(64, 'b');
    EXPECT_EQ(reader.capture(x.dump(), {1100,1200}).state, State::unhealthy);
    advance(3, 1200);
    health["scope"]["held_source_plan"] = digest;
    health["checks"]["reset_idle"] = false;
    EXPECT_EQ(reader.capture(x.dump(), {1200,1300}).state, State::unhealthy);
    advance(4, 1300);
    health["checks"]["reset_idle"] = true;
    x["services"]["runtime"]["health"]["checks"]["config_current"] = false;
    EXPECT_EQ(reader.capture(x.dump(), {1300,1400}).state, State::unhealthy);
}
TEST_F(ServiceHealthTest, DuplicatePollAndPartialProducerAdvanceCannotRenewProof) {
    const auto first = capture(); ASSERT_EQ(first.state, State::fresh); ASSERT_TRUE(first.proof);
    EXPECT_EQ(capture(1100).state, State::duplicate); EXPECT_FALSE(capture(1200).proof);
    x["services"]["runtime"]["health"]["sequence"] = 2; x["services"]["runtime"]["health"]["sampled_ms"] = 1500;
    EXPECT_EQ(capture(1500).state, State::duplicate);
    advance(3, 1600); const auto next = capture(1600); EXPECT_EQ(next.state, State::fresh);
    ASSERT_TRUE(next.proof); EXPECT_EQ(next.proof->sequence, first.proof->sequence + 1);
}
TEST_F(ServiceHealthTest, OriginalMinimumTimestampAndExclusiveTtlArePreserved) {
    x["services"]["connector"]["health"]["sampled_ms"] = 900;
    const auto result = capture(1100); ASSERT_TRUE(result.proof); EXPECT_EQ(result.proof->sampled_ms, 900);
    EXPECT_EQ(capture(2899).state, State::duplicate);
    const auto expired = capture(2900); EXPECT_EQ(expired.state, State::unhealthy); ASSERT_TRUE(expired.proof);
    EXPECT_FALSE(expired.proof->services_healthy);
}
TEST_F(ServiceHealthTest, RegressionAndSameSequenceChangedPayloadFailClosed) {
    ASSERT_EQ(capture().state, State::fresh);
    advance(2, 1500); ASSERT_EQ(capture(1500).state, State::fresh);
    advance(1, 1600); EXPECT_EQ(capture(1600).state, State::replay);
    advance(2, 1500); x["services"]["runtime"]["health"]["checks"]["telemetry_good"] = false;
    EXPECT_EQ(capture(1600).state, State::replay);
}
TEST_F(ServiceHealthTest, RestartRequiresNewGraphAndProbation) {
    TrialPolicy p = policy; p.probation_ms = 500;
    TrialHealthGate gate(b, p, {1000, 1100});
    auto sample = capture(); ASSERT_TRUE(sample.proof); (void)gate.observe(*sample.proof, {1000, 1100});
    advance(2, 1600); sample = capture(1600); ASSERT_TRUE(sample.proof);
    EXPECT_EQ(gate.observe(*sample.proof, {1600, 1700}).decision, TrialDecision::eligible);
    advance(3, 1700); x["services"]["connector"]["pid"] = 999;
    sample = capture(1700); ASSERT_TRUE(sample.proof);
    EXPECT_EQ(gate.observe(*sample.proof, {1700, 1800}).decision, TrialDecision::waiting);
    EXPECT_EQ(gate.evaluate({2200, 2300}).decision, TrialDecision::eligible);
}
TEST_F(ServiceHealthTest, MaintenanceAndCurrentFaultImmediatelyRevokeEvenWithoutNewSequence) {
    TrialPolicy p = policy; p.probation_ms = 500; TrialHealthGate gate(b, p, {1000, 1100});
    (void)gate.observe(*capture().proof, {1000, 1100}); advance(2, 1600);
    EXPECT_EQ(gate.observe(*capture(1600).proof, {1600, 1700}).decision, TrialDecision::eligible);
    x["maintenance"] = Json::object(); const auto denied = capture(1650); ASSERT_TRUE(denied.proof);
    EXPECT_EQ(denied.state, State::unhealthy);
    EXPECT_EQ(gate.observe(*denied.proof, {1650, 1750}).decision, TrialDecision::waiting);
    x["maintenance"] = nullptr;
    EXPECT_EQ(capture(1700).state, State::duplicate);
    EXPECT_EQ(gate.evaluate({1700, 1800}).decision, TrialDecision::waiting);
    x["services"]["runtime"]["ready"] = false;
    EXPECT_EQ(capture(1700).state, State::unhealthy);
}
TEST_F(ServiceHealthTest, WrongHardwareConfigArchiveOrRuntimeBindingCannotBecomeHealthy) {
    auto original = x;
    for (const auto field : {"site_revision", "site_epoch", "site_generation"}) {
        x = original; auto& v = x["services"]["manager"]["health"]["scope"][field]; v = field == std::string("site_revision") ? Json(2) : Json(std::string(32, 'a'));
        EXPECT_EQ(capture().state, State::context_mismatch);
    }
    x = original; x["services"]["runtime"]["health"]["scope"]["hardware_sha256"] = std::string(64, 'a');
    EXPECT_EQ(capture().state, State::invalid);
    x = original; x["services"]["connector"]["health"]["scope"]["archive_identity"] = std::string(32, 'a');
    EXPECT_EQ(capture().state, State::context_mismatch);
    x = original; x["services"]["connector"]["health"]["scope"]["runtime_epoch"] = std::string(32, 'a');
    EXPECT_EQ(capture().state, State::invalid);
}
TEST_F(ServiceHealthTest, TimeMismatchMissingTimeAndArchiveFailureRevoke) {
    x["services"]["connector"]["health"]["scope"]["time_generation"] = 2;
    EXPECT_EQ(capture().state, State::unhealthy);
    x = snapshot(2, 1500); x["services"]["manager"]["health"]["checks"]["time_valid"] = false;
    EXPECT_EQ(capture(1500).state, State::unhealthy);
    x = snapshot(3, 1600); x["services"]["connector"]["health"]["checks"]["archive_ready"] = false;
    EXPECT_EQ(capture(1600).state, State::unhealthy);
}
TEST_F(ServiceHealthTest, ParserRejectsBoundsTypesDuplicateKeysDepthAndFutureSamples) {
    EXPECT_FALSE(service_context(std::string(16385, ' ')));
    EXPECT_FALSE(service_context("{\"schema_version\":1,\"schema_version\":1}"));
    EXPECT_FALSE(service_context(std::string(16, '[') + "0" + std::string(16, ']')));
    x["services"]["runtime"]["health"]["sequence"] = true; EXPECT_EQ(capture().state, State::invalid);
    x = snapshot(); x["services"]["runtime"]["health"]["sampled_ms"] = UINT64_MAX; EXPECT_EQ(capture().state, State::invalid);
    x = snapshot(); EXPECT_EQ(capture(999).state, State::unhealthy);
    x["services"].erase("connector"); EXPECT_EQ(capture().state, State::invalid);
}
TEST_F(ServiceHealthTest, DiagnosticGenerationDoesNotBindOrGrantAuthority) {
    const auto first = capture(); ASSERT_TRUE(first.proof);
    advance(2, 1500); x["services"]["runtime"]["health"]["generation"] = "anything";
    const auto next = capture(1500); ASSERT_TRUE(next.proof); EXPECT_EQ(next.proof->graph, first.proof->graph);
}
TEST_F(ServiceHealthTest, AdditionalFailedCheckCannotBeIgnored) {
    x["services"]["manager"]["health"]["checks"]["storage_capacity"] = false;
    x["services"]["manager"]["health"]["state"] = "degraded";
    const auto result = capture(); EXPECT_EQ(result.state, State::unhealthy);
    ASSERT_TRUE(result.proof); EXPECT_FALSE(result.proof->services_healthy);
}
TEST_F(ServiceHealthTest, UnknownScopeRequiresExplicitAdapterVersionSupport) {
    x["services"]["manager"]["health"]["scope"]["new_config_owner"] = std::string(32, 'a');
    EXPECT_EQ(capture().state, State::invalid);
}
void managed_policy(Json& value) {
    auto& manager = value["services"]["manager"]["health"];
    manager["scope"].update(Json{{"time_policy_store", std::string(32, 'a')}, {"time_policy_epoch", std::string(32, 'b')},
        {"time_policy_generation", std::string(32, 'c')}, {"time_policy_revision", 1}});
    manager["checks"]["time_policy_applied"] = true;
}
TEST_F(ServiceHealthTest, ManagedTimePolicyBindsConfigSeparatelyFromUtcQualityGeneration) {
    const auto legacy = service_context(x.dump()); ASSERT_TRUE(legacy);
    managed_policy(x); const auto managed = service_context(x.dump()); ASSERT_TRUE(managed);
    EXPECT_NE(managed->config, legacy->config); EXPECT_EQ(managed->data, legacy->data);
    x["services"]["manager"]["health"]["scope"]["time_generation"] = 2;
    EXPECT_EQ(service_context(x.dump()), managed);
    x["services"]["manager"]["health"]["scope"]["time_policy_revision"] = 2;
    EXPECT_NE(service_context(x.dump())->config, managed->config);
    x = snapshot(); EXPECT_EQ(service_context(x.dump()), legacy);
}
TEST_F(ServiceHealthTest, ManagedTimePolicyTupleIsCompleteTypedAndManagerOwned) {
    managed_policy(x); const auto original = x;
    for (auto key : {"time_policy_store", "time_policy_epoch", "time_policy_generation", "time_policy_revision"}) {
        x = original; x["services"]["manager"]["health"]["scope"].erase(key); EXPECT_FALSE(service_context(x.dump()));
    }
    x = original; x["services"]["manager"]["health"]["scope"]["time_policy_revision"] = true; EXPECT_FALSE(service_context(x.dump()));
    x = original; x["services"]["manager"]["health"]["checks"].erase("time_policy_applied"); EXPECT_FALSE(service_context(x.dump()));
    x = snapshot(); x["services"]["manager"]["health"]["checks"]["time_policy_applied"] = true; EXPECT_FALSE(service_context(x.dump()));
    x = original; x["services"]["runtime"]["health"]["scope"]["time_policy_store"] = std::string(32, 'a'); EXPECT_FALSE(service_context(x.dump()));
}
TEST_F(ServiceHealthTest, PendingTimePolicyRevokesHealthEvenWhenUtcIsOptional) {
    managed_policy(x); auto p = policy; p.require_time = false;
    ServiceHealthAdapter reader{binding(x), p};
    ASSERT_EQ(reader.capture(x.dump(), {1000, 1100}).state, State::fresh);
    advance(2, 1500); x["services"]["manager"]["health"]["checks"]["time_policy_applied"] = false;
    x["services"]["manager"]["health"]["state"] = "degraded";
    const auto result = reader.capture(x.dump(), {1500, 1600}); ASSERT_TRUE(result.proof);
    EXPECT_EQ(result.state, State::unhealthy); EXPECT_FALSE(result.proof->services_healthy);
}
}
}
