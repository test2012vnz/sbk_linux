#include <sbk_edge/manager/confirmed_event_projection.hpp>
#include <sbk_edge/manager/config_owner.hpp>

#include <limits>
#include <span>

namespace sbk::edge::manager {

namespace obs = observability;

obs::JournalError EventJournalWriter::append(const obs::Event& event, obs::AppendReceipt& receipt) noexcept {
    return journal_.append(std::span{&event, 1}, receipt);
}

ConfirmationCapture ConfirmedObservation::capture(const OwnerResult& result, std::optional<std::int64_t> observed_utc_ms,
                                                  std::optional<ConfirmedObservation>& observation) noexcept {
    observation.reset();
    if (result.action != OwnerAction::confirm || result.outcome != OwnerOutcome::saved) {
        return ConfirmationCapture::ignored;
    }
    if (result.store_outcome != storage::StoreOutcome::saved || result.file_error != platform::FileError::none ||
        result.store_state != storage::StoreState::ready || !result.version || result.version->revision == 0 ||
        !observed_utc_ms || *observed_utc_ms < 0) {
        return ConfirmationCapture::invalid;
    }
    observation = ConfirmedObservation{result.version->revision, *observed_utc_ms};
    return ConfirmationCapture::observed;
}

ProjectionOffer ConfirmedEventProjection::offer(const ConfirmedObservation& observation) noexcept {
    // ConfigVersion::generation_id is opaque 128-bit identity, not a counter.
    return offer_event({obs::EventSource::manager, obs::EventCode::config_applied, obs::Severity::info,
        observation.observed_utc_ms_, observation.revision_, std::nullopt});
}

ProjectionOffer ConfirmedEventProjection::offer_alarm(const obs::AlarmTransition& transition) noexcept {
    if (transition.source != obs::EventSource::manager || transition.condition != obs::AlarmCondition::config_apply ||
        !transition.observed_utc_ms || *transition.observed_utc_ms < 0 ||
        !transition.revision || *transition.revision == 0 || transition.generation) {
        return ProjectionOffer::invalid;
    }
    return offer_event({transition.source,
        transition.active ? obs::EventCode::alarm_raised : obs::EventCode::alarm_cleared,
        transition.active ? obs::Severity::warning : obs::Severity::info,
        *transition.observed_utc_ms, transition.revision, std::nullopt, transition.condition});
}

ProjectionOffer ConfirmedEventProjection::offer_event(const obs::Event& event) noexcept {
    if (!accepting_ || fence_ != obs::JournalError::none || pending_) {
        if (dropped_ != std::numeric_limits<std::uint64_t>::max()) { ++dropped_; }
        if (!accepting_) { return ProjectionOffer::stopped; }
        return fence_ != obs::JournalError::none ? ProjectionOffer::fenced : ProjectionOffer::full;
    }
    pending_ = event;
    return ProjectionOffer::queued;
}

ProjectionFlushResult ConfirmedEventProjection::flush_once(ProjectionWriter& writer) noexcept {
    if (fence_ != obs::JournalError::none) { return {ProjectionFlush::fenced, fence_, std::nullopt}; }
    if (!pending_) { return {}; }
    obs::AppendReceipt receipt;
    auto status = writer.append(*pending_, receipt);
    if (status == obs::JournalError::none) {
        if (receipt.first_sequence != 0 && receipt.first_sequence == receipt.last_sequence) {
            pending_.reset();
            return {ProjectionFlush::written, obs::JournalError::none, receipt.first_sequence};
        }
        status = obs::JournalError::commit_unknown;
    }
    if (status == obs::JournalError::busy || status == obs::JournalError::capacity) {
        return {ProjectionFlush::deferred, status, std::nullopt};
    }
    fence_ = status;
    return {ProjectionFlush::fenced, status, std::nullopt};
}

}  // namespace sbk::edge::manager
