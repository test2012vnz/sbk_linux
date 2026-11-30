#include <sbk_edge/iec104/evn_control.hpp>

#include <cs101_information_objects.h>
#include <gtest/gtest.h>

#include <chrono>
#include <limits>
#include <memory>

namespace sbk::edge::iec104 {
namespace {
using namespace std::chrono_literals;

class CommandAsdu {
public:
    CommandAsdu(int ioa, float value, bool select, int ca = 5, int originator = 0) {
        const std::unique_ptr<sSetpointCommandShort, decltype(&SetpointCommandShort_destroy)> object{
            SetpointCommandShort_create(nullptr, ioa, value, select, 0), SetpointCommandShort_destroy};
        initialize(ca, originator, reinterpret_cast<InformationObject>(object.get()));
    }

    CommandAsdu(int ioa, bool enabled, bool select, bool test) {
        const std::unique_ptr<sSingleCommand, decltype(&SingleCommand_destroy)> object{
            SingleCommand_create(nullptr, ioa, enabled, select, 0), SingleCommand_destroy};
        initialize(5, 0, reinterpret_cast<InformationObject>(object.get()), test);
    }

    CS101_ASDU get() const noexcept { return asdu_; }

private:
    void initialize(int ca, int originator, InformationObject object, bool test = false) {
        ASSERT_NE(object, nullptr);
        asdu_ = CS101_ASDU_initializeStatic(&storage_, &parameters_, false, CS101_COT_ACTIVATION, originator, ca, test, false);
        ASSERT_NE(asdu_, nullptr);
        ASSERT_TRUE(CS101_ASDU_addInformationObject(asdu_, object));
    }

    sCS101_AppLayerParameters parameters_{1, 1, 2, 0, 2, 3, 249};
    sCS101_StaticASDU storage_{};
    CS101_ASDU asdu_{};
};

TEST(EvnIec104Control, DecodesLegacyAnd2026UnitsWithCanonicalSign) {
    const CommandAsdu at12(12, 12.5F, true);
    const auto legacy = decode_evn_grid_command(EvnProfile::legacy_v1, at12.get(), 5, 40000);
    const auto current = decode_evn_grid_command(EvnProfile::evn_2026_v1, at12.get(), 5, 40000);
    ASSERT_TRUE(legacy.command && current.command);
    EXPECT_TRUE(legacy.command->select);
    EXPECT_EQ(legacy.command->change.target_import_w, -5000);
    EXPECT_EQ(legacy.command->change.percentage_basis_w, 40000U);
    EXPECT_FALSE(legacy.command->change.requires_enabled);
    EXPECT_TRUE(legacy.command->change.enable_on_target);
    EXPECT_EQ(current.command->change.target_import_w, -12500);
    EXPECT_FALSE(current.command->change.percentage_basis_w);
    EXPECT_TRUE(current.command->change.requires_enabled);
    EXPECT_FALSE(current.command->change.enable_on_target);

    const control::GridLimitState disabled{7, -1000, false};
    const control::GridLimitContext ready{true, 40000, control::PowerPermission{-25000, 25000}};
    const auto legacy_activation = control::propose_grid_limit(disabled, legacy.command->change, ready);
    ASSERT_TRUE(legacy_activation);
    EXPECT_EQ(legacy_activation->effective_import_w(), -5000);
    EXPECT_FALSE(control::propose_grid_limit(disabled, current.command->change, ready));

    const CommandAsdu at13(13, -25.0F, false);
    const auto percent = decode_evn_grid_command(EvnProfile::evn_2026_v1, at13.get(), 5, 40000);
    ASSERT_TRUE(percent.command);
    EXPECT_EQ(percent.command->change.target_import_w, 10000);
    EXPECT_FALSE(percent.command->select);
}

TEST(EvnIec104Control, RejectsInvalidHeadersAddressesAndValues) {
    const CommandAsdu invalid(12, std::numeric_limits<float>::infinity(), false);
    EXPECT_EQ(decode_evn_grid_command(EvnProfile::legacy_v1, invalid.get(), 5, 40000).error, EvnCommandError::invalid_value);
    const CommandAsdu percent(12, 50.0F, false);
    EXPECT_EQ(decode_evn_grid_command(EvnProfile::legacy_v1, percent.get(), 5, {}).error, EvnCommandError::invalid_value);
    EXPECT_EQ(decode_evn_grid_command(EvnProfile::legacy_v1, percent.get(), 6, 40000).error, EvnCommandError::invalid_envelope);
    const CommandAsdu test(11, true, false, true);
    EXPECT_EQ(decode_evn_grid_command(EvnProfile::legacy_v1, test.get(), 5, {}).error, EvnCommandError::invalid_envelope);
    const CommandAsdu wrong(12, true, false, false);
    EXPECT_EQ(decode_evn_grid_command(EvnProfile::legacy_v1, wrong.get(), 5, {}).error, EvnCommandError::invalid_ioa);
    const CommandAsdu disable(11, false, false, false);
    const auto decoded = decode_evn_grid_command(EvnProfile::evn_2026_v1, disable.get(), 5, {});
    ASSERT_TRUE(decoded.command);
    EXPECT_EQ(decoded.command->change.enable, false);
}

TEST(EvnIec104Control, SelectIsBoundToOneSessionBasisRevisionAndDeadline) {
    const CommandAsdu select(13, 50.0F, true, 5, 1);
    const CommandAsdu execute(13, 50.0F, false, 5, 1);
    const CommandAsdu other_oa(13, 50.0F, false, 5, 2);
    const CommandAsdu other_ca(13, 50.0F, false, 6, 1);
    const auto selected = decode_evn_grid_command(EvnProfile::evn_2026_v1, select.get(), 5, 40000);
    const auto executed = decode_evn_grid_command(EvnProfile::evn_2026_v1, execute.get(), 5, 40000);
    const auto changed = decode_evn_grid_command(EvnProfile::evn_2026_v1, execute.get(), 5, 50000);
    const auto mismatched_oa = decode_evn_grid_command(EvnProfile::evn_2026_v1, other_oa.get(), 5, 40000);
    const auto mismatched_ca = decode_evn_grid_command(EvnProfile::evn_2026_v1, other_ca.get(), 6, 40000);
    ASSERT_TRUE(selected.command && executed.command && changed.command && mismatched_oa.command && mismatched_ca.command);

    EvnSelectGate gate, unrelated;
    constexpr EvnSelectGate::TimePoint at{10s};
    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    EXPECT_FALSE(unrelated.execute(*executed.command, 3, at));
    EXPECT_TRUE(gate.execute(*executed.command, 3, at + 10s - 1ns));
    EXPECT_FALSE(gate.execute(*executed.command, 3, at + 10s - 1ns));

    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    EXPECT_FALSE(gate.execute(*executed.command, 3, at + 10s, true));
    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    EXPECT_FALSE(gate.execute(*executed.command, 4, at));
    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    EXPECT_FALSE(gate.execute(*changed.command, 3, at));
    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    EXPECT_FALSE(gate.execute(*mismatched_oa.command, 3, at));
    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    EXPECT_FALSE(gate.execute(*mismatched_ca.command, 3, at));
    ASSERT_TRUE(gate.select(*selected.command, 3, at));
    gate.reset();
    EXPECT_FALSE(gate.execute(*executed.command, 3, at));
    EXPECT_TRUE(gate.execute(*executed.command, 3, at, true));
}

}  // namespace
}  // namespace sbk::edge::iec104
