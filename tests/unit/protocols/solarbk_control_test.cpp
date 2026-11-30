#include <sbk_edge/modbus/solarbk_control.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>

namespace sbk::edge::modbus {
namespace {

using namespace std::chrono_literals;
using namespace sbk::edge::control;
using Action = SitePolicyAction;
using Mode = SitePolicyMode;
using Status = SolarBkWriteStatus;

constexpr CommandTarget target{{{{1}}, 1, 1, 1}, 1};
constexpr CommandLease writer{target, CommandSource::modbus, 1};
constexpr CommandLease alternate{target, CommandSource::iec104, 1};
constexpr SitePolicyContext safety{{true, 40000, PowerPermission{-25000, 25000}},
    33000, PowerPermission{-1000, 1200}};
constexpr CommandArbiter::TimePoint start{1s};
constexpr std::array<std::uint16_t, 4> pair{26000, 0, 0xFE0C, 0xFFFF};

SolarBkControlView view(const SitePowerPolicy& policy) noexcept { return {policy, true, true, true, true, false}; }

class SolarBkSiteOwner : public testing::Test {
protected:
    SitePolicyOwner owner{target, 1s, {5, 5, 4, 3, 3, 2, 1}, {1, -5000, true}};

    void SetUp() override { ASSERT_TRUE(owner.activate(writer)); }

    void commit_at(SiteChange change, CommandArbiter::TimePoint at) {
        ASSERT_EQ(owner.submit(writer, owner.state().grid.revision, change, at + 700ms, at, safety), CommandAdmission::accepted);
        const auto dispatch = owner.claim(at + 1ms, safety);
        ASSERT_TRUE(dispatch);
        ASSERT_EQ(owner.commit(*dispatch, at + 2ms, safety), DispatchCompletion::current);
    }

    SitePolicyChange change(Action action, std::uint32_t pv = 0, std::int32_t pcs = 0) const noexcept {
        return {owner.state().grid.revision, action, pv, pcs};
    }
};

TEST(SolarBkControl, HoldingMapHolesAndModeGolden) {
    SitePowerPolicy policy{{7, -12345, true}, Mode::evn_export_limit, 70000, 25750, {}};
    std::array<std::uint16_t, 7> words{};
    ASSERT_TRUE(read_solarbk_holding_registers(view(policy), 0, words));
    EXPECT_EQ(words, (std::array<std::uint16_t, 7>{1, 0, 4, 4464, 1, 25, 0}));
    const auto saved = words;
    EXPECT_FALSE(read_solarbk_holding_registers(view(policy), 1, words));
    EXPECT_FALSE(read_solarbk_holding_registers(view(policy), 7, std::span(words).first(1)));
    EXPECT_FALSE(read_solarbk_holding_registers(view(policy), 19, std::span(words).first(2)));
    EXPECT_FALSE(read_solarbk_holding_registers({policy}, 16, std::span(words).first(4)));
    EXPECT_EQ(words, saved);
    ASSERT_TRUE(read_solarbk_holding_registers({policy, true, false, true, true, true}, 20, std::span(words).first(1)));
    EXPECT_EQ(words.front(), 1);

    policy.mode = Mode::fixed_watts;
    policy.fixed_pv_w = 0;
    ASSERT_TRUE(read_solarbk_holding_registers(view(policy), 0, words));
    EXPECT_EQ(words, (std::array<std::uint16_t, 7>{0, 1, 1, 0, 0, 25, 0}));
}

TEST(SolarBkControl, ModeAndQuantityPreserveAsterScaling) {
    SitePowerPolicy policy{{2, -5432, true}, Mode::evn_export_limit, 70000, 32000, {}};
    const auto check = [&](std::uint16_t at, std::span<const std::uint16_t> words, Action action, std::uint32_t value) {
        const auto result = decode_solarbk_holding_write(view(policy), at, words);
        ASSERT_EQ(result.status, Status::ok);
        ASSERT_TRUE(result.change);
        EXPECT_EQ(result.change->expected_revision, 2U);
        EXPECT_EQ(result.change->action, action);
        EXPECT_EQ(result.change->pv_w_or_percent_milli, value);
    };
    constexpr std::array<std::uint16_t, 1> one{1}, four{4}, five{5}, over_percent{101}, zero{0};
    constexpr std::array<std::uint16_t, 2> fixed_words{4464, 1}, over_power{0xffff, 0xffff};
    constexpr std::array<std::uint16_t, 4> percent_tuple{1, 0, 0, 25};
    check(0, one, Action::no_limit, 0);
    check(1, one, Action::fixed_watts, 0);
    check(2, one, Action::fixed_watts, 70000);
    check(2, four, Action::export_limit, 5432);
    check(2, percent_tuple, Action::percent, 25000);
    check(3, fixed_words, Action::fixed_watts, 70000);
    check(5, five, Action::percent, 5000);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 0, zero).status, Status::illegal_value);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 2, five).status, Status::illegal_value);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 3, over_power).status, Status::illegal_value);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 3, one).status, Status::illegal_address);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 5, over_percent).status, Status::illegal_value);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 20, one).status, Status::illegal_address);
}

TEST(SolarBkControl, PairAndSplitFeatureGatesRejectAbsentAndInvalidTargets) {
    SitePowerPolicy policy{{1, 0, false}, Mode::no_limit, 0, 0, {}};
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 16, pair).status, Status::unavailable);
    policy.mode = Mode::external_slave;
    const auto decoded = decode_solarbk_holding_write(view(policy), 16, pair);
    ASSERT_EQ(decoded.status, Status::ok);
    ASSERT_TRUE(decoded.change);
    EXPECT_EQ(decoded.change->action, Action::external_pair);
    EXPECT_EQ(decoded.change->pv_w_or_percent_milli, 26000U);
    EXPECT_EQ(decoded.change->pcs_w, -500);
    EXPECT_EQ(decode_solarbk_holding_write({policy, true, true, true, false}, 16, pair).status, Status::illegal_value);
    EXPECT_EQ(decode_solarbk_holding_write({policy, true, false, true, true}, 16, std::span(pair).first(2)).status,
        Status::illegal_address);
    constexpr std::array<std::uint16_t, 4> int_min_pcs{0, 0, 0, 0x8000};
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 16, int_min_pcs).status, Status::illegal_value);
    EXPECT_EQ(decode_solarbk_holding_write(view(policy), 17, std::span(pair).first(2)).status, Status::illegal_address);
}

TEST_F(SolarBkSiteOwner, PublishesOneAtomicPairAtCommitAndExpiresAt180Seconds) {
    commit_at(change(Action::external_slave), start);
    const auto sent = start + 100ms;
    const auto command = change(Action::external_pair, 26000, -500);
    ASSERT_EQ(owner.submit(writer, 2, command, sent + 700ms, sent, safety), CommandAdmission::accepted);
    std::array<std::uint16_t, 4> result;
    ASSERT_TRUE(read_solarbk_holding_registers(view(owner.state()), 16, result));
    EXPECT_EQ(result, (std::array<std::uint16_t, 4>{}));
    const auto dispatch = owner.claim(sent + 1ms, safety);
    ASSERT_TRUE(dispatch);
    EXPECT_FALSE(owner.state().external);
    ASSERT_EQ(owner.commit(*dispatch, sent + 2ms, safety), DispatchCompletion::current);
    EXPECT_EQ(owner.state().external->deadline, sent + 180s);
    ASSERT_TRUE(read_solarbk_holding_registers(view(owner.state()), 16, result));
    EXPECT_EQ(result, pair);
    EXPECT_FALSE(owner.refresh(sent + 180s - 1ns, safety));
    EXPECT_TRUE(owner.refresh(sent + 180s, safety));
    EXPECT_FALSE(owner.state().external);
    EXPECT_EQ(owner.state().mode, Mode::external_slave);
    ASSERT_TRUE(read_solarbk_holding_registers(view(owner.state()), 16, result));
    EXPECT_EQ(result, (std::array<std::uint16_t, 4>{}));
}

TEST_F(SolarBkSiteOwner, SplitStartsUnconstrainedAndKeepsTheOtherChannel) {
    commit_at(change(Action::external_slave), start);
    commit_at(change(Action::external_pcs, 0, -500), start + 10ms);
    ASSERT_TRUE(owner.state().external);
    EXPECT_FALSE(owner.state().external->pv_ceiling_w);
    std::array<std::uint16_t, 4> words;
    ASSERT_TRUE(read_solarbk_holding_registers(view(owner.state()), 16, words));
    EXPECT_EQ(words, (std::array<std::uint16_t, 4>{0xCA00, 0x3B9A, 0xFE0C, 0xFFFF}));
    EXPECT_EQ(decode_solarbk_holding_write(view(owner.state()), 3, std::span(pair).first(2)).status, Status::unavailable);
    commit_at(change(Action::external_pv, 26000), start + 20ms);
    ASSERT_TRUE(read_solarbk_holding_registers(view(owner.state()), 16, words));
    EXPECT_EQ(words, pair);
    ASSERT_TRUE(owner.revoke(writer));
    EXPECT_FALSE(owner.state().external);
    ASSERT_TRUE(owner.activate({target, CommandSource::modbus, 2}));
    EXPECT_FALSE(owner.state().external);
}

TEST_F(SolarBkSiteOwner, RejectsCompetingGridLeaseAndRevalidatesBothChannels) {
    commit_at(change(Action::external_slave), start);
    commit_at(change(Action::external_pair, 26000, -500), start + 10ms);
    ASSERT_TRUE(owner.activate(alternate));
    EXPECT_EQ(owner.submit(alternate, 1, GridLimitChange{-5000, {}, false, {}}, start + 900ms, start + 100ms, safety),
        CommandAdmission::priority_conflict);
    const auto updated = change(Action::external_pair, 22000, -700);
    ASSERT_EQ(owner.submit(writer, 3, updated, start + 900ms, start + 100ms, safety), CommandAdmission::accepted);
    const auto dispatch = owner.claim(start + 101ms, safety);
    ASSERT_TRUE(dispatch);
    auto restricted = safety;
    restricted.pcs_permission = PowerPermission{-600, 1000};
    EXPECT_EQ(owner.commit(*dispatch, start + 102ms, restricted), DispatchCompletion::retired);
    ASSERT_TRUE(owner.state().external);
    EXPECT_EQ(owner.state().external->pv_ceiling_w, 26000U);
    EXPECT_EQ(owner.state().external->pcs_target_w, -500);

    EXPECT_TRUE(owner.refresh(start + 103ms, {}));
    EXPECT_FALSE(owner.state().external);
    EXPECT_FALSE(owner.claim(start + 104ms, safety));
}

TEST_F(SolarBkSiteOwner, SnapshotLossRetiresWaitingCommandAndRebindDropsOldLease) {
    commit_at(change(Action::external_slave), start);
    ASSERT_EQ(owner.submit(writer, 2, change(Action::external_pair, 25000, 700), start + 700ms,
        start + 20ms, safety), CommandAdmission::accepted);
    (void)owner.refresh(start + 21ms, {});
    EXPECT_FALSE(owner.claim(start + 22ms, safety));
    EXPECT_FALSE(owner.state().external);
    auto after_reboot = target;
    ++after_reboot.authority_generation;
    ASSERT_TRUE(owner.replace_target(after_reboot));
    EXPECT_EQ(owner.submit(writer, 3, change(Action::external_pair, 25000, 700), start + 700ms,
        start + 23ms, safety), CommandAdmission::lease_inactive);
}

}  // namespace
}  // namespace sbk::edge::modbus
