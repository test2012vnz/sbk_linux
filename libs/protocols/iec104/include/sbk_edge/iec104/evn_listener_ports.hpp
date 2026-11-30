#pragma once

#include <sbk_edge/control/site_policy_owner.hpp>
#include <sbk_edge/iec104/evn_archive.hpp>

#include <atomic>
#include <functional>
#include <memory>

namespace sbk::edge::iec104 {

using UtcSource = std::function<std::optional<std::uint64_t>()>;

class EvnCommandPort {
public:
    enum class Outcome { pending, committed, retired };
    using Completion = std::shared_ptr<std::atomic<Outcome>>;
    virtual ~EvnCommandPort() = default;
    [[nodiscard]] virtual control::SitePowerPolicy state() const = 0;
    [[nodiscard]] virtual control::GridLimitContext context(bool ready) const noexcept = 0;
    [[nodiscard]] virtual bool admit_iec104(std::uint64_t session, control::GridLimitChange,
        std::uint64_t expected_revision, Completion) = 0;
    virtual void close_iec104(std::uint64_t session) = 0;
};

class EvnArchiveFeed {
public:
    using Clock = std::chrono::steady_clock;
    virtual ~EvnArchiveFeed() = default;
    [[nodiscard]] virtual EvnArchiveStation station() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::uint64_t> cutoff() const = 0;
    [[nodiscard]] virtual bool capture_due(Clock::time_point) const noexcept = 0;
    virtual void capture(const northbound::EvnProjection&, Clock::time_point) = 0;
    [[nodiscard]] virtual std::shared_ptr<const EvnArchiveSample> head() const noexcept = 0;
    virtual void accepted(std::uint64_t sequence) noexcept = 0;
};

}  // namespace sbk::edge::iec104
