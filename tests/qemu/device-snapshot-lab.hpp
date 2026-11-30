#pragma once

#include <sbk_edge/domain/device_snapshot_slot.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sbk::edge::lab {

class DeviceSnapshotProbe {
public:
    using TimePoint = domain::DeviceSnapshot::TimePoint;
    using Words = std::array<std::uint16_t, 2>;
    using Latest = std::atomic<std::shared_ptr<const domain::DeviceSnapshot>>;

    explicit DeviceSnapshotProbe(std::uint32_t id, Latest* latest = nullptr)
        : binding_{{{1}}, id, 1, 1}, slot_(binding_), latest_(latest) {}

    std::shared_ptr<const domain::DeviceSnapshot> publish(TimePoint received_at, std::vector<domain::PointSample> samples) {
        using namespace domain;
        const auto capacity = samples.size();
        auto candidate = build_device_snapshot({1, binding_, ++sequence_}, received_at, received_at, std::move(samples), capacity);
        require(slot_.publish(std::move(candidate.snapshot)) == SnapshotPublication::published, "publish lab observation");
        auto view = slot_.acquire(binding_);
        require(view && view->stamp().sequence == sequence_, "acquire current lab observation");
        if (++observations_ == 3) {
            auto restarted = binding_;
            restarted.runtime_epoch.bytes[0] = 2;
            require(slot_.rebind(binding_, restarted) && !slot_.acquire(restarted) && !slot_.acquire(binding_) &&
                slot_.publish(view) == SnapshotPublication::binding_mismatch, "epoch change allowed an old lab observation");
            binding_ = restarted;
            sequence_ = 0;
            if (latest_) { latest_->store(nullptr); }
        } else if (latest_) {
            latest_->store(view);
        }
        return view;
    }

    void observe(TimePoint sampled_at, TimePoint received_at, std::optional<Words> words, bool optional_block_failed = false) {
        using namespace domain;
        using namespace std::chrono_literals;
        constexpr PointKey grid{PointId::grid_exchange_active_power};
        constexpr PointKey voltage{PointId::voltage_l1_n};
        constexpr PointKey frequency{PointId::frequency};
        // Deterministic mock profile. Register 100 represents signed zero W.
        const PointReading power = words ? PointReading{PointQuality::good, static_cast<double>((*words)[0]) - 100.0, sampled_at}
                                         : PointReading{PointQuality::communication_error, {}, {}};
        const PointReading volts = words ? PointReading{PointQuality::good, static_cast<double>((*words)[1]) / 10.0, sampled_at}
                                         : PointReading{PointQuality::communication_error, {}, {}};
        std::vector<PointSample> samples{{grid, power}, {voltage, volts}};
        if (optional_block_failed) { samples.push_back({frequency, {PointQuality::configuration_error, {}, {}}}); }
        const auto view = publish(received_at, std::move(samples));
        const auto expected = !words ? SnapshotQuality::unavailable : (optional_block_failed ? SnapshotQuality::partial : SnapshotQuality::good);
        require(view->quality(received_at, 1s) == expected, "unexpected snapshot quality");
        const auto observed_power = view->read(grid, received_at, 1s);
        const auto observed_voltage = view->read(voltage, received_at, 1s);
        require(observed_power && observed_power->quality == power.quality && observed_power->value == power.value &&
            observed_voltage && observed_voltage->quality == volts.quality && observed_voltage->value == volts.value,
            "canonical lab observation mismatch");
        if (optional_block_failed) {
            const auto optional = view->read(frequency, received_at, 1s);
            require(optional && optional->quality == PointQuality::configuration_error && !optional->value,
                "missing quality of failed optional block");
        }
        if (words) {
            const auto stale = view->read(grid, received_at + 2s, 1s);
            require(stale && stale->quality == PointQuality::stale && !stale->value && stale->sampled_at == sampled_at,
                "aged lab sample retained a usable value");
        }
    }

private:
    static void require(bool condition, const char* message) {
        if (!condition) { throw std::runtime_error(message); }
    }

    domain::DeviceSnapshotBinding binding_;
    domain::DeviceSnapshotSlot slot_;
    Latest* latest_;
    std::uint64_t sequence_{};
    unsigned observations_{};
};

}  // namespace sbk::edge::lab
