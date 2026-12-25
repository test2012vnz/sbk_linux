#include <sbk_edge/config/fleet_config.hpp>

#include <gtest/gtest.h>

#include <string>

namespace sbk::edge::config {
namespace {

constexpr std::int64_t now_utc = 1'798'156'800'000LL;
const std::string hw_hash(64, 'a');

FleetReportedState make_reported(std::string active_json = R"({"site":{"poll_interval_ms":500},"storage":{"retention_days":7}})") {
    FleetReportedState state;
    state.software_version = "0.2.5";
    state.bsp_version = "horus-r1";
    state.board_model = "sbk-edge-horus";
    state.hardware_profile_id = "horus-2rs485-2eth";
    state.hardware_profile_sha256 = hw_hash;
    state.config_schema_version = 1;
    state.config_revision = 1;
    state.active_config_json = std::move(active_json);
    state.certificates.push_back({"cloud-mtls", std::string(64, 'b'), now_utc + 86'400'000LL, true});
    return state;
}

FleetTemplate make_template(std::string json = R"({"site":{"poll_interval_ms":250,"export_limit_w":5000},"storage":{"retention_days":14}})") {
    FleetTemplate t;
    t.template_id = "solar-rooftop-v1";
    t.template_version = 2;
    t.required_schema_version = 1;
    t.allowed_board_models = {"sbk-edge-horus", "tl536-evm"};
    t.config_json = std::move(json);
    return t;
}

TEST(FleetConfigTest, TemplatePlusSiteOverrideMergeAndDriftDetection) {
    const auto reported = make_reported();
    const auto templ = make_template();
    const SiteOverride over{"site-hcm-01", 3, R"({"site":{"export_limit_w":12000}})"};

    const auto desired = compose_desired_config(reported, templ, over);
    ASSERT_FALSE(desired.error.has_value());
    EXPECT_EQ(desired.sha256.size(), 64U);
    EXPECT_NE(desired.canonical_json.find(R"("export_limit_w":12000)"), std::string::npos);
    EXPECT_NE(desired.canonical_json.find(R"("poll_interval_ms":250)"), std::string::npos);
    EXPECT_NE(desired.canonical_json.find(R"("retention_days":14)"), std::string::npos);

    const auto drift = detect_config_drift(reported.active_config_json, desired.canonical_json);
    ASSERT_FALSE(drift.error.has_value());
    EXPECT_FALSE(drift.in_sync);
    EXPECT_EQ(drift.entries.size(), 3U);

    const auto in_sync = detect_config_drift(desired.canonical_json, desired.canonical_json);
    ASSERT_FALSE(in_sync.error.has_value());
    EXPECT_TRUE(in_sync.in_sync);
    EXPECT_TRUE(in_sync.entries.empty());
}

TEST(FleetConfigTest, RejectsIncompatibleBoardSchemaProfileAndForbiddenIdentityOrSecret) {
    const auto reported = make_reported();

    // Wrong board model
    auto bad_board = make_template();
    bad_board.allowed_board_models = {"other-board-x"};
    EXPECT_EQ(compose_desired_config(reported, bad_board).error, FleetConfigError::incompatible_board);

    // Wrong schema version
    auto bad_schema = make_template();
    bad_schema.required_schema_version = 2;
    EXPECT_EQ(compose_desired_config(reported, bad_schema).error, FleetConfigError::incompatible_schema);

    // Wrong hardware profile
    auto bad_hw = make_template();
    bad_hw.allowed_hardware_profiles = {"horus-3rs485-4eth"};
    EXPECT_EQ(compose_desired_config(reported, bad_hw).error, FleetConfigError::incompatible_hardware_profile);

    // Disallowed section (network excluded from generic fleet template)
    auto bad_section = make_template(R"({"network":{"wan_ip":"10.0.0.2"}})");
    EXPECT_EQ(compose_desired_config(reported, bad_section).error, FleetConfigError::disallowed_section);

    // Identity / private key / hardware secret forbidden at any nesting depth
    for (const char* bad_json : {
             R"({"site":{"cloud_identity":"gw-001"}})",
             R"({"site":{"nested":{"private_key":"-----BEGIN"}}})",
             R"({"storage":{"hardware_sha256":"0000"}})",
             R"({"alerts":{"webhook":{"auth_token":"abc"}}})",
         }) {
        auto bad_secret = make_template(bad_json);
        const auto res = compose_desired_config(reported, bad_secret);
        EXPECT_EQ(res.error, FleetConfigError::forbidden_identity_or_secret) << bad_json;
        EXPECT_FALSE(res.offending_path.empty());
    }

    // Override injecting forbidden key is also rejected before merge
    const SiteOverride bad_over{"site-01", 1, R"({"site":{"vpn_credential":"leaked"}})"};
    EXPECT_EQ(compose_desired_config(reported, make_template(), bad_over).error,
        FleetConfigError::forbidden_identity_or_secret);
}

TEST(FleetConfigTest, LocalChangeTriggersCasConflictWithoutOverwriting) {
    FleetJobCoordinator coord(make_reported());
    ASSERT_TRUE(coord.valid());
    const std::string rev1_hash = coord.reported().config_sha256;

    // Local technician edits config to revision 2 before backend job arrives.
    ASSERT_TRUE(coord.notify_local_config_change(2, R"({"site":{"poll_interval_ms":1000},"storage":{"retention_days":7}})"));
    const std::string local_json = coord.reported().active_config_json;
    const std::string local_hash = coord.reported().config_sha256;

    bool apply_called = false;
    FleetConfigJob job{"job-cas-1", 1, 1, rev1_hash, now_utc + 60'000, make_template(), std::nullopt};
    const auto receipt = coord.process_job(job, now_utc, true, [&](std::string_view, std::uint64_t) {
        apply_called = true;
        return true;
    });

    EXPECT_EQ(receipt.outcome, FleetJobOutcome::conflict_cas);
    EXPECT_FALSE(apply_called);
    EXPECT_EQ(coord.reported().config_revision, 2U);
    EXPECT_EQ(coord.reported().config_sha256, local_hash);
    EXPECT_EQ(coord.reported().active_config_json, local_json);
}

TEST(FleetConfigTest, DuplicateReorderedExpiredRollbackAndOfflineReconnectReporting) {
    FleetJobCoordinator coord(make_reported());
    ASSERT_TRUE(coord.valid());

    int apply_count = 0;
    auto ok_apply = [&](std::string_view, std::uint64_t) { ++apply_count; return true; };

    // 1. Valid job applies cleanly (rev 1 -> 2, generation 10).
    FleetConfigJob j1{"job-001", 10, 1, coord.reported().config_sha256, now_utc + 60'000, make_template(), std::nullopt};
    const auto r1 = coord.process_job(j1, now_utc, true, ok_apply);
    EXPECT_EQ(r1.outcome, FleetJobOutcome::applied);
    EXPECT_EQ(r1.config_revision_after, 2U);
    EXPECT_EQ(apply_count, 1);

    // 2. Duplicate delivery of job-001 is idempotent (no second apply).
    const auto r1_dup = coord.process_job(j1, now_utc + 5'000, true, ok_apply);
    EXPECT_EQ(r1_dup.outcome, FleetJobOutcome::duplicate_idempotent);
    EXPECT_EQ(apply_count, 1);

    // 3. Reordered stale generation (9 <= 10) is rejected.
    FleetConfigJob j_old{"job-002", 9, 2, coord.reported().config_sha256, now_utc + 60'000, make_template(), std::nullopt};
    const auto r_old = coord.process_job(j_old, now_utc + 6'000, true, ok_apply);
    EXPECT_EQ(r_old.outcome, FleetJobOutcome::rejected_reordered);

    // 4. Expired job arriving after long offline is rejected (never replayed!).
    FleetConfigJob j_exp{"job-003", 11, 2, coord.reported().config_sha256, now_utc + 10'000, make_template(), std::nullopt};
    const auto r_exp = coord.process_job(j_exp, now_utc + 20'000, true, ok_apply);
    EXPECT_EQ(r_exp.outcome, FleetJobOutcome::rejected_expired);

    // 5. Failed ConfigOwner apply triggers rollback and keeps revision 2 intact.
    const std::string hash_before_fail = coord.reported().config_sha256;
    FleetConfigJob j_fail{"job-004", 12, 2, hash_before_fail, now_utc + 120'000,
        make_template(R"({"site":{"poll_interval_ms":200}})"), std::nullopt};
    const auto r_fail = coord.process_job(j_fail, now_utc + 25'000, true,
        [](std::string_view, std::uint64_t) { return false; });
    EXPECT_EQ(r_fail.outcome, FleetJobOutcome::rolled_back);
    EXPECT_EQ(coord.reported().config_revision, 2U);
    EXPECT_EQ(coord.reported().config_sha256, hash_before_fail);
    EXPECT_EQ(coord.high_water_generation(), 10U);

    // 6. Offline/reconnect reporting queue retained all 4 processed receipts and drains on ACK.
    ASSERT_EQ(coord.pending_reports().size(), 4U);
    EXPECT_TRUE(coord.acknowledge_report("job-001"));
    EXPECT_TRUE(coord.acknowledge_report("job-002"));
    EXPECT_TRUE(coord.acknowledge_report("job-003"));
    EXPECT_TRUE(coord.acknowledge_report("job-004"));
    EXPECT_TRUE(coord.pending_reports().empty());
    EXPECT_FALSE(coord.acknowledge_report("job-001"));
}

}  // namespace
}  // namespace sbk::edge::config
