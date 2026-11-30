#include <sbk_edge/control/anti_export.hpp>
#include <sbk_edge/control/solar_ceiling.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <memory>
#include <optional>

namespace sbk::edge::control {
namespace {
using namespace std::chrono_literals;
using TimePoint = domain::DeviceSnapshot::TimePoint;
using domain::PointId;
using domain::PointQuality;
constexpr TimePoint boot{100s};
constexpr SiteControlAuthority authority{{{1}}, 2, 3, 4};
constexpr ExportShadowContext ready{true, true};
constexpr AntiExportPolicy export_limit{{.production_ceiling_w = 33000}, 500, 1000, 600};
constexpr SolarCeilingPolicy solar_limit{10000, 33000, 800, 1000};
constexpr SolarCeilingDemand solar_demand{33000, 0, 0};

SitePowerWindow window(TimePoint now) { return {now, 10s, 3s}; }

struct Observation {
    std::array<std::shared_ptr<const domain::DeviceSnapshot>, 5> storage;
    std::array<SitePowerSource, 5> sources;
    std::size_t count{};

    void add(SitePowerRole role, std::optional<double> watts, TimePoint at) {
        const domain::DeviceSnapshotBinding binding{authority.runtime_epoch, static_cast<std::uint32_t>(count + 1), 2, 1};
        const domain::PointKey point{role == SitePowerRole::pcs ? PointId::battery_active_power : PointId::active_power_total};
        const domain::PointReading value{watts ? PointQuality::good : PointQuality::communication_error, watts, at};
        auto snapshot = domain::build_device_snapshot({1, binding, 1}, at, at, {{point, value}}, 1);
        EXPECT_FALSE(snapshot.error);
        storage[count] = std::move(snapshot.snapshot);
        sources[count] = {binding, role, point, PowerPolarity::as_reported, storage[count].get()};
        ++count;
    }

    std::span<const SitePowerSource> span() const { return std::span(sources).first(count); }
    SitePowerAggregate read(TimePoint now) const { return aggregate_site_power(span(), window(now)); }
};

Observation at(TimePoint sampled, double pcc, double pv, std::optional<double> branch = std::nullopt, double pcs = 0) {
    Observation data;
    data.add(SitePowerRole::pcc, pcc, sampled);
    data.add(SitePowerRole::pv, pv, sampled);
    data.add(SitePowerRole::pcs, pcs, sampled);
    data.add(SitePowerRole::busbar, branch, sampled);
    return data;
}

TEST(AntiExport, CutsImmediatelyAndBoundsReleaseByElapsedImportHeadroomAndStep) {
    AntiExportShadow shadow;
    const auto cut = shadow.evaluate(at(boot, -500, 4000).span(), window(boot), export_limit, ready, authority);
    EXPECT_EQ(cut.reason, ReleaseReason::curtail);
    EXPECT_EQ(cut.new_target_w, 3500U);
    const auto release = shadow.evaluate(at(boot + 250ms, 2000, 4000).span(), window(boot + 250ms),
        export_limit, ready, authority);
    EXPECT_EQ(release.reason, ReleaseReason::released);
    EXPECT_EQ(release.new_target_w, 4250U);

    AntiExportShadow bounded;
    EXPECT_EQ(bounded.evaluate(at(boot, 500, 4000).span(), window(boot), export_limit, ready, authority).reason,
        ReleaseReason::rearming);
    EXPECT_EQ(bounded.evaluate(at(boot + 1s, 500, 4000).span(), window(boot + 1s), export_limit, ready, authority).reason,
        ReleaseReason::deadband);
    EXPECT_EQ(bounded.evaluate(at(boot + 2s, 2000, 33000).span(), window(boot + 2s), export_limit, ready, authority).reason,
        ReleaseReason::no_headroom);
    EXPECT_EQ(bounded.evaluate(at(boot + 3s, 9999, 31000).span(), window(boot + 3s), export_limit, ready, authority).new_target_w,
        31600U);
}

TEST(AntiExport, RequiresNewPccAndExactEffectBeforeAnotherRelease) {
    AntiExportShadow shadow;
    const auto first = at(boot, 2000, 4000);
    EXPECT_EQ(shadow.evaluate(first.span(), window(boot), export_limit, ready, authority).reason, ReleaseReason::rearming);
    EXPECT_EQ(shadow.evaluate(first.span(), window(boot + 10ms), export_limit, ready, authority).reason, ReleaseReason::repeated_pcc);
    const auto increase_at = boot + 1s;
    const auto increase = shadow.evaluate(at(increase_at, 2000, 4000).span(), window(increase_at), export_limit, ready, authority);
    ASSERT_TRUE(increase.increase_ticket);
    EXPECT_EQ(increase.new_target_w, 4600U);
    const auto pending_at = boot + 2s;
    EXPECT_EQ(shadow.evaluate(at(pending_at, 2000, 4000).span(), window(pending_at), export_limit, ready, authority).reason,
        ReleaseReason::pending_effect);
    EXPECT_FALSE(shadow.resolve_increase(*increase.increase_ticket + 1, IncreaseOutcome::effect_observed, pending_at, pending_at));
    EXPECT_FALSE(shadow.resolve_increase(*increase.increase_ticket, IncreaseOutcome::effect_observed, boot, pending_at));
    EXPECT_TRUE(shadow.resolve_increase(*increase.increase_ticket, IncreaseOutcome::effect_observed, pending_at, pending_at));
    EXPECT_FALSE(shadow.resolve_increase(*increase.increase_ticket, IncreaseOutcome::effect_observed, pending_at, pending_at));
    EXPECT_EQ(shadow.evaluate(at(pending_at, 2000, 4600).span(), window(pending_at), export_limit, ready, authority).reason,
        ReleaseReason::repeated_pcc);
    const auto resume_at = boot + 3s;
    EXPECT_EQ(shadow.evaluate(at(resume_at, 550, 4600).span(), window(resume_at), export_limit, ready, authority).new_target_w,
        4650U);
}

TEST(AntiExport, LossAndRevisionChangeRearmWithoutDiscardingUnsettledIncrease) {
    AntiExportShadow shadow;
    EXPECT_EQ(shadow.evaluate(at(boot, 2000, 4000).span(), window(boot), export_limit, ready, authority).reason,
        ReleaseReason::rearming);
    const auto before = boot + 1s;
    const auto pending = shadow.evaluate(at(before, 2000, 4000).span(), window(before), export_limit, ready, authority);
    ASSERT_TRUE(pending.increase_ticket);
    const auto loss = boot + 2s;
    EXPECT_EQ(shadow.evaluate(at(loss, 2000, 4000).span(), window(loss), export_limit, {true, false}, authority).reason,
        ReleaseReason::unavailable);
    auto revised = authority;
    ++revised.owner_generation;
    ++revised.topology_revision;
    const auto rearm = boot + 3s;
    EXPECT_EQ(shadow.evaluate(at(rearm, 2000, 4000).span(), window(rearm), export_limit, ready, revised).reason,
        ReleaseReason::rearming);
    const auto waiting = boot + 4s;
    EXPECT_EQ(shadow.evaluate(at(waiting, 2000, 4000).span(), window(waiting), export_limit, ready, revised).reason,
        ReleaseReason::pending_effect);
    const auto curtail = boot + 5s;
    EXPECT_EQ(shadow.evaluate(at(curtail, -2000, 4000).span(), window(curtail), export_limit, ready, revised).new_target_w,
        2000U);
    ASSERT_TRUE(shadow.resolve_increase(*pending.increase_ticket, IncreaseOutcome::definitively_not_applied, curtail, curtail));
    EXPECT_EQ(shadow.evaluate(at(curtail, 2000, 4000).span(), window(curtail), export_limit, ready, revised).reason,
        ReleaseReason::repeated_pcc);
    const auto fresh = boot + 6s;
    EXPECT_EQ(shadow.evaluate(at(fresh, 2000, 32900).span(), window(fresh), export_limit, ready, revised).new_target_w,
        33000U);
}

TEST(AntiExport, MultiMeterReleaseRequiresEveryPccSampleToAdvance) {
    AntiExportShadow shadow;
    auto one = at(boot, 2000, 4000);
    one.add(SitePowerRole::pcc, 200., boot);
    EXPECT_EQ(shadow.evaluate(one.span(), window(boot), export_limit, ready, authority).reason, ReleaseReason::rearming);
    const auto changed = boot + 1s;
    auto mixed = at(changed, 2000, 4000);
    mixed.add(SitePowerRole::pcc, 200., boot);
    EXPECT_EQ(shadow.evaluate(mixed.span(), window(changed), export_limit, ready, authority).reason, ReleaseReason::repeated_pcc);
    auto both = at(changed, 2000, 4000);
    both.add(SitePowerRole::pcc, 200., changed);
    EXPECT_EQ(shadow.evaluate(both.span(), window(changed), export_limit, ready, authority).reason, ReleaseReason::released);
}

TEST(SolarCeiling, MatchesAsterNormalAndFirstOverloadWithSignedPcc) {
    SolarCeilingShadow shadow;
    auto result = shadow.evaluate(at(boot, -500, 30000, -8000, -200).read(boot), window(boot),
        solar_limit, solar_demand, ready, authority);
    EXPECT_EQ(result.reason, SolarCeilingReason::normal);
    EXPECT_EQ(result.busbar_flow_w, 7500U);
    EXPECT_FALSE(result.pv_cap_w);
    const auto later = boot + 1s;
    auto overloaded = at(later, -100, 30000, -30000, -200);
    const auto site = overloaded.read(later);
    result = shadow.evaluate(site, window(later), solar_limit, {32000, 600, 0}, ready, authority);
    EXPECT_EQ(result.reason, SolarCeilingReason::cut);
    EXPECT_EQ(result.busbar_flow_w, 29900U);
    EXPECT_EQ(result.pv_cap_w, 10100U);
    EXPECT_EQ(result.controllable_pv_budget_w, 9500U);
    EXPECT_EQ(site.pcs.observed_w, -200);
}

TEST(SolarCeiling, NeedsNewPvEffectBeforeAnotherStepAndCanCutToZero) {
    SolarCeilingShadow shadow;
    const auto first = at(boot, 0, 30000, -30000);
    const auto score = [&](const Observation& sample, TimePoint now) {
        return shadow.evaluate(sample.read(now), window(now), solar_limit, solar_demand, ready, authority);
    };
    EXPECT_EQ(score(first, boot).pv_cap_w, 10000U);
    EXPECT_EQ(score(first, boot + 750ms).reason, SolarCeilingReason::repeated_sample);
    const auto no_effect_at = boot + 1s;
    auto no_effect = at(no_effect_at, 0, 30000, -30000);
    EXPECT_EQ(score(no_effect, no_effect_at).reason, SolarCeilingReason::waiting_for_effect);
    const auto effect_at = boot + 2s;
    auto follows = at(effect_at, 20000, 10000, -10000);
    EXPECT_EQ(score(follows, effect_at).pv_cap_w, 0U);
    const auto next = boot + 3s;
    EXPECT_EQ(score(at(next, 30000, 0, 0), next).pv_cap_w, 0U);
}

TEST(SolarCeiling, HoldsOnMissingRequiredInputAndReleasesOnlyBelowBandWithNewData) {
    SolarCeilingShadow shadow;
    const auto score = [&](const Observation& sample, TimePoint now, SiteControlAuthority current = authority) {
        return shadow.evaluate(sample.read(now), window(now), solar_limit, solar_demand, ready, current);
    };
    EXPECT_EQ(score(at(boot, -100, 30000, -30000), boot).pv_cap_w, 10100U);
    const auto outage = boot + 1s;
    const auto missing = score(at(outage, 1000, 10100), outage);
    EXPECT_EQ(missing.reason, SolarCeilingReason::unavailable);
    EXPECT_EQ(missing.pv_cap_w, 10100U);
    EXPECT_FALSE(missing.controllable_pv_budget_w);
    const auto repeated = score(at(outage, 1000, 10100, -1000), outage + 1ms);
    EXPECT_EQ(repeated.reason, SolarCeilingReason::rearming);
    const auto recovery = boot + 2s;
    EXPECT_EQ(score(at(recovery, 1000, 10100, -1000), recovery).pv_cap_w, 10100U);
    const auto band = boot + 3s;
    const auto held = score(at(band, 9001, 10100, 0), band);
    EXPECT_EQ(held.reason, SolarCeilingReason::hysteresis);
    EXPECT_EQ(held.pv_cap_w, 10100U);
    const auto low = boot + 4s;
    const auto increase = score(at(low, 9000, 10100, 0), low);
    EXPECT_EQ(increase.reason, SolarCeilingReason::released);
    EXPECT_EQ(increase.pv_cap_w, 10900U);
    auto new_policy = authority;
    ++new_policy.policy_revision;
    const auto new_config = boot + 5s;
    EXPECT_EQ(score(at(new_config, 1000, 10100, -1000), new_config, new_policy).pv_cap_w, 10900U);
}

TEST(SolarCeiling, AddsBranchExportsWithoutNettingImportAndAccountsForReserve) {
    SolarCeilingShadow shadow;
    auto data = at(boot, 2500, 28000, -2000);
    data.add(SitePowerRole::busbar, 30000, boot);
    const auto site = data.read(boot);
    ASSERT_EQ(site.busbar.accepted_sources, 2U);
    EXPECT_EQ(site.busbar.observed_w, 28000);
    EXPECT_EQ(site.busbar.export_w, 2000U);
    const auto result = shadow.evaluate(site, window(boot), solar_limit, {33000, 34000, 500}, ready, authority);
    EXPECT_EQ(result.busbar_flow_w, 5000U);
    EXPECT_TRUE(result.reserve_exceeds_cap);
    EXPECT_EQ(result.controllable_pv_budget_w, 0U);
}
}  // namespace
}  // namespace sbk::edge::control
