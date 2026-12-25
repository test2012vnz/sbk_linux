#include <sbk_edge/platform/linux/boot_source.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

namespace sbk::edge::platform::linux {
namespace {
const std::array<std::string, 2> slots{"A", "B"};
std::string seal(std::vector<std::string> entries, std::size_t length = 256) {
    std::string result(4, '\0');
    for (const auto& entry : entries) { result += entry; result.push_back('\0'); }
    result.push_back('\0'); result.resize(length, '\0');
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t i = 4; i < result.size(); ++i) {
        crc ^= static_cast<unsigned char>(result[i]);
        for (unsigned bit = 0; bit < 8; ++bit) { crc = crc & 1U ? (crc >> 1U) ^ 0xedb88320U : crc >> 1U; }
    }
    crc ^= 0xffffffffU;
    for (unsigned i = 0; i < 4; ++i) { result[i] = static_cast<char>((crc >> (i * 8U)) & 0xffU); }
    return result;
}
std::vector<std::string> entries(std::string order = "B A", std::string a = "3", std::string b = "0") {
    return {"BOOT_ORDER=" + order, "BOOT_A_LEFT=" + a, "BOOT_B_LEFT=" + b};
}
NorBootPolicy policy() { return {"0.flash", 128U * 1024U * 1024U, 256U * 1024U, 16U * 1024U, 3, 64U * 1024U * 1024U, {{"slot-a", "A", "SBKLAB-A"}, {"slot-b", "B", "SBKLAB-B"}}}; }
TEST(UBootEnvironmentTest, ReadsWhitelistedOrderAndHexAttempts) {
    auto values = entries("B A", "a"); values.push_back("other=discarded");
    const auto parsed = parse_uboot_environment(seal(values), slots, 16); ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->order, (std::vector<std::string>{"B", "A"}));
    ASSERT_EQ(parsed->attempts.size(), 2U); EXPECT_EQ(parsed->attempts[0], (BootAttempt{"A", 10})); EXPECT_EQ(parsed->attempts[1], (BootAttempt{"B", 0}));
}
TEST(UBootEnvironmentTest, RejectsCorruptionTruncationAndWrongSize) {
    auto bytes = seal(entries()); auto broken = bytes; broken[20] ^= 1;
    for (const auto& value : std::vector<std::string>{broken, bytes.substr(0, bytes.size() - 1), bytes + "0", std::string(262145, '0'), ""}) {
        EXPECT_FALSE(parse_uboot_environment(value, slots, 3));
    }
}
TEST(UBootEnvironmentTest, RejectsDuplicateKeysMalformedRecordsAndTailData) {
    for (const auto& extra : std::vector<std::string>{"BOOT_ORDER=B A", "BOOT_A_LEFT=3", "malformed", "=no-key", std::string(65, 'k') + "=v"}) {
        auto values = entries(); values.push_back(extra); EXPECT_FALSE(parse_uboot_environment(seal(values), slots, 3)) << extra;
    }
    auto values = entries(); values.push_back(std::string("early\0\0tail", 11));
    EXPECT_FALSE(parse_uboot_environment(seal(values), slots, 3));
}
TEST(UBootEnvironmentTest, RejectsUnknownDuplicateAndWhitespaceOrders) {
    for (const auto& order : {"C A", "A A", " B A", "B A ", "B  A"}) {
        EXPECT_FALSE(parse_uboot_environment(seal(entries(order)), slots, 3)) << order;
    }
    auto values = entries(); values.pop_back(); EXPECT_FALSE(parse_uboot_environment(seal(values), slots, 3));
}
TEST(UBootEnvironmentTest, DisabledBootnamesKeepTheirCountersWithoutBeingEnabled) {
    const auto parsed = parse_uboot_environment(seal(entries("A", "2", "3")), slots, 3); ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->order, (std::vector<std::string>{"A"}));
    EXPECT_EQ(parsed->attempts, (std::vector<BootAttempt>{{"A", 2}, {"B", 3}}));
    const std::array<std::string, 2> reversed{"B", "A"};
    const auto other = parse_uboot_environment(seal(entries("A", "2", "3")), reversed, 3); ASSERT_TRUE(other);
    EXPECT_EQ(other->order, parsed->order); EXPECT_EQ(other->attempts[0], (BootAttempt{"B", 3}));
}
TEST(UBootEnvironmentTest, EmptyOrderIsRepresentableButMissingOrderOrCountersIsNot) {
    const auto empty = parse_uboot_environment(seal(entries("", "0", "0")), slots, 3); ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->order.empty()); EXPECT_EQ(empty->attempts.size(), 2U);
    auto missing = entries(); missing.erase(missing.begin()); EXPECT_FALSE(parse_uboot_environment(seal(missing), slots, 3));
    missing = entries(""); missing.pop_back(); EXPECT_FALSE(parse_uboot_environment(seal(missing), slots, 3));
}
TEST(UBootEnvironmentTest, RejectsInvalidOverflowAndOutOfPolicyAttempts) {
    for (const auto& count : {"-1", "+1", "0x1", "4", "100000000", "", " 1"}) {
        EXPECT_FALSE(parse_uboot_environment(seal(entries("B A", count)), slots, 3)) << count;
    }
    EXPECT_FALSE(parse_uboot_environment(seal(entries()), slots, 0));
    EXPECT_FALSE(parse_uboot_environment(seal(entries()), slots, 256));
}
TEST(UBootEnvironmentTest, RejectsInvalidSlotSetAndTooManyEntries) {
    for (const auto& ids : std::vector<std::vector<std::string>>{{}, {"A", "A"}, {"a", "B"}, {"../A", "B"}}) {
        EXPECT_FALSE(parse_uboot_environment(seal(entries()), ids, 3));
    }
    auto values = entries(); for (unsigned i = 0; i < 510; ++i) { values.push_back("k" + std::to_string(i) + "=x"); }
    EXPECT_FALSE(parse_uboot_environment(seal(values, 16384), slots, 3));
}
TEST(NorBootPolicyTest, RequiresAlignedBoundedUniqueTopology) {
    const auto baseline = policy(); ASSERT_TRUE(valid_nor_boot_policy(baseline));
    for (unsigned fault = 0; fault < 13; ++fault) {
        auto wrong = baseline;
        switch (fault) {
        case 0: wrong.erase_bytes = 0; break;
        case 1: wrong.environment_bytes = 16385; break;
        case 2: ++wrong.environment_offset; break;
        case 3: wrong.environment_offset = wrong.mtd_bytes; break;
        case 4: ++wrong.mtd_bytes; break;
        case 5: wrong.slots[1].id = "slot-a"; break;
        case 6: wrong.slots[1].serial = wrong.slots[0].serial; break;
        case 7: wrong.mtd_name = "../mtd0"; break;
        case 8: wrong.slots.clear(); break;
        case 9: wrong.maximum_attempts = 256; break;
        case 10: wrong.slots[1].bootname = "A"; break;
        case 11: wrong.slots[1].id = "A"; break;
        case 12: wrong.slots[1].bootname = "slot-b"; break;
        }
        EXPECT_FALSE(valid_nor_boot_policy(wrong)) << fault;
    }
}

EmmcBootPolicy horus_policy() {
    return {{3, 0x8000, 0x2000}, {{{"slot-a", {4, 0xa000, 0xc000}, {5, 0x16000, 0x10000}},
        {"slot-b", {6, 0x26000, 0xc000}, {7, 0x32000, 0x10000}}}}};
}

TEST(EmmcBootPolicyTest, RejectsOverlapsDuplicatePartitionsAndJournalOutsideMisc) {
    const auto base = horus_policy();
    ASSERT_TRUE(valid_emmc_boot_policy(base));
    auto policy = base;
    --policy.slots[1].rootfs.start_sector;
    EXPECT_FALSE(valid_emmc_boot_policy(policy));
    policy = base;
    policy.slots[1].fit.number = policy.misc.number;
    EXPECT_FALSE(valid_emmc_boot_policy(policy));
    policy = base;
    policy.slots[1].id = policy.slots[0].id;
    EXPECT_FALSE(valid_emmc_boot_policy(policy));
    policy = base;
    policy.misc.sectors = emmc_boot_record_count * emmc_boot_record_spacing / emmc_boot_sector_bytes;
    EXPECT_FALSE(valid_emmc_boot_policy(policy));
}

TEST(EmmcBootJournalTest, MatchesExistingHorusSeedAndRejectsNoncanonicalRecords) {
    const auto stable = encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::a, 1});
    ASSERT_TRUE(stable);
    const auto expected = seal({"sbk_kind=stable", "sbk_slot=A", "sbk_seq=1"}, emmc_boot_sector_bytes);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(stable->data()), stable->size()), expected);
    EXPECT_FALSE(encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::a, 0}));
    EXPECT_FALSE(encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::a, emmc_boot_max_generation + 1}));
    EXPECT_FALSE(decode_emmc_boot_record(EmmcBootRecordKind::trial, *stable));
    auto torn = *stable;
    torn.back() ^= std::byte{1};
    EXPECT_FALSE(decode_emmc_boot_record(EmmcBootRecordKind::stable, torn));
}

TEST(EmmcBootJournalTest, FencesAmbiguityAndCountsOnlyCurrentGenerationTickets) {
    constexpr EmmcBootRecord a{EmmcBootSlot::a, 19};
    constexpr EmmcBootRecord b{EmmcBootSlot::b, 19};
    const auto stable = encode_emmc_boot_record(EmmcBootRecordKind::stable, a).value();
    const auto ticket = encode_emmc_boot_record(EmmcBootRecordKind::trial, b).value();
    EmmcBootJournal journal{stable, stable, ticket, ticket};
    const EmmcBootSelection trial{EmmcBootSlot::b, true};
    const EmmcBootSelection fallback{EmmcBootSlot::a, false};
    auto state = decode_emmc_boot_journal(journal);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->remaining_trials, 2U);
    EXPECT_FALSE(emmc_boot_selection_matches(trial, *state));
    journal[2] = {};
    state = decode_emmc_boot_journal(journal);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->remaining_trials, 1U);
    EXPECT_TRUE(emmc_boot_selection_matches(trial, *state));
    journal[3] = {};
    state = decode_emmc_boot_journal(journal);
    ASSERT_TRUE(state);
    EXPECT_TRUE(emmc_boot_selection_matches(fallback, *state));
    journal[1] = encode_emmc_boot_record(EmmcBootRecordKind::stable, b).value();
    EXPECT_FALSE(decode_emmc_boot_journal(journal));
    journal[1] = encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::b, 20}).value();
    journal[3] = ticket;
    state = decode_emmc_boot_journal(journal);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->stable_record, 1U);
    EXPECT_EQ(state->remaining_trials, 0U);
    EXPECT_FALSE(emmc_boot_selection_matches(fallback, *state));
}

TEST(EmmcBootSelectionTest, RequiresSingleSlotAndTrialFromKernel) {
    EXPECT_EQ(parse_emmc_boot_selection("root=PARTUUID=abcd sbk.slot=B sbk.trial=1\n"),
        (EmmcBootSelection{EmmcBootSlot::b, true}));
    for (const auto* line : {"sbk.slot=A", "sbk.trial=0", "sbk.slot=B sbk.trial=",
         "sbk.slot=A sbk.trial=0 sbk.slot=B", "sbk.slot=A sbk.trial=0 sbk.trial=0"}) {
        EXPECT_FALSE(parse_emmc_boot_selection(line)) << line;
    }
}

TEST(EmmcBootJournalTest, PlansOnlyBootTicketAndAlternateStableSectorChanges) {
    constexpr EmmcBootSelection stable_a{EmmcBootSlot::a, false};
    constexpr EmmcBootSelection trial_b{EmmcBootSlot::b, true};
    const auto old = encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::a, 1}).value();
    EmmcBootJournal journal{old, old, {}, {}};
    EXPECT_FALSE(plan_emmc_trial_arm(journal, stable_a, EmmcBootSlot::a));
    EXPECT_FALSE(plan_emmc_trial_arm(journal, trial_b, EmmcBootSlot::a));
    const auto arm = plan_emmc_trial_arm(journal, stable_a, EmmcBootSlot::b);
    ASSERT_TRUE(arm);
    ASSERT_EQ((*arm)[0].index, 2U);
    ASSERT_EQ((*arm)[1].index, 3U);
    journal[(*arm)[0].index] = (*arm)[0].value;
    EXPECT_FALSE(plan_emmc_trial_arm(journal, stable_a, EmmcBootSlot::b));
    journal[(*arm)[1].index] = (*arm)[1].value;
    EXPECT_FALSE(plan_emmc_trial_confirm(journal, trial_b));
    journal[2] = {};
    EXPECT_FALSE(plan_emmc_trial_confirm(journal, stable_a));
    const auto confirm = plan_emmc_trial_confirm(journal, trial_b);
    ASSERT_TRUE(confirm);
    ASSERT_EQ(confirm->index, 1U);
    auto torn = confirm->value;
    torn.back() ^= std::byte{1};
    journal[confirm->index] = torn;
    ASSERT_EQ(decode_emmc_boot_journal(journal)->stable.slot, EmmcBootSlot::a);
    journal[confirm->index] = confirm->value;
    const auto state = decode_emmc_boot_journal(journal);
    ASSERT_TRUE(state);
    EXPECT_EQ(journal[0], old);
    EXPECT_EQ(state->stable, (EmmcBootRecord{EmmcBootSlot::b, 2}));
    EXPECT_EQ(state->remaining_trials, 0U);
    EXPECT_FALSE(plan_emmc_trial_confirm(journal, trial_b));
    journal[0] = encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::b, emmc_boot_max_generation}).value();
    EXPECT_FALSE(plan_emmc_trial_arm(journal, {EmmcBootSlot::b, false}, EmmcBootSlot::a));
}

class NativeClock final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override {
        const auto host = LinuxHostClock{}.sample(); if (!host) { return {}; }
        return update::ClockPair{(host->monotonic_before_ns + (host->monotonic_after_ns - host->monotonic_before_ns) / 2) / 1'000'000, host->boottime_ns / 1'000'000};
    }
};
TEST(NorBootCaptureTest, CancelledWindowCannotReachADevice) {
    NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now); std::stop_source stop; stop.request_stop();
    const auto result = capture_linux_nor_boot(policy(), {clock, *now, now->monotonic_ms + 500, 5, stop.get_token()});
    EXPECT_EQ(result.error, ReleaseFilesError::window_closed); EXPECT_FALSE(result.boot);
}
TEST(EmmcBootCaptureTest, CancelledWindowCannotReachADevice) {
    NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now); std::stop_source stop; stop.request_stop();
    const auto result = capture_linux_emmc_boot(horus_policy(), {clock, *now, now->monotonic_ms + 500, 5, stop.get_token()});
    EXPECT_EQ(result.error, ReleaseFilesError::window_closed);
    EXPECT_FALSE(result.boot);
}
TEST(NorBootCaptureTest, MissingKernelMTDDoesNotBecomeARegularFileModel) {
    NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now); auto value = policy(); value.mtd_name = "sbk_missing_nor_device";
    const auto result = capture_linux_nor_boot(value, {clock, *now, now->monotonic_ms + 500, 5, {}});
    EXPECT_NE(result.error, ReleaseFilesError::none); EXPECT_FALSE(result.boot);
}
}  // namespace
}  // namespace sbk::edge::platform::linux
