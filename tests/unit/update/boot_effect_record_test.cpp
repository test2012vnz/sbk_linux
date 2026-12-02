#include "boot_effect_record.hpp"
#include <gtest/gtest.h>
#include <limits>

namespace {
using namespace sbk::edge::boot_effect_record;
Json intent() { return {{"format", "sbk.edge.nor-guard-lab-intent"}, {"version", 2}, {"action", "order-switch"}, {"operation", std::string(32, '1')}, {"boot", "11111111-1111-4111-8111-111111111111"},
    {"before", std::string(64, '2')}, {"after", std::string(64, '3')}, {"issued_monotonic_ms", 1000}, {"issued_boottime_ms", 1001}, {"deadline_ms", 1500}, {"production_admission", false}}; }
Json receipt() { return {{"format", "sbk.edge.nor-guard-lab-receipt"}, {"version", 2}, {"action", "order-switch"}, {"operation", std::string(32, '1')}, {"boot", "11111111-1111-4111-8111-111111111111"},
    {"after", std::string(64, '3')}, {"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false}, {"effect_dispatches", 1}, {"observed_exit", 0}, {"reconciled", false}, {"install_authority", false}}; }
TEST(NorGuardRecord, ValidPairDoesNotGrantProductionAuthority) {
    const auto a = parse(intent().dump(), Kind::intent), b = parse(receipt().dump(), Kind::receipt); ASSERT_TRUE(a); ASSERT_TRUE(b); EXPECT_TRUE(same_operation(*a, *b));
    auto recovered = receipt(); recovered["reconciled"] = true; recovered["observed_exit"] = nullptr; EXPECT_TRUE(parse(recovered.dump(), Kind::receipt));
}
TEST(NorGuardRecord, RejectsUnknownVersionsFormatsFieldsAndActions) {
    for (const auto version : {0, 1, 3}) { auto value = intent(); value["version"] = version; EXPECT_FALSE(parse(value.dump(), Kind::intent)); }
    auto value = intent(); value["format"] = "foreign"; EXPECT_FALSE(parse(value.dump(), Kind::intent)); value = intent(); value["extra"] = true; EXPECT_FALSE(parse(value.dump(), Kind::intent));
    value = intent(); value["action"] = "install"; EXPECT_FALSE(parse(value.dump(), Kind::intent)); EXPECT_FALSE(parse(receipt().dump(), Kind::intent));
}
TEST(NorGuardRecord, RejectsDuplicateDeepOversizedAndNoncanonicalIdentity) {
    EXPECT_FALSE(parse("{\"version\":2,\"version\":2}", Kind::intent)); EXPECT_FALSE(parse(std::string(4097, ' '), Kind::intent));
    for (const auto* field : {"operation", "before", "after", "boot"}) { auto value = intent(); value[field] = "../foreign"; EXPECT_FALSE(parse(value.dump(), Kind::intent)); }
    auto value = intent(); value["operation"] = std::string(32, '0'); EXPECT_FALSE(parse(value.dump(), Kind::intent)); value["operation"] = std::string(32, 'A'); EXPECT_FALSE(parse(value.dump(), Kind::intent));
}
TEST(NorGuardRecord, RejectsInvalidClockBudgetOverflowAndCallerAdmission) {
    for (const auto number : {-1LL, 0LL, 1000LL, 6001LL, std::numeric_limits<long long>::max()}) { auto value = intent(); value["deadline_ms"] = number; EXPECT_FALSE(parse(value.dump(), Kind::intent)); }
    auto value = intent(); value["issued_monotonic_ms"] = std::numeric_limits<std::uint64_t>::max(); EXPECT_FALSE(parse(value.dump(), Kind::intent));
    value = intent(); value["production_admission"] = true; EXPECT_FALSE(parse(value.dump(), Kind::intent)); value["production_admission"] = 0; EXPECT_FALSE(parse(value.dump(), Kind::intent));
}
TEST(NorGuardRecord, RejectsUnverifiedReceiptAndAmbiguousExitEncoding) {
    for (const auto* field : {"resolved_by_readback", "child_quiesced"}) { auto value = receipt(); value[field] = false; EXPECT_FALSE(parse(value.dump(), Kind::receipt)); }
    for (const auto* field : {"completion_ack_used", "install_authority"}) { auto value = receipt(); value[field] = true; EXPECT_FALSE(parse(value.dump(), Kind::receipt)); }
    auto value = receipt(); value["effect_dispatches"] = 2; EXPECT_FALSE(parse(value.dump(), Kind::receipt)); value = receipt(); value["observed_exit"] = nullptr; EXPECT_FALSE(parse(value.dump(), Kind::receipt));
    value = receipt(); value["reconciled"] = true; EXPECT_FALSE(parse(value.dump(), Kind::receipt));
}
TEST(NorGuardRecord, EveryReceiptBindingFieldMustMatchIntent) {
    for (const auto* field : {"action", "operation", "boot", "after"}) { auto value = receipt(); value[field] = "different"; EXPECT_FALSE(same_operation(intent(), value)); }
}
TEST(NorGuardRecord, TrialActionsRequireExplicitVersionThree) {
    for (const auto* action : {"rauc-primary-B", "rauc-confirm-B"}) {
        auto a = intent(), b = receipt(); a["action"] = b["action"] = action;
        EXPECT_FALSE(parse(a.dump(), Kind::intent)); EXPECT_FALSE(parse(b.dump(), Kind::receipt));
        a["version"] = b["version"] = 3; EXPECT_TRUE(parse(a.dump(), Kind::intent)); EXPECT_TRUE(parse(b.dump(), Kind::receipt)); EXPECT_TRUE(same_operation(a, b));
        b["version"] = 2; EXPECT_FALSE(same_operation(a, b));
    }
}
}  // namespace
