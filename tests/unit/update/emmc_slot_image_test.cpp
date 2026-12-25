#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "emmc_slot_image.hpp"
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <fcntl.h>
#include <sys/mman.h>

namespace sbk::edge::platform::linux::emmc_image_detail {
namespace {
using namespace update_file_detail;

class ClockFixture final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override { return update::ClockPair{1000, 1000}; }
};

SignedImageDigest signed_hash(std::string_view bytes) {
    SignedImageDigest out{{}, bytes.size()};
    unsigned length{};
    EXPECT_EQ(EVP_Digest(bytes.data(), bytes.size(), out.sha256.data(), &length, EVP_sha256(), nullptr), 1);
    EXPECT_EQ(length, out.sha256.size());
    return out;
}

Fd make_input(std::string_view bytes) {
    Fd content(::memfd_create("emmc-test-source", MFD_CLOEXEC));
    if (content.get() < 0 || ::write(content.get(), bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size())) {
        return Fd{};
    }
    return Fd(::open(("/proc/self/fd/" + std::to_string(content.get())).c_str(), O_RDONLY | O_CLOEXEC));
}

TEST(EmmcSlotImageTest, WritesOnlyTargetExtentAndReadbackMeasuresSignedPrefixAndZeroTail) {
    ClockFixture clock;
    const update::UpdateWindow window{clock, *clock.now(), 30000, 5, {}};
    Guard guard(window, 10000);
    const std::string input(71023, 'b');
    const auto expected = signed_hash(input);
    const auto source = make_input(input);
    ASSERT_GE(source.get(), 0);
    auto sealed = seal_image(source.get(), expected, guard, window);
    ASSERT_GE(sealed.get(), 0);
    EXPECT_LT(::pwrite(sealed.get(), "x", 1, 0), 0);

    constexpr std::size_t base = 4096, capacity = 131072;
    Fd disk(::memfd_create("emmc-test-disk", MFD_CLOEXEC));
    ASSERT_GE(disk.get(), 0);
    const std::string initial(capacity + 2 * base, 'a');
    ASSERT_EQ(::write(disk.get(), initial.data(), initial.size()), static_cast<ssize_t>(initial.size()));
    const Region slot{disk.get(), base, capacity};
    write_image(sealed.get(), expected, slot, guard, window);
    const auto digest = verify_image(expected, slot, guard, window);
    std::string padded = input;
    padded.resize(capacity, '\0');
    EXPECT_EQ(digest, signed_hash(padded).sha256);
    std::string observed(initial.size(), '\0');
    ASSERT_EQ(::pread(disk.get(), observed.data(), observed.size(), 0), static_cast<ssize_t>(observed.size()));
    EXPECT_EQ(observed, initial.substr(0, base) + padded + initial.substr(capacity + base));
    ASSERT_EQ(::pwrite(disk.get(), "x", 1, static_cast<off_t>(base + input.size())), 1);
    EXPECT_THROW((void)verify_image(expected, slot, guard, window), Fault);
    write_image(sealed.get(), expected, slot, guard, window);
    ASSERT_EQ(::pwrite(disk.get(), "x", 1, base), 1);
    EXPECT_THROW((void)verify_image(expected, slot, guard, window), Fault);
}

TEST(EmmcSlotImageTest, RejectsWrongSignedHashAndUnsafeSourceOrRegion) {
    ClockFixture clock;
    const update::UpdateWindow window{clock, *clock.now(), 30000, 5, {}};
    Guard guard(window, 10000);
    const auto source = make_input("a");
    ASSERT_GE(source.get(), 0);
    EXPECT_THROW((void)seal_image(source.get(), signed_hash("b"), guard, window), Fault);
    EXPECT_THROW((void)seal_image(source.get(), signed_hash("aa"), guard, window), Fault);
    const auto sealed = seal_image(source.get(), signed_hash("a"), guard, window);
    Fd disk(::memfd_create("emmc-test-disk", MFD_CLOEXEC));
    ASSERT_GE(disk.get(), 0);
    EXPECT_THROW(write_image(source.get(), signed_hash("a"), {disk.get(), 0, 4096}, guard, window), Fault);
    EXPECT_THROW(write_image(sealed.get(), signed_hash("a"), {disk.get(), 1, 4096}, guard, window), Fault);
    struct stat unchanged{};
    ASSERT_EQ(::fstat(disk.get(), &unchanged), 0);
    EXPECT_EQ(unchanged.st_size, 0);
}

TEST(EmmcSlotImageTest, DurableBootSectorsSupportTwoTrialsAndStableFallback) {
    ClockFixture clock;
    const update::UpdateWindow window{clock, *clock.now(), 30000, 5, {}};
    Guard guard(window, 10000);
    Fd misc(::memfd_create("emmc-test-misc", MFD_CLOEXEC));
    ASSERT_GE(misc.get(), 0);
    ASSERT_EQ(::ftruncate(misc.get(), 4 * 1024 * 1024), 0);
    const auto stable = encode_emmc_boot_record(EmmcBootRecordKind::stable, {EmmcBootSlot::a, 11});
    ASSERT_TRUE(stable);
    const std::array seed{EmmcBootSectorChange{0, *stable}, EmmcBootSectorChange{1, *stable}};
    commit_boot_changes(misc.get(), {}, seed, guard, window);
    const auto original = read_boot_journal(misc.get(), guard, window);
    const auto arm = plan_emmc_trial_arm(original, {EmmcBootSlot::a, false}, EmmcBootSlot::b);
    ASSERT_TRUE(arm);
    commit_boot_changes(misc.get(), original, *arm, guard, window);
    const auto armed_digest = hash_boot_journal(read_boot_journal(misc.get(), guard, window));
    EXPECT_THROW(commit_boot_changes(misc.get(), original, *arm, guard, window), Fault);
    for (const auto index : {2U, 3U}) {
        const auto preimage = read_boot_journal(misc.get(), guard, window);
        const auto current = decode_emmc_boot_journal(preimage);
        ASSERT_TRUE(current);
        EXPECT_EQ(current->remaining_trials, 4U - index);
        EXPECT_FALSE(consumed_arm_digest(preimage, {EmmcBootSlot::a, false}));
        const std::array consumed{EmmcBootSectorChange{index, {}}};
        commit_boot_changes(misc.get(), preimage, consumed, guard, window);
    }
    const auto fallback = read_boot_journal(misc.get(), guard, window);
    EXPECT_EQ(fallback, original);
    const auto state = decode_emmc_boot_journal(fallback);
    ASSERT_TRUE(state);
    EXPECT_TRUE(emmc_boot_selection_matches({EmmcBootSlot::a, false}, *state));
    EXPECT_EQ(consumed_arm_digest(fallback, {EmmcBootSlot::a, false}), armed_digest);
    EXPECT_FALSE(consumed_arm_digest(fallback, {EmmcBootSlot::b, false}));

    commit_boot_changes(misc.get(), fallback, *arm, guard, window);
    const auto armed = read_boot_journal(misc.get(), guard, window);
    const std::array consumed{EmmcBootSectorChange{2U, {}}};
    commit_boot_changes(misc.get(), armed, consumed, guard, window);
    const auto trial = read_boot_journal(misc.get(), guard, window);
    const auto confirm = plan_emmc_trial_confirm(trial, {EmmcBootSlot::b, true});
    ASSERT_TRUE(confirm);
    const std::array change{*confirm};
    commit_boot_changes(misc.get(), trial, change, guard, window);
    const auto confirmed = decode_emmc_boot_journal(read_boot_journal(misc.get(), guard, window));
    ASSERT_TRUE(confirmed);
    EXPECT_EQ(confirmed->stable, (EmmcBootRecord{EmmcBootSlot::b, 12}));
    EXPECT_EQ(confirmed->remaining_trials, 0U);
}

} // namespace
} // namespace sbk::edge::platform::linux::emmc_image_detail
