#pragma once

#include <sbk_edge/northbound/evn_telemetry.hpp>
#include <sbk_edge/observability/alarm_lifecycle.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <variant>

namespace sbk::edge::manager {

using Mx05Clock = std::chrono::steady_clock;
inline constexpr observability::AlarmRule mx05_production_rule{1, 1, 1, 75, 70, 1000, 2000, 800, 600};
inline constexpr std::size_t mx05_command_limit = 8;

struct Mx05Reading {
    northbound::EvnCapture capture;
    Mx05Clock::time_point oldest, newest;
    float kilowatts{};
};

class Mx05TelemetryInput final {
public:
    [[nodiscard]] std::optional<observability::AlarmLifecycleEvent> update(observability::AlarmLifecycle&,
        const std::optional<northbound::EvnProjection>&, Mx05Clock::time_point now) noexcept;
    [[nodiscard]] const std::optional<Mx05Reading>& reading() const noexcept { return reading_; }

private:
    void unavailable(observability::AlarmLifecycle&, Mx05Clock::time_point now) noexcept;
    std::optional<northbound::EvnCapture> watermark_;
    std::optional<observability::AlarmSample> last_sample_;
    std::optional<Mx05Reading> reading_;
};

struct Mx05Ack {
    domain::RuntimeEpoch manager_epoch;
    observability::AlarmRuleId rule{};
    observability::AlarmOccurrenceId occurrence{};
};

enum class Mx05CommandResult { accepted, already_acknowledged, forbidden, stale_manager, occurrence_not_active,
    deadline_expired, busy, stopped, storage_unavailable };

struct Mx05AlarmView {
    domain::RuntimeEpoch manager_epoch;
    std::optional<Mx05Reading> reading;
    std::optional<observability::AlarmOccurrence> active;
    std::optional<observability::AlarmLifecycleEvent> last_event;
    std::uint64_t raised{}, acknowledged{}, cleared{};
    std::size_t queue_depth{}, queue_peak{};
    bool maintenance{}, running{};
};

// The worker is the only caller of AlarmLifecycle. A query must honor the
// supplied deadline. The actor is fixed by the trusted LAB composition.
class Mx05AlarmService final {
public:
    using Poll = std::function<std::optional<northbound::EvnProjection>(Mx05Clock::time_point)>;
    using AckAdmission = std::variant<Mx05CommandResult, std::future<Mx05CommandResult>>;

    Mx05AlarmService(domain::RuntimeEpoch, std::optional<observability::AlarmActorId>, Poll,
        std::optional<std::filesystem::path> store = std::nullopt);
    ~Mx05AlarmService();
    Mx05AlarmService(const Mx05AlarmService&) = delete;
    Mx05AlarmService& operator=(const Mx05AlarmService&) = delete;

    [[nodiscard]] Mx05AlarmView view() const;
    [[nodiscard]] Mx05CommandResult acknowledge(Mx05Ack, Mx05Clock::time_point deadline);
    // The local adapter resolves and authorizes this actor through its trusted bootstrap table.
    [[nodiscard]] AckAdmission queue_ack(Mx05Ack, observability::AlarmActorId, Mx05Clock::time_point deadline);
    [[nodiscard]] Mx05CommandResult set_maintenance(bool, Mx05Clock::time_point deadline);
    void stop();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::manager
