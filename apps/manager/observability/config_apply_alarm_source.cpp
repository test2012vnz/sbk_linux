#include <sbk_edge/manager/config_apply_alarm_source.hpp>

#include <limits>
#include <utility>

namespace sbk::edge::manager {

ConfigApplyAlarmSample ConfigApplyAlarmSource::capture(const OwnerStatus* status,
    const storage::ConfigVersion* version, bool authoritative, std::int64_t observed_mono_ms,
    std::optional<std::int64_t> trusted_utc_ms) {
    ConfigApplyAlarmSample sample;
    sample.observation = {observability::EventSource::manager, observability::AlarmCondition::config_apply,
                          observability::ConditionObservation::unavailable, observed_mono_ms, {}, {}, {}};
    if (version && version->revision != 0) { sample.version = *version; }
    if (!status || !sample.version || !authoritative || !trusted_utc_ms || *trusted_utc_ms < 0 ||
        status->lifecycle != OwnerLifecycle::running || status->worker_exited ||
        status->readiness != ConfigReadiness::ready || status->source_maintenance ||
        (status->reset.phase != ResetRunPhase::idle && status->reset.phase != ResetRunPhase::completed)) {
        return sample;
    }
    if (status->apply_phase == ApplyPhase::failed) {
        sample.observation.state = observability::ConditionObservation::active;
    } else if (status->apply_phase == ApplyPhase::applied) {
        sample.observation.state = observability::ConditionObservation::clear;
    } else {
        return sample;
    }
    sample.observation.observed_utc_ms = *trusted_utc_ms;
    sample.observation.revision = version->revision;
    return sample;
}

MailboxOffer AlarmSampleMailbox::try_offer(const ConfigApplyAlarmSample& sample) {
    std::lock_guard lock{mutex_};
    if (closed_ || pending_) {
        if (dropped_ != std::numeric_limits<std::uint64_t>::max()) { ++dropped_; }
        return closed_ ? MailboxOffer::closed : MailboxOffer::full;
    }
    pending_ = sample;
    return MailboxOffer::queued;
}

bool AlarmSampleMailbox::try_take(std::optional<ConfigApplyAlarmSample>& sample) {
    std::lock_guard lock{mutex_};
    sample = std::move(pending_);
    pending_.reset();
    return sample.has_value();
}

void AlarmSampleMailbox::close() {
    std::lock_guard lock{mutex_};
    closed_ = true;
}

std::uint64_t AlarmSampleMailbox::dropped_events() const {
    std::lock_guard lock{mutex_};
    return dropped_;
}

bool AlarmSampleMailbox::has_pending() const {
    std::lock_guard lock{mutex_};
    return pending_.has_value();
}

}  // namespace sbk::edge::manager
