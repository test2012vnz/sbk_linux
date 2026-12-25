#include <sbk_edge/net_agent/uplink_failover.hpp>

#include <algorithm>
#include <set>
#include <utility>

namespace sbk::edge::net_agent {
namespace {

bool valid_uplink_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64) {
        return false;
    }
    return std::all_of(id.begin(), id.end(), [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
    });
}

}  // namespace

UplinkFailoverController::UplinkFailoverController(
    std::vector<UplinkDefinition> uplinks, FailoverPolicy policy)
    : policy_(policy) {
    if (!policy_.valid() || uplinks.empty()) {
        return;
    }
    std::set<std::string> seen;
    uplinks_.reserve(uplinks.size());
    for (auto& def : uplinks) {
        if (!valid_uplink_id(def.id) || !seen.insert(def.id).second) {
            uplinks_.clear();
            return;
        }
        TrackedUplink tracked;
        tracked.def = std::move(def);
        uplinks_.push_back(std::move(tracked));
    }
    std::sort(uplinks_.begin(), uplinks_.end(), [](const TrackedUplink& a, const TrackedUplink& b) {
        if (a.def.priority != b.def.priority) {
            return a.def.priority < b.def.priority;
        }
        return a.def.id < b.def.id;
    });
    valid_ = true;
}

UplinkFailoverController::TrackedUplink* UplinkFailoverController::find_uplink(std::string_view id) noexcept {
    for (auto& item : uplinks_) {
        if (item.def.id == id) {
            return &item;
        }
    }
    return nullptr;
}

const UplinkFailoverController::TrackedUplink* UplinkFailoverController::best_healthy_uplink() const noexcept {
    // uplinks_ is already sorted by (priority ASC, id ASC).
    for (const auto& item : uplinks_) {
        if (item.def.enabled && item.state == UplinkState::healthy) {
            return &item;
        }
    }
    return nullptr;
}

FailoverDecision UplinkFailoverController::evaluate_sample(const UplinkHealthSample& sample) {
    FailoverDecision decision{};
    if (!valid_) {
        return decision;
    }
    auto* target = find_uplink(sample.uplink_id);
    if (!target || !target->def.enabled) {
        return decision;
    }
    // Reject monotonic clock regressions on the same uplink.
    if (target->has_sample && sample.sampled_at_ms < target->last_sample.sampled_at_ms) {
        return decision;
    }

    const auto now = sample.sampled_at_ms;
    const auto layer = sample.failure_layer(policy_.require_service_reachability);
    const bool ok = layer == HealthFailureLayer::none;
    const auto prev_state = target->state;

    target->last_sample = sample;
    target->has_sample = true;
    target->failure_layer = layer;

    if (ok) {
        target->fault_started_ms.reset();
        switch (target->state) {
            case UplinkState::healthy:
                break;
            case UplinkState::degraded:
                // Short glitch cleared before fail_confirm_ms: restore healthy without failover.
                target->state = UplinkState::healthy;
                target->state_since_ms = now;
                ++target->transitions;
                ++revision_;
                break;
            case UplinkState::unavailable:
                target->state = UplinkState::recovering;
                target->recover_started_ms = now;
                target->state_since_ms = now;
                ++target->transitions;
                ++revision_;
                break;
            case UplinkState::recovering:
                if (target->recover_started_ms &&
                    (now - *target->recover_started_ms) >= policy_.recover_confirm_ms) {
                    target->state = UplinkState::healthy;
                    target->recover_started_ms.reset();
                    target->state_since_ms = now;
                    ++target->transitions;
                    ++revision_;
                }
                break;
        }
    } else {
        target->recover_started_ms.reset();
        switch (target->state) {
            case UplinkState::unavailable:
                break;
            case UplinkState::recovering:
                // Flap during recovery window: drop straight back to unavailable.
                target->state = UplinkState::unavailable;
                target->state_since_ms = now;
                ++target->transitions;
                ++revision_;
                break;
            case UplinkState::healthy:
                target->state = UplinkState::degraded;
                target->fault_started_ms = now;
                target->state_since_ms = now;
                ++target->transitions;
                ++revision_;
                break;
            case UplinkState::degraded:
                if (target->fault_started_ms &&
                    (now - *target->fault_started_ms) >= policy_.fail_confirm_ms) {
                    target->state = UplinkState::unavailable;
                    target->state_since_ms = now;
                    ++target->transitions;
                    ++revision_;
                }
                break;
        }
    }

    // Determine whether an uplink selection change is required.
    const auto* best = best_healthy_uplink();
    const TrackedUplink* current = active_uplink_id_ ? find_uplink(*active_uplink_id_) : nullptr;

    if (!current) {
        if (best) {
            decision.switch_required = true;
            decision.to_uplink_id = best->def.id;
            decision.trigger_layer = HealthFailureLayer::none;
            decision.fault_started_at_ms = now;
            decision.detect_ms = 0;
        }
        return decision;
    }

    // Active uplink confirmed down -> emergency failover (bypasses switch cooldown).
    if (current->state == UplinkState::unavailable) {
        decision.switch_required = true;
        decision.emergency_failover = true;
        decision.from_uplink_id = current->def.id;
        decision.trigger_layer = current->failure_layer;
        if (current->fault_started_ms) {
            decision.fault_started_at_ms = *current->fault_started_ms;
            decision.detect_ms = now >= *current->fault_started_ms ? (now - *current->fault_started_ms) : 0;
        } else {
            decision.fault_started_at_ms = now;
            decision.detect_ms = 0;
        }
        if (best) {
            decision.to_uplink_id = best->def.id;
        } else {
            decision.entered_local_only = true;
        }
        return decision;
    }

    // Active uplink is healthy, check optional preemption to a higher-priority healthy uplink.
    if (policy_.preempt_higher_priority && current->state == UplinkState::healthy &&
        best && best->def.id != current->def.id && best->def.priority < current->def.priority) {
        const bool cooldown_elapsed = !last_switch_completed_ms_.has_value() ||
            (now >= *last_switch_completed_ms_ &&
             (now - *last_switch_completed_ms_) >= policy_.switch_cooldown_ms);
        if (cooldown_elapsed) {
            decision.switch_required = true;
            decision.from_uplink_id = current->def.id;
            decision.to_uplink_id = best->def.id;
            decision.trigger_layer = HealthFailureLayer::none;
            decision.fault_started_at_ms = now;
            decision.detect_ms = 0;
        }
    }

    (void)prev_state;
    return decision;
}

std::uint64_t UplinkFailoverController::begin_switch(
    const FailoverDecision& decision, std::uint64_t now_ms) {
    ++uplink_epoch_;
    ++transition_seq_;
    ++revision_;
    mode_ = NetworkConnectivityMode::degraded_switching;
    vpn_ready_ = false;
    app_connected_ = false;

    FailoverStageTimings timing{};
    timing.transition_id = transition_seq_;
    timing.uplink_epoch = uplink_epoch_;
    timing.from_uplink_id = decision.from_uplink_id.value_or("");
    timing.to_uplink_id = decision.to_uplink_id.value_or("");
    timing.trigger_layer = decision.trigger_layer;
    timing.fault_detected_at_ms = decision.fault_started_at_ms;
    timing.switch_started_at_ms = now_ms;
    timing.detect_ms = decision.detect_ms;
    timing.vpn_target_ms = policy_.vpn_recovery_target_ms;
    last_transition_ = std::move(timing);
    return uplink_epoch_;
}

void UplinkFailoverController::complete_uplink_switch(
    std::uint64_t uplink_epoch,
    std::optional<std::string_view> new_active_uplink,
    bool route_applied,
    std::uint64_t now_ms) {
    if (uplink_epoch != uplink_epoch_) {
        return;
    }
    ++revision_;
    last_switch_completed_ms_ = now_ms;
    if (route_applied && new_active_uplink && !new_active_uplink->empty()) {
        active_uplink_id_ = std::string(*new_active_uplink);
        mode_ = NetworkConnectivityMode::online;
    } else {
        active_uplink_id_.reset();
        mode_ = NetworkConnectivityMode::local_only;
    }
    if (last_transition_ && last_transition_->uplink_epoch == uplink_epoch) {
        last_transition_->to_uplink_id = active_uplink_id_.value_or("");
        last_transition_->uplink_switch_ms = now_ms >= last_transition_->switch_started_at_ms
            ? (now_ms - last_transition_->switch_started_at_ms)
            : 0;
    }
}

void UplinkFailoverController::set_vpn_guard_closed(bool closed) noexcept {
    if (vpn_guard_closed_ != closed) {
        vpn_guard_closed_ = closed;
        ++revision_;
    }
}

bool UplinkFailoverController::record_vpn_ready(std::uint64_t uplink_epoch, std::uint64_t now_ms) {
    if (uplink_epoch == 0 || uplink_epoch != uplink_epoch_ || mode_ != NetworkConnectivityMode::online) {
        return false;
    }
    vpn_ready_ = true;
    vpn_guard_closed_ = false;
    ++revision_;
    if (last_transition_ && last_transition_->uplink_epoch == uplink_epoch &&
        !last_transition_->vpn_ready_ms.has_value()) {
        const auto base_ms = last_transition_->switch_started_at_ms +
                             last_transition_->uplink_switch_ms.value_or(0);
        last_transition_->vpn_ready_ms = now_ms >= base_ms ? (now_ms - base_ms) : 0;
    }
    return true;
}

bool UplinkFailoverController::record_app_recovered(std::uint64_t uplink_epoch, std::uint64_t now_ms) {
    if (uplink_epoch == 0 || uplink_epoch != uplink_epoch_ || mode_ != NetworkConnectivityMode::online) {
        return false;
    }
    app_connected_ = true;
    ++revision_;
    if (last_transition_ && last_transition_->uplink_epoch == uplink_epoch &&
        !last_transition_->app_recover_ms.has_value()) {
        last_transition_->app_recover_ms = now_ms >= last_transition_->switch_started_at_ms
            ? (now_ms - last_transition_->switch_started_at_ms)
            : 0;
    }
    return true;
}

NetworkStatusSnapshot UplinkFailoverController::snapshot() const {
    NetworkStatusSnapshot snap{};
    snap.revision = revision_;
    snap.uplink_epoch = uplink_epoch_;
    snap.mode = mode_;
    snap.active_uplink_id = active_uplink_id_;
    snap.lan_preserved = true;
    snap.lan_reset_count = 0;
    snap.vpn_guard_closed = vpn_guard_closed_;
    snap.vpn_ready = vpn_ready_;
    snap.app_connected = app_connected_;
    snap.last_transition = last_transition_;
    snap.uplinks.reserve(uplinks_.size());
    for (const auto& item : uplinks_) {
        UplinkStatusEntry entry{};
        entry.id = item.def.id;
        entry.kind = item.def.kind;
        entry.priority = item.def.priority;
        entry.enabled = item.def.enabled;
        entry.active = active_uplink_id_.has_value() && *active_uplink_id_ == item.def.id;
        entry.state = item.state;
        entry.failure_layer = item.failure_layer;
        entry.last_sample = item.last_sample;
        entry.state_since_ms = item.state_since_ms;
        entry.transitions = item.transitions;
        snap.uplinks.push_back(std::move(entry));
    }
    return snap;
}

}  // namespace sbk::edge::net_agent
