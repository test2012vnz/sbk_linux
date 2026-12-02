#include <sbk_edge/config/time_config.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <array>
#include <fstream>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>

namespace {
using namespace sbk::edge;
using namespace config;
using Json = nlohmann::json;
constexpr auto production = domain::Environment::production;
constexpr auto lab = domain::Environment::lab;
constexpr std::string_view base = R"({"schema_version":1,"backend":"linux","policy":{}})";
Json document() { return Json::parse(base); }
void rejected(std::string_view bytes, TimePolicyError expected = TimePolicyError::invalid) {
    const auto result = parse_time_policy(bytes, lab);
    EXPECT_EQ(result.error, expected); EXPECT_FALSE(result.document); EXPECT_FALSE(result.valid());
}
TEST(TimeConfig, DefaultsPreserveOriginalBytesAndGoldenDigest) {
    const auto result = parse_time_policy(base, production); ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.document->bytes(), base);
    EXPECT_EQ(result.document->sha256(), "f11a14a575a3c5b9b5a6efc17a072335e2a26eed0dd1ed764aea6e535e0ab7d2");
    const auto& value = result.document->settings();
    EXPECT_EQ(value.backend, TimeBackend::linux_clock); EXPECT_EQ(value.chronyc, "/usr/bin/chronyc"); EXPECT_EQ(value.monitor_port, 323);
    EXPECT_EQ(value.policy.source_max_age_ms, 300000); EXPECT_EQ(value.policy.holdover_ms, 300000);
    EXPECT_EQ(value.policy.stable_ms, 2000); EXPECT_EQ(value.policy.jump_ms, 250); EXPECT_EQ(value.policy.suspend_ms, 5);
    EXPECT_EQ(value.policy.max_error_ms, 1000); EXPECT_EQ(value.policy.rtc_tolerance_ms, 2000); EXPECT_EQ(value.policy.rtc_boot_valid_ms, 300000);
    EXPECT_FALSE(value.policy.trust_rtc);
    const auto spaced = parse_time_policy(std::string(base) + "\n", production); ASSERT_TRUE(spaced.valid());
    EXPECT_NE(spaced.document->sha256(), result.document->sha256()); EXPECT_EQ(spaced.document->bytes().back(), '\n');
}
TEST(TimeConfig, ShippedPolicyRemainsValidWithoutNormalization) {
    std::ifstream input(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "packaging/service/time-policy.example.json"); ASSERT_TRUE(input.good());
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    const auto result = parse_time_policy(bytes, production); ASSERT_TRUE(result.valid());
    EXPECT_EQ(result.document->bytes(), bytes); EXPECT_TRUE(time::valid_policy(result.document->settings().policy));
}
TEST(TimeConfig, FixtureRequiresExplicitLabEnvironment) {
    auto value = document(); value["backend"] = "fixture";
    const auto allowed = parse_time_policy(value.dump(), lab); ASSERT_TRUE(allowed.valid());
    EXPECT_EQ(allowed.document->settings().backend, TimeBackend::fixture); EXPECT_EQ(allowed.document->settings().fixture_utc_ms, 1788393600000LL);
    const auto forbidden = parse_time_policy(value.dump(), production);
    EXPECT_EQ(forbidden.error, TimePolicyError::fixture_forbidden); EXPECT_FALSE(forbidden.document);
    EXPECT_FALSE(parse_time_policy(base, static_cast<domain::Environment>(99)).valid());
}
TEST(TimeConfig, ExplicitFieldsReachTypedPolicyAndSourceSettings) {
    const auto result = parse_time_policy(R"({"schema_version":1,"backend":"fixture","chronyc":"/opt/bin/chronyc","monitor_port":65535,
        "fixture_utc_ms":1788393601000,"policy":{"source_max_age_ms":1000,"holdover_ms":0,"stable_ms":100,"jump_ms":10,
        "suspend_ms":1,"max_error_ms":1,"rtc_tolerance_ms":1000,"rtc_boot_valid_ms":0,"trust_rtc":true}})", lab);
    ASSERT_TRUE(result.valid()); const auto& settings = result.document->settings();
    EXPECT_EQ(settings.chronyc, "/opt/bin/chronyc"); EXPECT_EQ(settings.monitor_port, 65535); EXPECT_EQ(settings.fixture_utc_ms, 1788393601000LL);
    const auto& p = settings.policy;
    EXPECT_EQ(p.source_max_age_ms, 1000); EXPECT_EQ(p.holdover_ms, 0); EXPECT_EQ(p.stable_ms, 100); EXPECT_EQ(p.jump_ms, 10);
    EXPECT_EQ(p.suspend_ms, 1); EXPECT_EQ(p.max_error_ms, 1); EXPECT_EQ(p.rtc_tolerance_ms, 1000); EXPECT_EQ(p.rtc_boot_valid_ms, 0); EXPECT_TRUE(p.trust_rtc);
}
TEST(TimeConfig, VersionAndRequiredFieldsAreStrict) {
    for (const auto* name : {"schema_version", "backend", "policy"}) { auto value = document(); value.erase(name); rejected(value.dump()); }
    for (auto version : {0, 2, -1}) { auto value = document(); value["schema_version"] = version; rejected(value.dump(), TimePolicyError::unsupported_version); }
    for (const auto& version : {Json(1.0), Json("1"), Json(true), Json(nullptr)}) { auto value = document(); value["schema_version"] = version; rejected(value.dump()); }
    for (const auto& backend : {Json("ntp"), Json(1), Json(nullptr)}) { auto value = document(); value["backend"] = backend; rejected(value.dump()); }
}
TEST(TimeConfig, UnknownFieldsAndObjectTypesCannotCreatePartialDocument) {
    auto value = document(); value["password"] = "never-returned"; rejected(value.dump());
    value = document(); value["policy"]["unknown"] = 1; rejected(value.dump());
    for (const auto& policy : {Json::array(), Json(nullptr), Json(false), Json(1)}) { value = document(); value["policy"] = policy; rejected(value.dump()); }
    rejected("[]"); rejected("null"); rejected("false");
}
struct Bound { const char* key; std::int64_t minimum, maximum; };
constexpr std::array bounds{Bound{"source_max_age_ms", 1000, 86400000}, Bound{"holdover_ms", 0, 86400000},
    Bound{"stable_ms", 100, 60000}, Bound{"jump_ms", 10, 60000}, Bound{"suspend_ms", 1, 1000},
    Bound{"max_error_ms", 1, 60000}, Bound{"rtc_tolerance_ms", 1000, 60000}, Bound{"rtc_boot_valid_ms", 0, 86400000}};
TEST(TimeConfig, EveryPolicyBoundIsCheckedBeforeNarrowing) {
    for (const auto& bound : bounds) {
        SCOPED_TRACE(bound.key);
        for (const auto number : {bound.minimum, bound.maximum}) {
            auto value = document(); value["policy"][bound.key] = number; EXPECT_TRUE(parse_time_policy(value.dump(), lab).valid());
        }
        for (const auto number : {bound.minimum - 1, bound.maximum + 1}) { auto value = document(); value["policy"][bound.key] = number; rejected(value.dump()); }
        auto value = document(); value["policy"][bound.key] = std::numeric_limits<std::uint64_t>::max(); rejected(value.dump());
    }
}
TEST(TimeConfig, NumericAndBooleanPolicyFieldsDoNotCoerce) {
    for (const auto& bound : bounds) {
        for (const auto& bad : {Json(true), Json(nullptr), Json("1000"), Json(1000.5)}) {
            auto value = document(); value["policy"][bound.key] = bad; rejected(value.dump());
        }
    }
    for (const auto& bad : {Json(1), Json(nullptr), Json("true")}) { auto value = document(); value["policy"]["trust_rtc"] = bad; rejected(value.dump()); }
}
TEST(TimeConfig, MonitorPortAndChronycPathRetainStartupConstraints) {
    for (const auto& port : {Json(0), Json(65536), Json(-1), Json(323.5), Json(true), Json("323"), Json(nullptr), Json(std::numeric_limits<std::uint64_t>::max())}) {
        auto value = document(); value["monitor_port"] = port; rejected(value.dump());
    }
    for (auto port : {1, 65535}) { auto value = document(); value["monitor_port"] = port; EXPECT_TRUE(parse_time_policy(value.dump(), lab).valid()); }
    for (const auto& path : {Json("chronyc"), Json(""), Json("/usr/../bin/chronyc"), Json("/usr/./bin/chronyc"), Json(std::string("/bin/a\0tail", 11)), Json(true), Json(nullptr)}) {
        auto value = document(); value["chronyc"] = path; rejected(value.dump());
    }
}
TEST(TimeConfig, FixtureUtcHasBoundedRangeAndCannotConfigureLinuxClock) {
    auto value = document(); value["fixture_utc_ms"] = time::utc_min_ms; rejected(value.dump()); value["backend"] = "fixture";
    for (const auto stamp : {time::utc_min_ms, time::utc_max_ms - 86400000 - 1}) { value["fixture_utc_ms"] = stamp; EXPECT_TRUE(parse_time_policy(value.dump(), lab).valid()); }
    for (const auto stamp : {time::utc_min_ms - 1, time::utc_max_ms - 86400000}) { value["fixture_utc_ms"] = stamp; rejected(value.dump()); }
    value["fixture_utc_ms"] = 1788393600000.5; rejected(value.dump());
}
TEST(TimeConfig, DuplicateKeysAreRejectedBeforeLastWinsIncludingEscapedKeys) {
    for (auto bytes : {R"({"schema_version":1,"schema_version":2,"backend":"linux","policy":{}})",
        R"({"schema_version":1,"backend":"linux","backend":"fixture","policy":{}})",
        R"({"schema_version":1,"backend":"linux","policy":{"trust_rtc":false,"trust_rtc":true}})",
        R"({"schema_version":1,"backend":"linux","policy":{},"pol\u0069cy":{}})"}) { rejected(bytes, TimePolicyError::duplicate_key); }
}
TEST(TimeConfig, TextMustBeOneBoundedUtf8JsonDocument) {
    rejected(std::string(time_policy_max_bytes + 1, ' '), TimePolicyError::size_limit);
    const auto exactly = parse_time_policy(std::string(base) + std::string(time_policy_max_bytes - base.size(), ' '), lab); ASSERT_TRUE(exactly.valid());
    EXPECT_EQ(exactly.document->bytes().size(), time_policy_max_bytes);
    for (const auto& bytes : {std::string{}, std::string(base) + "{}", std::string(base) + '\0',
        std::string("{\"x\":\"") + static_cast<char>(0xff) + "\"}"}) { rejected(bytes, TimePolicyError::malformed); }
}
TEST(TimeConfig, ComplexityRejectedBeforeBuildingUnboundedNestedDom) {
    rejected(std::string(20, '[') + "0" + std::string(20, ']'), TimePolicyError::complexity);
    auto value = document(); value["unexpected"] = Json::array();
    for (int i = 0; i < 300; ++i) { value["unexpected"].push_back(i); }
    rejected(value.dump(), TimePolicyError::complexity);
}
class TestHasher final : public ProfileHasher {
public:
    mutable unsigned calls{};
    unsigned mode{};
    std::optional<std::string> digest(std::string_view) const override {
        ++calls;
        if (mode == 0) { return {}; }
        if (mode == 1) { return std::string(64, 'G'); }
        if (mode == 2) { return std::string(63, 'a'); }
        if (mode == 3) { throw std::runtime_error("provider-private-detail"); }
        throw std::bad_alloc{};
    }
};
TEST(TimeConfig, HashProviderFailureNeverReturnsUnhashedDocument) {
    for (unsigned mode = 0; mode < 5; ++mode) {
        TestHasher hasher; hasher.mode = mode;
        const auto result = parse_time_policy(base, lab, hasher);
        EXPECT_FALSE(result.document); EXPECT_EQ(result.error, mode == 4 ? TimePolicyError::capacity : TimePolicyError::hash_failed); EXPECT_EQ(hasher.calls, 1U);
    }
    TestHasher hasher; EXPECT_EQ(parse_time_policy("{}", lab, hasher).error, TimePolicyError::invalid); EXPECT_EQ(hasher.calls, 0U);
}
TEST(TimeConfig, ReturnedDocumentOwnsInputAndRemainsValidAfterCallerBufferReleased) {
    std::string input(base); auto result = parse_time_policy(input, production); ASSERT_TRUE(result.valid());
    const auto retained = result.document; result.document.reset(); input.assign(8192, 'x'); input.clear();
    EXPECT_EQ(retained->bytes(), base); EXPECT_EQ(retained->settings().monitor_port, 323); EXPECT_EQ(retained->sha256().size(), 64U);
}
}  // namespace
