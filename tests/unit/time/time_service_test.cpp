#include <sbk_edge/time/time_service.hpp>
#include <sbk_edge/platform/linux/time_source.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <limits>
#include "support/durable_test_support.hpp"
#include <sys/stat.h>

namespace sbk::edge::time {
namespace {
constexpr auto epoch = "123456789abcdef0123456789abcdef0";
constexpr std::int64_t utc = 1788393600000LL;
Observation sample(std::int64_t elapsed = 0) {
    return {10000 + elapsed, 10000 + elapsed, utc + elapsed, true, true, false, {}, Tracking{utc + elapsed - 100, 2, 1, 0.1, true, true}};
}
Policy policy() { Policy p; p.stable_ms = 500; p.holdover_ms = 2000; return p; }
TEST(TimeService, AcquisitionMustCompleteBeforeHoldover) {
    Coordinator c(policy(), epoch);
    EXPECT_EQ(c.observe(sample()).state, State::acquiring);
    auto lost = sample(250); lost.ntp.reset();
    EXPECT_FALSE(c.observe(lost).valid);
    EXPECT_FALSE(c.observe(sample(500)).valid);
    EXPECT_TRUE(c.observe(sample(1000)).valid);
    lost = sample(1250); lost.ntp.reset();
    EXPECT_EQ(c.observe(lost).state, State::holdover);
    lost = sample(3100); lost.ntp.reset();
    EXPECT_FALSE(c.observe(lost).valid);
}
TEST(TimeService, SourceEvidenceMustBeFreshAndBounded) {
    for (int fault = 0; fault < 7; ++fault) {
        Coordinator c(policy(), epoch);
        auto x = sample();
        if (fault == 0) { x.ntp->external = false; }
        if (fault == 1) { x.ntp->synchronized = false; }
        if (fault == 2) { x.ntp->error_ms = 1001; }
        if (fault == 3) { x.ntp->reference_utc_ms -= 300001; }
        if (fault == 4) { x.kernel_synchronized = false; }
        if (fault == 5) { x.ntp->skew_ppm = std::numeric_limits<double>::quiet_NaN(); }
        if (fault == 6) { x.ntp->stratum = 16; }
        EXPECT_EQ(c.observe(x).state, State::unsynchronized) << fault;
    }
}
TEST(TimeService, HoldoverUncertaintyCanExpireBeforeAgeLimit) {
    auto p = policy(); p.max_error_ms = 2;
    Coordinator c(p, epoch);
    (void)c.observe(sample());
    auto x = sample(500); x.ntp->skew_ppm = 10000;
    ASSERT_TRUE(c.observe(x).valid);
    x = sample(750); x.ntp.reset();
    EXPECT_FALSE(c.observe(x).valid);
}
TEST(TimeService, DiscontinuitiesRevokeValidityAndRequireStableAcquisition) {
    for (int fault = 0; fault < 4; ++fault) {
        Coordinator c(policy(), epoch);
        (void)c.observe(sample()); const auto accepted = c.observe(sample(500)); ASSERT_TRUE(accepted.valid);
        auto x = sample(750);
        if (fault == 0) { x.utc_ms += 60000; }
        if (fault == 1) { x.utc_ms -= 60000; }
        if (fault == 2) { x.boottime_ms += 5000; x.utc_ms += 5000; }
        if (fault == 3) { x.clock_ok = false; }
        const auto rejected = c.observe(x);
        EXPECT_FALSE(rejected.valid); EXPECT_GT(rejected.generation, accepted.generation);
        EXPECT_EQ(rejected.state, fault == 3 ? State::unavailable : State::discontinuous);
    }
}
TEST(TimeService, RtcRequiresExplicitTrustVoltageAndBoundedWindow) {
    auto p = policy(); p.trust_rtc = true; p.rtc_boot_valid_ms = 1000;
    Coordinator c(p, epoch);
    auto x = sample(); x.ntp.reset(); x.rtc_utc_ms = x.utc_ms;
    EXPECT_FALSE(c.observe(x).valid);
    x.rtc_voltage_ok = true; (void)c.observe(x);
    x = sample(500); x.ntp.reset(); x.rtc_utc_ms = x.utc_ms; x.rtc_voltage_ok = true;
    EXPECT_EQ(c.observe(x).state, State::rtc);
    x = sample(1250); x.ntp.reset(); x.rtc_utc_ms = x.utc_ms; x.rtc_voltage_ok = true;
    EXPECT_FALSE(c.observe(x).valid);
    p.trust_rtc = false; Coordinator untrusted(p, epoch);
    EXPECT_FALSE(untrusted.observe(x).valid);
}
TEST(TimeService, SnapshotStrictTypesFreshnessAndOverflow) {
    Coordinator c(policy(), epoch); (void)c.observe(sample());
    const auto s = c.observe(sample(500));
    ASSERT_TRUE(decode_snapshot(encode_snapshot(s)));
    EXPECT_EQ(project_utc(s, 10600), utc + 600);
    EXPECT_FALSE(project_utc(s, s.sampled_ms - 1));
    EXPECT_FALSE(project_utc(s, s.valid_until_ms));
    for (const auto* field : {"schema_version", "generation", "sequence", "state", "sampled_ms", "valid_until_ms"}) {
        auto j = nlohmann::json::parse(encode_snapshot(s)); j[field] = true;
        EXPECT_FALSE(decode_snapshot(j.dump())) << field;
    }
    auto bad = s; bad.sampled_ms = INT64_MIN;
    EXPECT_FALSE(project_utc(bad, INT64_MAX));
    auto j = nlohmann::json::parse(encode_snapshot(s)); j["state"] = UINT64_MAX;
    EXPECT_FALSE(decode_snapshot(j.dump()));
}
TEST(TimeService, ChronyCsvRejectsUnsynchronizedLocalAndMalformedEvidence) {
    const std::string row = "01020304,1.2.3.4,2,1788393600,0.0001,0.0001,0.0001,1,0.1,1,0.002,0.003,64,Normal\n";
    const auto parsed = parse_chrony_tracking(row);
    ASSERT_TRUE(parsed); EXPECT_TRUE(parsed->synchronized); EXPECT_TRUE(parsed->external);
    EXPECT_NEAR(parsed->error_ms, 4.1, 1e-6); EXPECT_DOUBLE_EQ(parsed->skew_ppm, 1);
    EXPECT_FALSE(parse_chrony_tracking(row + row));
    EXPECT_FALSE(parse_chrony_tracking(row.substr(0, row.size() - 3)));
    auto local = row; local.replace(0, 8, "7F7F0101"); EXPECT_FALSE(parse_chrony_tracking(local)->external);
    auto lost = row; lost.replace(lost.find("Normal"), 6, "Not synchronised"); EXPECT_FALSE(parse_chrony_tracking(lost)->synchronized);
    auto nan = row; nan.replace(nan.find("0.0001"), 6, "nan"); EXPECT_FALSE(parse_chrony_tracking(nan));
}
TEST(TimeService, MissingBackendRemainsReadOnlyAndUntrusted) {
    platform::linux::LinuxTimeSource source({"/nonexistent/sbk-chronyc", "/nonexistent/sbk-rtc", 323});
    const auto x = source.sample();
    EXPECT_FALSE(x.ntp); EXPECT_FALSE(x.rtc_utc_ms);
    Coordinator c(policy(), epoch); EXPECT_FALSE(c.observe(x).valid);
}
TEST(TimeService, ChronycSubprocessHasBoundedOutputDeadlineAndNoShellArguments) {
    file_test::TempRoot root;
    const auto executable = root.path / "chronyc-fixture";
    const auto write = [&](std::string_view script) {
        file_test::put(executable, script);
        ASSERT_EQ(::chmod(executable.c_str(), 0700), 0);
    };
    write("#!/bin/sh\n[ \"$1 $2 $3 $4 $5 $6 $7\" = '-n -c -h 127.0.0.1 -p 323 tracking' ] || exit 2\nprintf '01020304,1.2.3.4,2,1788393600,0,0,0,0,0,1,0.002,0.003,64,Normal\\n'\n");
    platform::linux::LinuxTimeSource source({executable, {}, 323});
    EXPECT_TRUE(source.sample().ntp);
    write("#!/bin/sh\nexec /bin/sleep 10\n");
    const auto begin = std::chrono::steady_clock::now();
    EXPECT_FALSE(source.sample().ntp);
    EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::seconds(2));
    write("#!/bin/sh\nexec /usr/bin/yes\n");
    EXPECT_FALSE(source.sample().ntp);
    ASSERT_EQ(::chmod(executable.c_str(), 0722), 0);
    EXPECT_FALSE(source.sample().ntp);
}
}
}
