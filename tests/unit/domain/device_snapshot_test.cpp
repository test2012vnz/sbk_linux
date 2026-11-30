#include <sbk_edge/domain/device_snapshot.hpp>
#include <sbk_edge/domain/device_snapshot_slot.hpp>

#include <gtest/gtest.h>

#include <barrier>
#include <limits>
#include <thread>

namespace sbk::edge::domain {
namespace {
using namespace std::chrono_literals;
constexpr DeviceSnapshot::TimePoint received{20s};
constexpr DeviceSnapshotBinding binding{{{1}}, 42, 3, 2};
constexpr DeviceSnapshotStamp stamp{1, binding, 1};
constexpr PointKey grid{PointId::grid_exchange_active_power};
constexpr PointKey voltage{PointId::voltage_l1_n};
constexpr PointKey mppt{PointId::dc_mppt_power, 2};

TEST(DeviceSnapshot, CatalogKeepsAsterIdsAndUnits) {
    const auto* const power = find_point_definition(grid.id);
    ASSERT_NE(power, nullptr);
    EXPECT_EQ(static_cast<std::uint16_t>(power->id), 0x0405);
    EXPECT_EQ(power->key, "hybrid.grid_exchange.active_power");
    EXPECT_EQ(power->unit, "W");
    EXPECT_EQ(power->max_instances, 0);
    const auto* const repeated = find_point_definition(mppt.id);
    ASSERT_NE(repeated, nullptr);
    EXPECT_EQ(static_cast<std::uint16_t>(repeated->id), 0x4002);
    EXPECT_EQ(repeated->key, "dc.mppt.power");
    EXPECT_EQ(repeated->max_instances, 64);
    EXPECT_EQ(find_point_definition(static_cast<PointId>(0x8000)), nullptr);
}

TEST(DeviceSnapshot, ReadsNegativeZeroAndPositiveFromUnsortedSamples) {
    const auto result = build_device_snapshot(stamp, received, received,
        {{mppt, {PointQuality::good, 175.0, received}}, {voltage, {PointQuality::good, 0.0, received}},
         {grid, {PointQuality::good, -500.0, received}}}, 3);
    ASSERT_TRUE(result.snapshot);
    EXPECT_EQ(result.error, std::nullopt);
    EXPECT_EQ(result.snapshot->stamp(), stamp);
    EXPECT_EQ(result.snapshot->received_at(), received);
    EXPECT_EQ(result.snapshot->size(), 3U);
    EXPECT_EQ(result.snapshot->read(mppt, received, 1s)->value, 175.0);
    EXPECT_EQ(result.snapshot->read(voltage, received, 1s)->value, 0.0);
    EXPECT_EQ(result.snapshot->read(grid, received, 1s)->value, -500.0);
    EXPECT_FALSE(result.snapshot->read({mppt.id, 1}, received, 1s));
    EXPECT_EQ(result.snapshot->quality(received, 1s), SnapshotQuality::good);
}

TEST(DeviceSnapshot, ExpiresEachPointBySampleAgeAndKeepsErrorQuality) {
    const auto result = build_device_snapshot(stamp, received, received,
        {{voltage, {PointQuality::communication_error, {}, {}}},
         {grid, {PointQuality::good, -500.0, received - 500ms}}, {mppt, {PointQuality::good, 175.0, received}}}, 3);
    ASSERT_TRUE(result.snapshot);
    const auto& view = *result.snapshot;
    EXPECT_EQ(view.read(grid, received + 500ms, 1s)->quality, PointQuality::good);
    const auto stale = view.read(grid, received + 501ms, 1s);
    ASSERT_TRUE(stale);
    EXPECT_EQ(stale->quality, PointQuality::stale);
    EXPECT_FALSE(stale->value);
    EXPECT_EQ(stale->sampled_at, received - 500ms);
    EXPECT_EQ(view.read(voltage, received + 5s, 1s)->quality, PointQuality::communication_error);
    EXPECT_EQ(view.quality(received + 501ms, 1s), SnapshotQuality::partial);
    EXPECT_EQ(view.quality(received + 1001ms, 1s), SnapshotQuality::unavailable);
    EXPECT_EQ(view.quality(received - 1ms, 1s), SnapshotQuality::unavailable);
    EXPECT_EQ(view.read(mppt, received, 0s)->quality, PointQuality::stale);
}

TEST(DeviceSnapshot, RejectsInvalidEpochSchemaAndZeroSequence) {
    auto invalid = stamp;
    invalid.binding.runtime_epoch = {};
    EXPECT_EQ(build_device_snapshot(invalid, received, received, {}, 3).error, SnapshotError::invalid_stamp);
    invalid = stamp;
    invalid.schema_version = 2;
    EXPECT_EQ(build_device_snapshot(invalid, received, received, {}, 3).error, SnapshotError::invalid_stamp);
    invalid = stamp;
    invalid.sequence = 0;
    EXPECT_EQ(build_device_snapshot(invalid, received, received, {}, 3).error, SnapshotError::invalid_stamp);
}

TEST(DeviceSnapshot, RejectsMissingNonfiniteOrMisqualifiedValues) {
    const auto build = [](PointReading sample) { return build_device_snapshot(stamp, received, received, {{grid, sample}}, 1); };
    EXPECT_EQ(build({PointQuality::good, {}, received}).error, SnapshotError::invalid_point);
    EXPECT_EQ(build({PointQuality::good, 2.0, {}}).error, SnapshotError::invalid_point);
    EXPECT_EQ(build({PointQuality::good, std::numeric_limits<double>::infinity(), received}).error, SnapshotError::invalid_point);
    EXPECT_EQ(build({PointQuality::invalid_value, 0.0, {}}).error, SnapshotError::invalid_point);
    EXPECT_EQ(build({static_cast<PointQuality>(8), {}, {}}).error, SnapshotError::invalid_point);
}

TEST(DeviceSnapshot, EnforcesInstanceCapacityDuplicateAndTime) {
    const PointReading good{PointQuality::good, 200.0, received};
    EXPECT_EQ(build_device_snapshot(stamp, received, received, {{grid, good}}, 0).error, SnapshotError::capacity_exceeded);
    EXPECT_EQ(build_device_snapshot(stamp, received, received, {{grid, good}, {grid, good}}, 2).error, SnapshotError::duplicate_point);
    EXPECT_EQ(build_device_snapshot(stamp, received, received, {{{grid.id, 1}, good}}, 1).error, SnapshotError::invalid_point);
    EXPECT_EQ(build_device_snapshot(stamp, received, received, {{{mppt.id, 0}, good}}, 1).error, SnapshotError::invalid_point);
    EXPECT_EQ(build_device_snapshot(stamp, received, received, {{{mppt.id, 65}, good}}, 1).error, SnapshotError::invalid_point);
    EXPECT_EQ(build_device_snapshot(stamp, received - 1ms, received, {{grid, good}}, 1).error, SnapshotError::invalid_time);
    EXPECT_EQ(build_device_snapshot(stamp, received, received - 1ms, {{grid, good}}, 1).error, SnapshotError::invalid_time);
}

std::shared_ptr<const DeviceSnapshot> snapshot_for(DeviceSnapshotBinding identity, std::uint64_t sequence,
    DeviceSnapshot::TimePoint timestamp = received) {
    return build_device_snapshot({1, identity, sequence}, timestamp, received,
        {{grid, {PointQuality::good, 0.0, timestamp}}}, 1).snapshot;
}

TEST(DeviceSnapshotSlot, RejectsOldSequenceTimeAndBinding) {
    DeviceSnapshotSlot slot(binding);
    EXPECT_EQ(slot.publish({}), SnapshotPublication::invalid_snapshot);
    const auto initial = snapshot_for(binding, 2);
    ASSERT_NE(initial, nullptr);
    EXPECT_EQ(slot.publish(initial), SnapshotPublication::published);
    EXPECT_EQ(slot.publish(initial), SnapshotPublication::stale_sequence);
    EXPECT_EQ(slot.publish(snapshot_for(binding, 1)), SnapshotPublication::stale_sequence);
    EXPECT_EQ(slot.publish(snapshot_for(binding, 3, received - 1ms)), SnapshotPublication::time_regression);
    auto foreign = binding;
    ++foreign.identity_generation;
    EXPECT_EQ(slot.publish(snapshot_for(foreign, 3)), SnapshotPublication::binding_mismatch);
    ++foreign.config_revision;
    EXPECT_FALSE(slot.acquire(foreign));
    EXPECT_EQ(slot.acquire(binding), initial);
}

TEST(DeviceSnapshotSlot, RebindResetsSequenceAndPreservesHeldImmutableView) {
    DeviceSnapshotSlot slot(binding);
    ASSERT_EQ(slot.publish(snapshot_for(binding, 7)), SnapshotPublication::published);
    const auto original = slot.acquire(binding);
    ASSERT_NE(original, nullptr);
    auto changed = binding;
    --changed.config_revision;
    ++changed.identity_generation;
    EXPECT_FALSE(slot.rebind(binding, changed));
    changed.config_revision = binding.config_revision + 1;
    EXPECT_TRUE(slot.rebind(binding, changed));
    EXPECT_FALSE(slot.acquire(binding));
    EXPECT_FALSE(slot.acquire(changed));
    EXPECT_EQ(slot.publish(snapshot_for(binding, 8)), SnapshotPublication::binding_mismatch);
    ASSERT_EQ(slot.publish(snapshot_for(changed, 1)), SnapshotPublication::published);

    auto restarted = changed;
    restarted.runtime_epoch.bytes[0] = 2;
    EXPECT_FALSE(slot.rebind(binding, restarted));
    EXPECT_TRUE(slot.rebind(changed, restarted));
    EXPECT_EQ(slot.publish(snapshot_for(changed, 2)), SnapshotPublication::binding_mismatch);
    EXPECT_EQ(slot.publish(snapshot_for(restarted, 1)), SnapshotPublication::published);
    EXPECT_EQ(original->stamp().sequence, 7U);
    EXPECT_EQ(original->stamp().binding, binding);
}

TEST(DeviceSnapshotSlot, ConcurrentOldPublisherCannotRepopulateReboundSlot) {
    DeviceSnapshotSlot slot(binding);
    auto changed = binding;
    ++changed.identity_generation;
    std::barrier start(2);
    const auto late = snapshot_for(binding, 2);
    ASSERT_NE(late, nullptr);
    SnapshotPublication outcome = SnapshotPublication::invalid_snapshot;
    std::jthread publisher([&] {
        start.arrive_and_wait();
        outcome = slot.publish(late);
    });
    start.arrive_and_wait();
    const bool rebound = slot.rebind(binding, changed);
    publisher.join();
    EXPECT_TRUE(rebound);
    EXPECT_TRUE(outcome == SnapshotPublication::published || outcome == SnapshotPublication::binding_mismatch);
    EXPECT_FALSE(slot.acquire(binding));
    EXPECT_FALSE(slot.acquire(changed));
    EXPECT_EQ(slot.publish(snapshot_for(changed, 1)), SnapshotPublication::published);
}

}  // namespace
}  // namespace sbk::edge::domain
