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

TEST(NorGuardRecord, CachedValidationKeepsKindAndExactBytesInTheKey) {
    detail::RecordParser parser;
    const auto bytes = intent().dump();
    ASSERT_TRUE(parser.parse(bytes, Kind::intent));
    EXPECT_FALSE(parser.parse(bytes, Kind::receipt));
    auto changed = intent(); changed["version"] = 9;
    EXPECT_FALSE(parser.parse(changed.dump(), Kind::intent));
    EXPECT_FALSE(parser.parse("{\"version\":2," + bytes.substr(1), Kind::intent));
    EXPECT_EQ(parser.size(), 1U);
    EXPECT_TRUE(parser.parse(bytes, Kind::intent));
}

TEST(NorGuardRecord, CachedValidationReturnsAnIndependentValueToEveryCaller) {
    detail::RecordParser parser;
    const auto bytes = intent().dump();
    auto first = parser.parse(bytes, Kind::intent); ASSERT_TRUE(first);
    first->erase("operation");
    const auto next = parser.parse(bytes, Kind::intent); ASSERT_TRUE(next);
    EXPECT_EQ(*next, intent());
    EXPECT_EQ(parser.size(), 1U);
}

TEST(NorGuardRecord, RejectsLiteralNulAndHiddenSuffixBeforeMemoizingARecord) {
    for (const auto kind : {Kind::intent, Kind::receipt}) {
        detail::RecordParser parser;
        const auto bytes = (kind == Kind::intent ? intent() : receipt()).dump();
        ASSERT_TRUE(parser.parse(bytes, kind));
        for (const auto* suffix : {"", "ignored", "{}"}) {
            auto invalid = bytes; invalid += '\0'; invalid += suffix;
            EXPECT_FALSE(detail::parse_uncached(invalid, kind));
            EXPECT_FALSE(parser.parse(invalid, kind));
            EXPECT_FALSE(parse(invalid, kind));
            EXPECT_EQ(parser.size(), 1U);
        }
        EXPECT_TRUE(parser.parse(bytes, kind));
    }
}

TEST(NorGuardRecord, RejectedRecordsAndUnknownKindsDoNotOccupyTheCache) {
    detail::RecordParser parser;
    for (int index = 0; index < 300; ++index) {
        auto invalid = intent(); invalid["version"] = index + 6;
        EXPECT_FALSE(parser.parse(invalid.dump(), Kind::intent));
    }
    EXPECT_FALSE(parser.parse(receipt().dump(), static_cast<Kind>(255)));
    EXPECT_EQ(parser.size(), 0U);
    EXPECT_EQ(parser.retained_bytes(), 0U);
}

TEST(NorGuardRecord, CacheEvictsWithinTheEntryAndLogicalByteLimits) {
    detail::RecordParser parser;
    constexpr char digits[] = "0123456789abcdef";
    for (std::size_t index = 0; index < detail::RecordParser::max_entries + 16U; ++index) {
        auto value = intent();
        value["operation"] = std::string(30, '1') + digits[index / 16U] + digits[index % 16U];
        auto bytes = value.dump(); bytes.resize(detail::RecordParser::max_bytes, ' ');
        ASSERT_TRUE(parser.parse(bytes, Kind::intent));
    }
    EXPECT_EQ(parser.size(), detail::RecordParser::max_entries);
    EXPECT_EQ(parser.retained_bytes(), detail::RecordParser::max_entries * detail::RecordParser::max_bytes);
    EXPECT_FALSE(parser.parse(std::string(detail::RecordParser::max_bytes + 1U, ' '), Kind::intent));
    EXPECT_TRUE(parser.parse(intent().dump(), Kind::intent));
    EXPECT_EQ(parser.size(), detail::RecordParser::max_entries);
    EXPECT_LE(parser.retained_bytes(), detail::RecordParser::max_entries * detail::RecordParser::max_bytes);
}
}  // namespace
