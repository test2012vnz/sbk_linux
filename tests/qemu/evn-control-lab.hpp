#pragma once

#include <sbk_edge/control/site_policy_owner.hpp>
#include <sbk_edge/modbus/evn_read_tcp.hpp>
#ifdef SBK_EDGE_IEC104_LAB
#include <sbk_edge/iec104/evn_listener_ports.hpp>
#endif

#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

namespace sbk::edge::lab {

class EvnControlLab final
#ifdef SBK_EDGE_IEC104_LAB
    : public iec104::EvnCommandPort
#endif
{
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    struct Peer {
        control::CommandSource source;
        std::uint64_t session;
        bool operator==(const Peer&) const = default;
    };
#ifdef SBK_EDGE_IEC104_LAB
    using Outcome = iec104::EvnCommandPort::Outcome;
#else
    enum class Outcome { pending, committed, retired };
#endif
    using Completion = std::shared_ptr<std::atomic<Outcome>>;
    struct SolarBkLimits {
        std::uint32_t pv_w;
        control::PowerPermission pcs;
    };
    struct Report {
        control::SitePowerPolicy policy;
        unsigned accepted{}, committed{}, expired{}, revoked{};
    };

    explicit EvnControlLab(std::optional<SolarBkLimits> limits) : solarbk_limits_(limits) {}

    [[nodiscard]] Report report() const {
        const std::scoped_lock lock(mutex_);
        auto result = report_;
        result.policy = owner_.state();
        return result;
    }
    [[nodiscard]] control::SitePowerPolicy state() const {
        const std::scoped_lock lock(mutex_);
        return owner_.state();
    }
    void pause(bool paused) noexcept { paused_.store(paused); }

    [[nodiscard]] control::GridLimitContext context(bool ready) const noexcept {
        if (!ready) { return {}; }
        return {true, capacity_w, control::PowerPermission{-25000, 25000}};
    }

    void refresh(bool ready) {
        const std::scoped_lock lock(mutex_);
        (void)owner_.refresh(std::chrono::steady_clock::now(), site_context(ready));
    }

    [[nodiscard]] std::optional<modbus::EvnException> submit(Peer peer, control::SiteChange change, bool ready,
        std::optional<std::uint64_t> expected_revision = {}, Completion completion = {}) {
        const std::scoped_lock lock(mutex_);
        if (!ready) { return modbus::EvnException::unavailable; }
        const auto now = std::chrono::steady_clock::now();
        (void)owner_.refresh(now, site_context(ready));
        if ((writer_ && writer_ != peer) || scheduled_) { return modbus::EvnException::busy; }
        if (expected_revision && *expected_revision != owner_.state().grid.revision) { return modbus::EvnException::unavailable; }
        const bool new_writer = !writer_;
        if (new_writer) {
            if (generation_ == std::numeric_limits<std::uint64_t>::max()) { return modbus::EvnException::unavailable; }
            lease_ = {site_target, peer.source, ++generation_};
            if (!owner_.activate(lease_)) { return modbus::EvnException::unavailable; }
            writer_ = peer;
            next_id_ = 0;
        }
        if (next_id_ == std::numeric_limits<std::uint64_t>::max()) { return modbus::EvnException::unavailable; }
        using namespace std::chrono_literals;
        const auto expires = now + 700ms;
        const auto status = owner_.submit(lease_, ++next_id_, std::move(change), expires, now, site_context(ready));
        if (new_writer && status != control::CommandAdmission::accepted) { revoke_writer(); }
        switch (status) {
            case control::CommandAdmission::accepted:
                scheduled_ = Scheduled{now + 20ms, expires, std::move(completion)};
                ++report_.accepted;
                return std::nullopt;
            case control::CommandAdmission::priority_conflict:
            case control::CommandAdmission::dispatch_busy: return modbus::EvnException::busy;
            case control::CommandAdmission::protection_denied: return modbus::EvnException::unavailable;
            default: return modbus::EvnException::illegal_value;
        }
    }

    void close(Peer peer) {
        const std::scoped_lock lock(mutex_);
        if (writer_ == peer) { revoke_writer(); }
    }

#ifdef SBK_EDGE_IEC104_LAB
    [[nodiscard]] bool admit_iec104(std::uint64_t session, control::GridLimitChange change,
        std::uint64_t revision, Completion completion) override {
        return !submit({control::CommandSource::iec104, session}, change, true, revision, std::move(completion));
    }
    void close_iec104(std::uint64_t session) override { close({control::CommandSource::iec104, session}); }
#endif

    void tick(bool ready) {
        const std::scoped_lock lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        (void)owner_.refresh(now, site_context(ready));
        if (!scheduled_) { return; }
        const bool expired = now >= scheduled_->expires;
        if (expired || !ready) {
            (void)owner_.claim(now, {});
            finish(Outcome::retired);
            if (expired) { ++report_.expired; }
            return;
        }
        if (paused_.load() || now < scheduled_->apply_after) { return; }
        const auto state = site_context(ready);
        const auto dispatch = owner_.claim(now, state);
        const bool committed = dispatch && owner_.commit(*dispatch, now, state) == control::DispatchCompletion::current;
        if (committed) { ++report_.committed; }
        finish(committed ? Outcome::committed : Outcome::retired);
    }

private:
    struct Scheduled {
        TimePoint apply_after;
        TimePoint expires;
        Completion completion;
    };
    static constexpr control::CommandTarget site_target{{{{2}}, 1, 1, 1}, 1};
    static constexpr std::uint64_t capacity_w = 40000;
    control::SitePolicyOwner owner_{site_target, std::chrono::seconds(1), {5, 5, 4, 3, 3, 2, 1}, {1, -5000, true}};
    const std::optional<SolarBkLimits> solarbk_limits_;
    control::CommandLease lease_{};
    std::optional<Peer> writer_;
    std::uint64_t generation_{}, next_id_{};
    std::optional<Scheduled> scheduled_;
    Report report_;
    mutable std::mutex mutex_;
    std::atomic<bool> paused_{};

    [[nodiscard]] control::SitePolicyContext site_context(bool ready) const noexcept {
        const auto grid = context(ready);
        if (!ready || !solarbk_limits_) { return {grid, {}, {}}; }
        return {grid, solarbk_limits_->pv_w, solarbk_limits_->pcs};
    }

    void finish(Outcome outcome) noexcept {
        if (!scheduled_) { return; }
        if (scheduled_->completion) { scheduled_->completion->store(outcome); }
        scheduled_.reset();
    }

    void revoke_writer() noexcept {
        const bool revoked = scheduled_.has_value() || owner_.state().external.has_value();
        (void)owner_.revoke(lease_);
        writer_.reset();
        finish(Outcome::retired);
        if (revoked) { ++report_.revoked; }
    }
};

}  // namespace sbk::edge::lab
