#include "config_apply_state.hpp"

#include <algorithm>

namespace sbk::edge::manager {
std::optional<OwnerId> parse_owner_id(std::string_view text) noexcept {
    if (text.size() != 32) { return {}; }
    OwnerId id{}; std::copy(text.begin(), text.end(), id.begin());
    return valid_owner_id(id) ? std::optional{id} : std::nullopt;
}
bool valid_owner_id(const OwnerId& id) noexcept {
    return std::all_of(id.begin(), id.end(), [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); }) &&
        std::any_of(id.begin(), id.end(), [](char ch) { return ch != '0'; });
}
std::string_view id_text(const OwnerId& id) noexcept { return {id.data(), id.size()}; }
namespace detail {
std::optional<std::size_t> participant_index(Participant p) noexcept {
    if (p == Participant::site) { return 0; }
    if (p == Participant::network) { return 1; }
    return {};
}
void ApplyState::reset(ApplyPhase next) noexcept {
    phase = next; reason = ApplyReason::none; id = {}; target.reset();
    evidence = {{{Participant::site}, {Participant::network}}};
}
void ApplyState::begin(OwnerId owner, OwnerId apply, const storage::ConfigVersion& version,
                       std::chrono::steady_clock::time_point expires) {
    reset(ApplyPhase::applying); instance = owner; id = apply; target = version; deadline = expires;
    for (std::size_t i = 0; i < evidence.size(); ++i) {
        evidence[i].session_epoch = *sessions[i]; evidence[i].phase = ApplyPhase::applying;
    }
}
void ApplyState::fail(ApplyReason why) noexcept {
    phase = ApplyPhase::failed; reason = why;
    for (auto& slot : evidence) {
        if (slot.phase != ApplyPhase::applied) { slot.phase = ApplyPhase::failed; slot.reason = why; }
    }
}
bool ApplyState::expire(std::chrono::steady_clock::time_point now) noexcept {
    if (phase == ApplyPhase::applying && now >= deadline) { fail(ApplyReason::expired); return true; }
    return false;
}
bool lifetimes_live(const std::array<std::shared_ptr<const ParticipantLifetime>, 2>& lifetimes,
                    ParticipantLifetime::Time now) noexcept {
    return std::all_of(lifetimes.begin(), lifetimes.end(), [&](const auto& lifetime) { return !lifetime || lifetime->valid(now); });
}
bool ApplyState::sessions_live(std::chrono::steady_clock::time_point now) const noexcept {
    return std::all_of(sessions.begin(), sessions.end(), [](const auto& session) { return session.has_value(); }) && lifetimes_live(lifetimes, now);
}
bool ApplyState::receive(const ApplyReceipt& r, std::chrono::steady_clock::time_point now) noexcept {
    const auto index = participant_index(r.participant);
    if (!index || phase != ApplyPhase::applying || now >= deadline || r.manager_instance != instance || r.apply_id != id ||
        !target || r.version != *target || !sessions_live(now) || r.session_epoch != *sessions[*index] || r.sequence == 0) { return false; }
    auto& slot = evidence[*index];
    if (slot.phase == ApplyPhase::applied || r.sequence <= slot.sequence ||
        (r.outcome != ReceiptOutcome::accepted && r.outcome != ReceiptOutcome::applied && r.outcome != ReceiptOutcome::failed)) { return false; }
    slot.sequence = r.sequence; slot.received_at = now;
    if (r.outcome == ReceiptOutcome::failed) { fail(ApplyReason::participant_failed); return true; }
    if (r.outcome == ReceiptOutcome::applied) { slot.phase = ApplyPhase::applied; }
    if (std::all_of(evidence.begin(), evidence.end(), [](const auto& e) { return e.phase == ApplyPhase::applied; })) { phase = ApplyPhase::applied; }
    return true;
}
}
}
