#include <sbk_edge/control/site_power.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace sbk::edge::control {
namespace {
using namespace std::chrono_literals;
using domain::DeviceSnapshot;
using domain::DeviceSnapshotBinding;
using domain::PointId;
using domain::PointKey;
using domain::PointQuality;

constexpr DeviceSnapshot::TimePoint now{100s};
constexpr SitePowerWindow window{now, 10s, 2s};
constexpr ExportShadowPolicy zero_export{.production_ceiling_w = 10000};
constexpr ExportShadowContext available{true, true};
constexpr PointKey ac_power{PointId::active_power_total, 0};
constexpr PointKey battery_power{PointId::battery_active_power, 0};
constexpr PointKey grid_power{PointId::grid_exchange_active_power, 0};

DeviceSnapshotBinding binding(std::uint32_t id) {
    return {.runtime_epoch = {{1}}, .device_id = id, .config_revision = 2, .identity_generation = 3};
}

std::shared_ptr<const DeviceSnapshot> snapshot(DeviceSnapshotBinding source, PointKey key,
    std::optional<double> watts, DeviceSnapshot::TimePoint sampled_at = now,
    PointQuality quality = PointQuality::good) {
    auto built = domain::build_device_snapshot({.binding = source, .sequence = 1}, now, now,
        {{key, {quality, watts, sampled_at}}}, 1);
    EXPECT_FALSE(built.error.has_value());
    return built.snapshot;
}

TEST(SitePower, SeparatesPvAndChargingPcsAsInAster) {
    const auto meter = snapshot(binding(1), ac_power, 300.);
    const auto inverter = snapshot(binding(2), ac_power, 99000.);
    const auto storage = snapshot(binding(3), battery_power, -99300.);
    const std::array sources{
        SitePowerSource{binding(3), SitePowerRole::pcs, battery_power, {}, storage.get()},
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, meter.get()},
        SitePowerSource{binding(2), SitePowerRole::pv, ac_power, {}, inverter.get()},
    };
    const auto result = aggregate_site_power(sources, window);
    EXPECT_FALSE(result.error);
    EXPECT_EQ(result.pv.observed_w, 99000);
    EXPECT_EQ(result.pcs.observed_w, -99300);
    EXPECT_EQ(result.estimated_load_w, 0);
    EXPECT_EQ(result.oldest_sample_at, now);
    EXPECT_EQ(result.newest_sample_at, now);
}

TEST(SitePower, AppliesExplicitPointAndPolarityAndRoundsEachSource) {
    const auto meter = snapshot(binding(1), grid_power, -400.5);
    const auto storage = snapshot(binding(2), battery_power, -99.5);
    const auto other_storage = snapshot(binding(3), battery_power, 100.5);
    const std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, grid_power, PowerPolarity::inverted, meter.get()},
        SitePowerSource{binding(2), SitePowerRole::pcs, battery_power, PowerPolarity::inverted, storage.get()},
        SitePowerSource{binding(3), SitePowerRole::pcs, battery_power, {}, other_storage.get()},
    };
    const auto result = aggregate_site_power(sources, window);
    EXPECT_EQ(result.pcc.observed_w, 401);
    EXPECT_EQ(result.pcs.observed_w, 201);
    EXPECT_EQ(result.estimated_load_w, 602);
    EXPECT_EQ(result.pv.configured_sources, 0U);
    EXPECT_FALSE(result.pv.observed_w);
}

TEST(SitePower, KeepsPartialAndMissingDistinctFromMeasuredZero) {
    const auto zero = snapshot(binding(1), ac_power, 0.);
    const auto failed = snapshot(binding(2), ac_power, {}, now, PointQuality::communication_error);
    std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, zero.get()},
        SitePowerSource{binding(2), SitePowerRole::pcc, ac_power, {}, failed.get()},
    };
    const auto partial = aggregate_site_power(sources, window);
    EXPECT_EQ(partial.pcc.observed_w, 0);
    EXPECT_EQ(partial.pcc.accepted_sources, 1U);
    EXPECT_EQ(partial.pcc.configured_sources, 2U);
    EXPECT_FALSE(partial.estimated_load_w);
    sources[0].snapshot = nullptr;
    const auto missing = aggregate_site_power(sources, window);
    EXPECT_FALSE(missing.pcc.observed_w);
    EXPECT_EQ(missing.pcc.accepted_sources, 0U);
    EXPECT_EQ(missing.pcc.configured_sources, 2U);
    EXPECT_FALSE(missing.estimated_load_w);
    sources[0].snapshot = zero.get();
    const auto complete = aggregate_site_power(std::span(sources).first(1), window);
    EXPECT_TRUE(complete.pcc.complete());
    EXPECT_EQ(complete.estimated_load_w, 0);
}

TEST(SitePower, Computes64BitSubtotalAndRejectsOutOfRangeSamples) {
    const auto grid = snapshot(binding(1), ac_power, 0.);
    const auto pv = snapshot(binding(2), ac_power, std::numeric_limits<std::int32_t>::max());
    const auto other_pv = snapshot(binding(3), ac_power, std::numeric_limits<std::int32_t>::min());
    const auto oversized = snapshot(binding(3), ac_power, 2147483647.25);
    std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, grid.get()},
        SitePowerSource{binding(2), SitePowerRole::pv, ac_power, {}, pv.get()},
        SitePowerSource{binding(3), SitePowerRole::pv, ac_power, PowerPolarity::inverted, other_pv.get()},
    };
    EXPECT_EQ(aggregate_site_power(sources, window).estimated_load_w, 4294967295LL);
    sources[2].snapshot = oversized.get();
    const auto partial = aggregate_site_power(sources, window);
    EXPECT_EQ(partial.pv.accepted_sources, 1U);
    EXPECT_FALSE(partial.estimated_load_w);
}

TEST(SitePower, RejectsInvalidTopologyAndWindow) {
    std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, nullptr},
        SitePowerSource{binding(1), SitePowerRole::pcs, battery_power, {}, nullptr},
    };
    EXPECT_EQ(aggregate_site_power(sources, window).error, SitePowerError::duplicate_device);
    sources[1].expected = binding(2);
    sources[1].expected.runtime_epoch.bytes[0] = 2;
    EXPECT_EQ(aggregate_site_power(sources, window).error, SitePowerError::invalid_source);
    sources[1].expected = binding(2);
    sources[1].point = ac_power;
    EXPECT_EQ(aggregate_site_power(sources, window).error, SitePowerError::invalid_source);
    EXPECT_EQ(aggregate_site_power({}, {now, 2s, 3s}).error, SitePowerError::invalid_window);
    EXPECT_EQ(aggregate_site_power({}, {now, 2s, -1s}).error, SitePowerError::invalid_window);
    EXPECT_EQ(aggregate_site_power({}, {now, 0s, 0s}).error, SitePowerError::invalid_window);

    std::vector<SitePowerSource> full;
    for (std::uint32_t id = 1; id <= max_site_power_sources; ++id) {
        full.push_back({binding(id), SitePowerRole::pv, ac_power, {}, nullptr});
    }
    EXPECT_EQ(aggregate_site_power(full, window).pv.configured_sources, max_site_power_sources);
    full.push_back(full.front());
    EXPECT_EQ(aggregate_site_power(full, window).error, SitePowerError::too_many_sources);
}

TEST(ExportShadow, MatchesAsterFirstCurtailmentAndHoldsWhenImporting) {
    const auto export_meter = snapshot(binding(1), ac_power, -500.);
    const auto import_meter = snapshot(binding(1), ac_power, 1200.);
    const auto inverter = snapshot(binding(2), ac_power, 4000.);
    std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, export_meter.get()},
        SitePowerSource{binding(2), SitePowerRole::pv, ac_power, {}, inverter.get()},
    };
    const auto curtail = evaluate_export_shadow(sources, window, zero_export, available);
    EXPECT_EQ(curtail.reason, ExportShadowReason::curtail);
    EXPECT_EQ(curtail.proposed_production_w, 3500U);
    sources[0].snapshot = import_meter.get();
    const auto hold = evaluate_export_shadow(sources, window, zero_export, available);
    EXPECT_EQ(hold.reason, ExportShadowReason::hold);
    EXPECT_EQ(hold.proposed_production_w, 4000U);

    constexpr ExportShadowPolicy adjusted{800, -200, 300, 3000};
    const auto cap = evaluate_export_shadow(sources, window, adjusted, available);
    EXPECT_EQ(cap.reason, ExportShadowReason::curtail);
    EXPECT_EQ(cap.proposed_production_w, 3000U);
    const auto offset = evaluate_export_shadow(sources, window, {800, -200, 300, 10000}, available);
    EXPECT_EQ(offset.proposed_production_w, 3900U);
    const auto minimum = evaluate_export_shadow(sources, window, {10000, 0, 0, 10000}, available);
    EXPECT_EQ(minimum.proposed_production_w, 0U);
}

TEST(ExportShadow, RejectsStaleIncoherentAndIncompleteObservations) {
    const auto inverter = snapshot(binding(2), ac_power, 4000.);
    const auto stale = snapshot(binding(1), ac_power, -500., now - 10s - 1ns);
    const auto skewed = snapshot(binding(1), ac_power, -500., now - 2s - 1ns);
    const auto boundary = snapshot(binding(1), ac_power, -500., now - 2s);
    std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, stale.get()},
        SitePowerSource{binding(2), SitePowerRole::pv, ac_power, {}, inverter.get()},
    };
    const auto expired = evaluate_export_shadow(sources, window, zero_export, available);
    EXPECT_EQ(expired.reason, ExportShadowReason::pcc_stale);
    EXPECT_EQ(expired.site.pcc.stale_sources, 1U);
    EXPECT_FALSE(expired.proposed_production_w);
    sources[0].snapshot = skewed.get();
    const auto incoherent = evaluate_export_shadow(sources, window, zero_export, available);
    EXPECT_EQ(incoherent.reason, ExportShadowReason::sample_skew);
    EXPECT_TRUE(incoherent.site.pcc.complete());
    EXPECT_TRUE(incoherent.site.pv.complete());
    EXPECT_FALSE(incoherent.proposed_production_w);
    sources[0].snapshot = boundary.get();
    EXPECT_EQ(evaluate_export_shadow(sources, window, zero_export, available).proposed_production_w, 3500U);
    sources[1].snapshot = nullptr;
    const auto missing = evaluate_export_shadow(sources, window, zero_export, available);
    EXPECT_EQ(missing.reason, ExportShadowReason::production_incomplete);
    EXPECT_FALSE(missing.proposed_production_w);
    sources[0].snapshot = nullptr;
    EXPECT_EQ(evaluate_export_shadow(sources, window, zero_export, available).reason, ExportShadowReason::pcc_incomplete);
}

TEST(ExportShadow, ChecksOwnerCapabilityAndFullSnapshotBinding) {
    const auto meter = snapshot(binding(1), ac_power, -500.);
    const auto inverter = snapshot(binding(2), ac_power, 4000.);
    std::array sources{
        SitePowerSource{binding(1), SitePowerRole::pcc, ac_power, {}, meter.get()},
        SitePowerSource{binding(2), SitePowerRole::pv, ac_power, {}, inverter.get()},
    };
    const auto no_owner = evaluate_export_shadow(sources, window, zero_export, {true, false});
    EXPECT_EQ(no_owner.reason, ExportShadowReason::owner_unavailable);
    EXPECT_FALSE(no_owner.proposed_production_w);
    const auto incompatible = evaluate_export_shadow(sources, window, zero_export, {false, true});
    EXPECT_EQ(incompatible.reason, ExportShadowReason::binding_or_capability_mismatch);
    EXPECT_FALSE(incompatible.proposed_production_w);
    ++sources[1].expected.identity_generation;
    const auto replaced = evaluate_export_shadow(sources, window, zero_export, available);
    EXPECT_EQ(replaced.reason, ExportShadowReason::binding_or_capability_mismatch);
    EXPECT_EQ(replaced.site.pv.binding_mismatches, 1U);
    EXPECT_FALSE(replaced.proposed_production_w);
}
}  // namespace
}  // namespace sbk::edge::control
