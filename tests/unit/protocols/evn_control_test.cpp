#include <sbk_edge/control/grid_limit_owner.hpp>
#include <sbk_edge/modbus/evn_read_tcp.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <chrono>

namespace sbk::edge {
namespace {
using namespace std::chrono_literals;
using namespace control;
using modbus::EvnControlSession;
using modbus::EvnPreparedWrite;
using modbus::EvnUnitRoutes;
using northbound::GridLimitUnit;

constexpr EvnUnitRoutes routes{101, 102};
constexpr EvnControlSession::TimePoint initial{10s};
constexpr std::uint64_t capacity = 40000;
constexpr CommandTarget target{{{{2}}, 1, 1, 1}, 1};
constexpr CommandLease lease{target, CommandSource::modbus, 1};
constexpr GridLimitContext context{true, capacity, PowerPermission{-25000, 25000}};
constexpr GridLimitState configured{1, -5000, true};
constexpr auto priorities = CommandPriorities{5, 5, 4, 3, 3, 2, 1};

auto word(std::uint8_t unit, std::uint8_t function, std::uint8_t address, std::uint16_t value) {
    return std::array<std::uint8_t, 12>{0x12, 0x34, 0, 0, 0, 6, unit, function, 0, address,
        static_cast<std::uint8_t>(value >> 8U), static_cast<std::uint8_t>(value)};
}

auto pair(std::uint8_t unit, std::uint8_t address, float value) {
    const auto bits = std::bit_cast<std::uint32_t>(value);
    return std::array<std::uint8_t, 17>{0x12, 0x34, 0, 0, 0, 11, unit, 16, 0, address, 0, 2, 4,
        static_cast<std::uint8_t>(bits >> 24U), static_cast<std::uint8_t>(bits >> 16U),
        static_cast<std::uint8_t>(bits >> 8U), static_cast<std::uint8_t>(bits)};
}

GridLimitChange change(const EvnPreparedWrite& prepared) {
    if (!prepared.command) { ADD_FAILURE() << "Expected EVN command"; return {}; }
    const auto& item = *prepared.command;
    return {item.target_import_w, item.enable, item.requires_enabled, item.percentage_basis_w};
}

TEST(EvnControl, MapsEveryProfileAndKeepsAbcdTransactionEcho) {
    EvnControlSession session;
    auto input = pair(101, 13, 12.5F);
    const auto legacy = session.prepare(input, routes, capacity, initial);
    ASSERT_TRUE(legacy.command);
    EXPECT_EQ(legacy.command->target_import_w, -5000);
    EXPECT_EQ(legacy.command->percentage_basis_w, capacity);
    EXPECT_FALSE(legacy.command->requires_enabled);
    input[6] = 102;
    const auto evn2026 = session.prepare(input, routes, capacity, initial);
    ASSERT_TRUE(evn2026.command);
    EXPECT_EQ(evn2026.command->target_import_w, -12500);
    EXPECT_TRUE(evn2026.command->requires_enabled);
    EXPECT_FALSE(evn2026.command->percentage_basis_w);
    constexpr std::array<std::uint8_t, 12> expected{0x12, 0x34, 0, 0, 0, 6, 102, 16, 0, 13, 0, 2};
    EXPECT_EQ(evn2026.reply.size, expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) { EXPECT_EQ(evn2026.reply.bytes[i], expected[i]); }
    EXPECT_EQ(change(session.prepare(pair(102, 15, -25.0F), routes, capacity, initial)).target_import_w, 10000);
    EXPECT_EQ(change(session.prepare(pair(101, 15, -12.5F), routes, capacity, initial)).target_import_w, 12500);
}

TEST(EvnControl, SplitWordsAreLocalExpireAndClearOnProfileOrOtherWrite) {
    EvnControlSession a, b;
    const auto high = word(102, 6, 13, 0x4148);
    const auto low = word(102, 6, 14, 0);
    const auto stage = a.prepare(high, routes, capacity, initial);
    EXPECT_EQ(stage.reply.size, 12U);
    EXPECT_FALSE(stage.command);
    EXPECT_EQ(b.prepare(low, routes, capacity, initial + 1ms).reply.bytes[8], 3U);
    (void)a.prepare(word(102, 4, 1, 1), routes, capacity, initial + 1s);
    EXPECT_EQ(change(a.prepare(low, routes, capacity, initial + 4999ms)).target_import_w, -12500);
    EXPECT_EQ(a.prepare(low, routes, capacity, initial + 5s).reply.bytes[8], 3U);
    (void)a.prepare(high, routes, capacity, initial);
    EXPECT_EQ(a.prepare(low, routes, capacity, initial + 5s).reply.bytes[8], 3U);
    (void)a.prepare(high, routes, capacity, initial);
    EXPECT_EQ(a.prepare(low, {102, 101}, capacity, initial + 1s).reply.bytes[8], 3U);
    (void)a.prepare(high, routes, capacity, initial);
    (void)a.prepare(word(102, 5, 11, 0), routes, capacity, initial + 1s);
    EXPECT_EQ(a.prepare(low, routes, capacity, initial + 2s).reply.bytes[8], 3U);
    (void)a.prepare(high, routes, capacity, initial);
    a.reset();
    EXPECT_EQ(a.prepare(low, routes, capacity, initial + 1s).reply.bytes[8], 3U);
}

TEST(EvnControl, RejectsInvalidTargetsAndContracts) {
    EvnControlSession session;
    auto malformed = pair(102, 13, 1.0F);
    malformed[12] = 3;
    EXPECT_EQ(session.prepare(malformed, routes, capacity, initial).reply.bytes[8], 3U);
    EXPECT_EQ(session.prepare(pair(102, 17, 1.0F), routes, capacity, initial).reply.bytes[8], 2U);
    EXPECT_EQ(session.prepare(pair(102, 13, std::bit_cast<float>(0x7fc00000U)), routes, capacity, initial).reply.bytes[8], 3U);
    EXPECT_EQ(session.prepare(pair(102, 13, 1000000.5F), routes, capacity, initial).reply.bytes[8], 3U);
    EXPECT_EQ(session.prepare(pair(102, 15, 0.0F), routes, {}, initial).reply.bytes[8], 3U);
    EXPECT_EQ(session.prepare(pair(101, 13, 100.5F), routes, capacity, initial).reply.bytes[8], 3U);
    EXPECT_EQ(session.prepare(word(102, 5, 11, 0x0100), routes, capacity, initial).reply.bytes[8], 3U);
    EXPECT_EQ(session.prepare(word(102, 5, 12, 0xff00), routes, capacity, initial).reply.bytes[8], 2U);
    EXPECT_EQ(northbound::canonical_grid_import_w({GridLimitUnit::kw, 1000000.0F}, {}), -1000000000);
    EXPECT_EQ(northbound::canonical_grid_import_w({GridLimitUnit::percent, -100.0F}, 1000000000), 1000000000);
    EXPECT_FALSE(northbound::canonical_grid_import_w({GridLimitUnit::percent, 100.0F}, 1000000001));
}

TEST(EvnControl, ReadsCommittedControlAndProfileDependentUnits) {
    const modbus::EvnControlView state{-12500, false, 50000};
    const auto request = word(102, 3, 13, 4);
    const auto new_view = modbus::read_evn_tcp_adu(request, routes, nullptr, &state);
    EXPECT_EQ(new_view.size, 17U);
    EXPECT_EQ(new_view.bytes[9], 0x41U);
    EXPECT_EQ(new_view.bytes[10], 0x48U);
    EXPECT_EQ(new_view.bytes[13], 0x41U);
    EXPECT_EQ(new_view.bytes[14], 0xc8U);
    const auto legacy_view = modbus::read_evn_tcp_adu(word(101, 3, 13, 4), routes, nullptr, &state);
    EXPECT_EQ(legacy_view.bytes[9], 0x41U);
    EXPECT_EQ(legacy_view.bytes[10], 0xc8U);
    EXPECT_EQ(legacy_view.bytes[13], 0x41U);
    EXPECT_EQ(legacy_view.bytes[14], 0x48U);
    EXPECT_EQ(modbus::read_evn_tcp_adu(word(102, 1, 11, 2), routes, nullptr, &state).bytes[9], 0U);
    EXPECT_EQ(modbus::read_evn_tcp_adu(request, routes, nullptr).bytes[8], 1U);
}

TEST(GridLimitOwner, SeparatesAcceptClaimCommitAndPreservesTheDisabledTarget) {
    GridLimitOwner owner(target, 1s, priorities, configured);
    EvnControlSession session;
    ASSERT_TRUE(owner.activate(lease));
    const auto disable = change(session.prepare(word(102, 5, 11, 0), routes, capacity, initial));
    ASSERT_EQ(owner.submit(lease, 1, disable, initial + 1s, initial, context), CommandAdmission::accepted);
    EXPECT_EQ(owner.state(), configured);
    const auto claimed = owner.claim(initial + 1ms, context);
    ASSERT_TRUE(claimed);
    EXPECT_EQ(owner.state(), configured);
    EXPECT_EQ(owner.commit(*claimed, initial + 2ms, context), DispatchCompletion::current);
    EXPECT_EQ(owner.state().stored_import_w, -5000);
    EXPECT_EQ(owner.state().effective_import_w(), 0);

    const auto modern = change(session.prepare(pair(102, 13, 12.5F), routes, capacity, initial + 3ms));
    EXPECT_EQ(owner.submit(lease, 2, modern, initial + 1s, initial + 3ms, context), CommandAdmission::protection_denied);
    const auto legacy = change(session.prepare(pair(101, 15, 12.5F), routes, capacity, initial + 4ms));
    ASSERT_EQ(owner.submit(lease, 3, legacy, initial + 1s, initial + 4ms, context), CommandAdmission::accepted);
    const auto update = owner.claim(initial + 5ms, context);
    ASSERT_TRUE(update);
    EXPECT_EQ(owner.commit(*update, initial + 6ms, context), DispatchCompletion::current);
    EXPECT_EQ(owner.state().stored_import_w, -12500);
    EXPECT_EQ(owner.state().effective_import_w(), 0);
    const auto enable = change(session.prepare(word(102, 5, 11, 0xff00), routes, capacity, initial + 7ms));
    ASSERT_EQ(owner.submit(lease, 4, enable, initial + 1s, initial + 7ms, context), CommandAdmission::accepted);
    const auto active = owner.claim(initial + 8ms, context);
    ASSERT_TRUE(active);
    EXPECT_EQ(owner.commit(*active, initial + 9ms, context), DispatchCompletion::current);
    EXPECT_EQ(owner.state().effective_import_w(), -12500);
}

TEST(GridLimitOwner, DropsRetiredExpiredAndChangedBasisOperations) {
    GridLimitOwner owner(target, 1s, priorities, configured);
    ASSERT_TRUE(owner.activate(lease));
    constexpr GridLimitChange request{-10000, {}, true, capacity};
    constexpr GridLimitContext resized{true, capacity + 1000, PowerPermission{-25000, 25000}};
    ASSERT_EQ(owner.submit(lease, 1, request, initial + 10ms, initial, context), CommandAdmission::accepted);
    EXPECT_FALSE(owner.claim(initial + 10ms, context));
    ASSERT_EQ(owner.submit(lease, 2, request, initial + 1s, initial + 10ms, context), CommandAdmission::accepted);
    EXPECT_FALSE(owner.claim(initial + 11ms, resized));
    ASSERT_EQ(owner.submit(lease, 3, request, initial + 1s, initial + 12ms, context), CommandAdmission::accepted);
    const auto first = owner.claim(initial + 13ms, context);
    ASSERT_TRUE(first);
    EXPECT_EQ(owner.commit(*first, initial + 14ms, resized), DispatchCompletion::retired);
    ASSERT_EQ(owner.submit(lease, 4, request, initial + 1s, initial + 15ms, context), CommandAdmission::accepted);
    const auto second = owner.claim(initial + 16ms, context);
    ASSERT_TRUE(second);
    ASSERT_TRUE(owner.revoke(lease));
    EXPECT_EQ(owner.commit(*second, initial + 17ms, context), DispatchCompletion::retired);
    EXPECT_EQ(owner.state(), configured);
    EXPECT_EQ(owner.submit(lease, 5, request, initial + 1s, initial + 18ms, context), CommandAdmission::lease_inactive);
}
}  // namespace
}  // namespace sbk::edge
