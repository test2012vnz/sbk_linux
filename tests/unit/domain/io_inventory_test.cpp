#include <sbk_edge/domain/io_inventory.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <limits>
#include <vector>

namespace sbk::edge::domain {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock::time_point;

ExtendedHardwareInventory make_sample_inventory(Environment env = Environment::lab) {
    ExtendedHardwareInventory ext;
    ext.base.schema_version = 2;
    ext.base.profile_id = "test-io";
    ext.base.profile_revision = 1;
    ext.base.environment = env;
    ext.digital_inputs.push_back({"di_1", "/dev/gpiochip0", 4, env == Environment::lab ? "mock_di" : "linux_gpiod",
        true, 50, true});
    ext.digital_outputs.push_back({"do_1", "/dev/gpiochip0", 12, env == Environment::lab ? "mock_do" : "linux_gpiod",
        false, false, false, 2000, true});
    ext.analog_inputs.push_back({"ai_1", "/dev/iio:device0", 0, env == Environment::lab ? "mock_ai" : "linux_iio",
        "mA", 4.0, 20.0, false});
    ext.can_ports.push_back({"can_1", "can0", env == Environment::lab ? "mock_can" : "linux_socketcan",
        500000, "bms.can-v1", true});
    return ext;
}

TEST(IoInventoryTest, ResolverChecksAdaptersCanProtocolAndProductionMockBlock) {
    const auto inv = make_sample_inventory(Environment::lab);
    const std::vector<IoAdapterCapability> full_mock{
        {IoPortKind::digital_input, "mock_di", true, {}},
        {IoPortKind::digital_output, "mock_do", true, {}},
        {IoPortKind::analog_input, "mock_ai", true, {}},
        {IoPortKind::can_port, "mock_can", true, {"bms.can-v1"}},
    };

    const auto ok = resolve_io_capabilities(inv, full_mock);
    EXPECT_FALSE(ok.startup_blocked);
    ASSERT_EQ(ok.entries.size(), 4U);
    EXPECT_EQ(ok.entries[3].status, IoCapabilityStatus::available);
    EXPECT_TRUE(ok.entries[3].protocol_ready);

    // CAN transport present without matching protocol_profile -> protocol_mismatch blocks required startup!
    auto wrong_proto = full_mock;
    wrong_proto[3].supported_protocols = {"canopen.v1"};
    const auto mismatch = resolve_io_capabilities(inv, wrong_proto);
    EXPECT_TRUE(mismatch.startup_blocked);
    EXPECT_EQ(mismatch.entries[3].status, IoCapabilityStatus::protocol_mismatch);
    EXPECT_FALSE(mismatch.entries[3].protocol_ready);

    // Optional AI missing does NOT block startup; required DI missing DOES block startup.
    const std::vector<IoAdapterCapability> no_ai{full_mock[0], full_mock[1], full_mock[3]};
    const auto opt_missing = resolve_io_capabilities(inv, no_ai);
    EXPECT_FALSE(opt_missing.startup_blocked);
    EXPECT_EQ(opt_missing.entries[2].status, IoCapabilityStatus::adapter_missing);

    const std::vector<IoAdapterCapability> no_di{full_mock[1], full_mock[2], full_mock[3]};
    EXPECT_TRUE(resolve_io_capabilities(inv, no_di).startup_blocked);

    // Production refuses simulated adapters even if registered under real adapter names.
    const auto prod_inv = make_sample_inventory(Environment::production);
    const std::vector<IoAdapterCapability> fake_prod{
        {IoPortKind::digital_input, "linux_gpiod", true, {}},
        {IoPortKind::digital_output, "linux_gpiod", true, {}},
        {IoPortKind::analog_input, "linux_iio", true, {}},
        {IoPortKind::can_port, "linux_socketcan", true, {"bms.can-v1"}},
    };
    const auto prod_res = resolve_io_capabilities(prod_inv, fake_prod);
    EXPECT_TRUE(prod_res.startup_blocked);
    EXPECT_EQ(prod_res.entries[0].status, IoCapabilityStatus::adapter_missing);
}

TEST(IoInventoryTest, DigitalInputDebounceFiltersGlitchesAndAppliesPolarity) {
    DigitalInputPort port{"di_acb", "/dev/gpiochip0", 4, "mock_di", false /* active_low */, 50, true};
    DigitalInputDebouncer deb(port);
    const Clock t0 = Clock{} + 1s;

    // Initial state settles after 50ms of electrical HIGH (= logical false because active_low).
    EXPECT_FALSE(deb.observe(true, t0));
    EXPECT_FALSE(deb.stable_logical_state().has_value());
    EXPECT_FALSE(deb.observe(true, t0 + 30ms));
    EXPECT_TRUE(deb.observe(true, t0 + 50ms));
    ASSERT_TRUE(deb.stable_logical_state().has_value());
    EXPECT_FALSE(*deb.stable_logical_state());

    // Short 20ms glitch to electrical LOW (= logical true) is ignored!
    EXPECT_FALSE(deb.observe(false, t0 + 100ms));
    EXPECT_FALSE(deb.observe(false, t0 + 120ms));
    EXPECT_FALSE(deb.observe(true, t0 + 130ms));
    EXPECT_FALSE(*deb.stable_logical_state());

    // Sustained 50ms electrical LOW commits logical true.
    EXPECT_FALSE(deb.observe(false, t0 + 200ms));
    EXPECT_TRUE(deb.observe(false, t0 + 250ms));
    EXPECT_TRUE(*deb.stable_logical_state());
}

TEST(IoInventoryTest, AnalogInputRejectsOutOfRangeAndNonFiniteWithoutClampingToZero) {
    AnalogInputPort port{"ai_irr", "/dev/iio:device0", 0, "mock_ai", "mA", 4.0, 20.0, false};

    const auto ok_low = evaluate_analog_input(port, 4.0);
    EXPECT_EQ(ok_low.quality, PointQuality::good);
    ASSERT_TRUE(ok_low.value.has_value());
    EXPECT_DOUBLE_EQ(*ok_low.value, 4.0);

    const auto ok_high = evaluate_analog_input(port, 20.0);
    EXPECT_EQ(ok_high.quality, PointQuality::good);

    for (const double bad : {3.99, 20.01, -1.0, std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity()}) {
        const auto res = evaluate_analog_input(port, bad);
        EXPECT_EQ(res.quality, PointQuality::invalid_value);
        EXPECT_FALSE(res.value.has_value());
    }
}

TEST(IoInventoryTest, DigitalOutputEnforcesPolarityBootStateSafeStateAndTimeout) {
    DigitalOutputPort port{"do_relay", "/dev/gpiochip0", 12, "mock_do", false /* active_low */,
        false /* boot_state */, false /* safe_state */, 2000, true};
    DigitalOutputController ctrl(port);
    const Clock t0 = Clock{} + 5s;

    // Boots into logical false -> electrical HIGH because active_low.
    EXPECT_FALSE(ctrl.state().logical_active);
    EXPECT_TRUE(ctrl.state().electrical_high);
    EXPECT_TRUE(ctrl.state().in_safe_state);

    // Activate output while owner alive -> logical true, electrical LOW.
    const auto active = ctrl.set_logical(true, true, t0);
    EXPECT_TRUE(active.logical_active);
    EXPECT_FALSE(active.electrical_high);
    EXPECT_FALSE(active.in_safe_state);

    // Still active before timeout.
    EXPECT_TRUE(ctrl.check_timeout(true, t0 + 1999ms).logical_active);

    // Timeout reached -> automatically reverts to safe_state!
    const auto timed_out = ctrl.check_timeout(true, t0 + 2000ms);
    EXPECT_FALSE(timed_out.logical_active);
    EXPECT_TRUE(timed_out.electrical_high);
    EXPECT_TRUE(timed_out.in_safe_state);

    // Owner loss immediately forces safe_state.
    (void)ctrl.set_logical(true, true, t0 + 3s);
    const auto lost = ctrl.check_timeout(false, t0 + 3100ms);
    EXPECT_FALSE(lost.logical_active);
    EXPECT_TRUE(lost.in_safe_state);
}

}  // namespace
}  // namespace sbk::edge::domain
