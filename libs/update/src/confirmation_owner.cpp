#include <sbk_edge/update/confirmation_owner.hpp>
#include "clock_support.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update {
namespace {
using Phase = ConfirmationPhase;
using Reason = ConfirmationReason;
using Outcome = TrialJournalOutcome;
struct Failure { Reason reason; };
[[noreturn]] void fail(Reason reason) { throw Failure{reason}; }
bool present(const Identity& id) { return std::any_of(id.begin(), id.end(), [](auto byte) { return byte != 0; }); }
bool stored(Outcome value) { return value == Outcome::saved || value == Outcome::no_change; }
bool valid_observation(const BackendObservation& value) {
    const auto phase = static_cast<int>(value.phase);
    if (!value.admitted || !present(value.current_boot) || value.binding.slot.size() > 32 || value.max_attempts < 1 ||
        value.max_attempts > 32 || value.binding.attempt > value.max_attempts || phase < 1 || phase > 6 ||
        present(value.operation) != (value.phase != BackendPhase::trial)) { return false; }
    try { const TrialHealthGate valid(value.binding, value.policy, value.begin); }
    catch (const std::invalid_argument&) { return false; }
    return true;
}
}
class ConfirmationOwner::Impl {
public:
    Impl(TrialJournal& state, UpdateBackend& port, const UpdateClock& source, UpdateOperationIds& ids,
        ConfirmationOptions opts, std::stop_token cancellation)
        : journal(state), backend(port), clock(source), operations(ids), options(opts), stop(cancellation) {
        if (opts.operation_budget_ms < 10 || opts.operation_budget_ms > 1000 || opts.retry_backoff_ms < 100 || opts.retry_backoff_ms > 60000 ||
            opts.max_confirm_calls < 1 || opts.max_confirm_calls > 16 || opts.max_rollback_calls < 1 || opts.max_rollback_calls > 16) {
            throw std::invalid_argument("confirmation_options");
        }
    }
    ConfirmationReport result(Phase phase, Reason reason) {
        status = {phase, reason, health, last_storage, confirm_calls, rollback_calls, journal.current()};
        return status;
    }
    template<class Fn> ConfirmationReport guarded(Fn fn) {
        try { if (stop.stop_requested()) { fail(Reason::cancelled); } return fn(); }
        catch (const Failure& error) {
            gate.reset(); health = {};
            defer_retry();
            if (journal.state() != TrialJournalState::ready) { loaded = false; }
            return result(error.reason == Reason::cancelled ? Phase::cancelled : Phase::needs_reconcile, error.reason);
        } catch (...) {
            gate.reset(); health = {};
            defer_retry();
            if (journal.state() != TrialJournalState::ready) { loaded = false; }
            return result(Phase::needs_reconcile, Reason::backend_unavailable);
        }
    }
    ClockPair now() const {
        if (stop.stop_requested()) { fail(Reason::cancelled); }
        const auto value = clock.now();
        if (!value || !detail::valid_clock(*value)) { fail(Reason::clock_unavailable); }
        if (previous_clock && (value->monotonic_ms < previous_clock->monotonic_ms || value->boottime_ms < previous_clock->boottime_ms)) { clock_failed = true; }
        if (clock_failed) { fail(Reason::clock_unavailable); }
        previous_clock = value;
        return *value;
    }
    void defer_retry() noexcept {
        const auto value = clock.now();
        if (value && detail::valid_clock(*value)) {
            next_effect = std::max(next_effect, value->monotonic_ms + options.retry_backoff_ms);
            next_poll = std::max(next_poll, next_effect);
        }
    }
    UpdateWindow window(std::int64_t limit = 0) const {
        const auto issued = now();
        auto deadline = std::min(detail::max_clock_ms, issued.monotonic_ms + options.operation_budget_ms);
        if (limit) { deadline = std::min(deadline, limit); }
        UpdateWindow value{clock, issued, deadline, record && record->trial ? record->trial->policy.suspend_ms : 5, stop};
        if (!value.live()) { fail(Reason::backend_unavailable); }
        return value;
    }
    BackendObservation inspect() {
        const auto budget = window();
        const auto value = backend.inspect(budget);
        const auto current = now();
        next_poll = current.monotonic_ms + options.retry_backoff_ms;
        if (!budget.live() || value.sampled_ms < budget.issued.monotonic_ms || value.sampled_ms > current.monotonic_ms) { fail(Reason::backend_unavailable); }
        if (!valid_observation(value)) { fail(Reason::context_mismatch); }
        return value;
    }
    bool same(const BackendObservation& value) const {
        return record && record->trial && record->trial->binding == value.binding && record->trial->policy == value.policy && record->trial->begin == value.begin;
    }
    void make_gate() {
        gate.reset(); health = {};
        if (!no_effect_operation && record && record->trial && (record->trial->phase == TrialPhase::trial || record->trial->phase == TrialPhase::confirm_intent)) {
            gate = std::make_unique<TrialHealthGate>(record->trial->binding, record->trial->policy, record->trial->begin);
        }
    }
    void adopt(std::shared_ptr<const TrialJournalSnapshot> value, bool reset_gate) {
        const bool changed = !record || !record->trial || !value->trial || record->trial->binding != value->trial->binding;
        if (changed || record->trial->policy != value->trial->policy || record->trial->begin != value->trial->begin ||
            record->trial->operation != value->trial->operation) { no_effect_operation.reset(); }
        if (changed) { confirm_calls = rollback_calls = 0; next_effect = next_poll = 0; }
        record = std::move(value); loaded = true;
        if (reset_gate || changed) { make_gate(); }
    }
    void accept(const TrialJournalResult& value) {
        last_storage = value.outcome;
        if (!stored(value.outcome) || !value.snapshot) {
            loaded = false; gate.reset();
            fail(value.outcome == Outcome::conflict || value.outcome == Outcome::busy || value.outcome == Outcome::invalid_input
                ? Reason::context_mismatch : Reason::storage_failed);
        }
        adopt(value.snapshot, false);
    }
    void load() {
        loaded = false; gate.reset(); health = {};
        const auto value = journal.open(); last_storage = value.outcome;
        if (value.outcome == Outcome::empty) { fail(Reason::not_initialized); }
        if (value.outcome != Outcome::loaded || !value.snapshot) { fail(Reason::storage_failed); }
        adopt(value.snapshot, true);
    }
    Identity new_operation(std::int64_t expiry = 0) {
        const auto budget = window(expiry);
        const auto value = operations.next(budget);
        if (!budget.live() || !value || !present(*value) || (record && record->trial && *value == record->trial->operation)) { fail(Reason::operation_id_unavailable); }
        return *value;
    }
    bool receipt(const BackendObservation& value) {
        if (!same(value)) { fail(Reason::context_mismatch); }
        const auto current_phase = record->trial->phase;
        if (no_effect_operation && value.phase != BackendPhase::not_applied) { fail(Reason::context_mismatch); }
        if (value.phase == BackendPhase::not_applied) {
            if (current_phase != TrialPhase::confirm_intent || value.operation != record->trial->operation ||
                value.current_boot != value.binding.boot || value.rollback_permitted) { fail(Reason::context_mismatch); }
            // Root owns the durable physical outcome. The request journal keeps
            // its exact intent; neither confirmed nor rolled_back is invented.
            no_effect_operation = value.operation; gate.reset(); health = {}; result(Phase::not_applied, Reason::not_applied); return true;
        }
        if (current_phase == TrialPhase::confirm_intent || current_phase == TrialPhase::confirmed) {
            if (value.phase == BackendPhase::confirmed && value.operation == record->trial->operation) {
                if (current_phase == TrialPhase::confirm_intent) { accept(journal.transition(*record, TrialPhase::confirmed, value.operation)); }
                gate.reset(); health = {}; result(Phase::confirmed, Reason::receipt_verified); return true;
            }
            if (current_phase == TrialPhase::confirmed) { fail(Reason::context_mismatch); }
        }
        if (current_phase == TrialPhase::rollback_intent || current_phase == TrialPhase::rolled_back) {
            if (value.phase == BackendPhase::rolled_back && value.operation == record->trial->operation && value.current_boot != value.binding.boot) {
                if (current_phase == TrialPhase::rollback_intent) { accept(journal.transition(*record, TrialPhase::rolled_back, value.operation)); }
                gate.reset(); health = {}; result(Phase::rolled_back, Reason::receipt_verified); return true;
            }
            if (current_phase == TrialPhase::rolled_back) { fail(Reason::context_mismatch); }
        }
        return false;
    }
    bool pending(const BackendObservation& value) {
        if (value.phase != BackendPhase::confirm_pending && value.phase != BackendPhase::rollback_pending) { return false; }
        const bool expected = record->trial->operation == value.operation &&
            ((value.phase == BackendPhase::confirm_pending && record->trial->phase == TrialPhase::confirm_intent) ||
             (value.phase == BackendPhase::rollback_pending && record->trial->phase == TrialPhase::rollback_intent));
        if (!expected) { fail(Reason::context_mismatch); }
        result(value.phase == BackendPhase::rollback_pending ? Phase::rollback_requested : Phase::waiting_backend, Reason::backend_pending);
        return true;
    }
    void action_time() {
        next_effect = now().monotonic_ms + options.retry_backoff_ms;
        next_poll = next_effect;
    }
    ConfirmationReport confirm(BackendObservation value) {
        if (value.phase != BackendPhase::trial || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        if (confirm_calls >= options.max_confirm_calls) { return result(Phase::needs_reconcile, Reason::retry_exhausted); }
        health = gate->evaluate(now());
        if (health.decision != TrialDecision::eligible) { return result(Phase::waiting_health, Reason::health_wait); }
        auto operation = record->trial->operation;
        if (record->trial->phase == TrialPhase::trial) {
            operation = new_operation(health.valid_until_ms);
            health = gate->evaluate(now());
            if (health.decision != TrialDecision::eligible) { return result(Phase::waiting_health, Reason::health_wait); }
        }
        accept(journal.transition(*record, TrialPhase::confirm_intent, operation));
        // Storage may take longer than the old proof. Never carry eligibility
        // through I/O, and never accept a cached boot observation for the effect.
        value = inspect();
        if (!same(value)) { fail(Reason::context_mismatch); }
        if (receipt(value) || pending(value)) { return status; }
        if (value.phase != BackendPhase::trial || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        health = gate->evaluate(now());
        if (health.decision != TrialDecision::eligible) { return result(Phase::waiting_health, Reason::health_wait); }
        const auto budget = window(health.valid_until_ms);
        if (options.require_full_confirm_window && budget.deadline_ms - budget.issued.monotonic_ms < options.operation_budget_ms) {
            // I/O may leave a still-eligible proof with insufficient effect
            // time. Wait for fresh health, retaining this unissued intent.
            return result(Phase::waiting_health, Reason::health_wait);
        }
        action_time(); ++confirm_calls;
        (void)backend.confirm(record->trial->binding, operation, budget);
        action_time();
        value = inspect();
        if (receipt(value) || pending(value)) { return status; }
        if (value.phase != BackendPhase::trial || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        return result(Phase::waiting_backend, Reason::backend_unavailable);
    }
    ConfirmationReport rollback(BackendObservation value) {
        if (!same(value) || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        if (value.phase == BackendPhase::confirm_pending) { if (!pending(value)) { fail(Reason::context_mismatch); } return status; }
        if (value.phase == BackendPhase::rollback_pending && record->trial->phase == TrialPhase::rollback_intent) {
            if (!pending(value)) { fail(Reason::context_mismatch); } return status;
        }
        if (!value.rollback_permitted) { return result(Phase::needs_reconcile, Reason::rollback_unavailable); }
        if (value.phase != BackendPhase::trial && value.phase != BackendPhase::confirmed) { fail(Reason::context_mismatch); }
        if (rollback_calls >= options.max_rollback_calls) { return result(Phase::needs_reconcile, Reason::retry_exhausted); }
        auto operation = record->trial->operation;
        if (record->trial->phase != TrialPhase::rollback_intent) { operation = new_operation(); }
        accept(journal.transition(*record, TrialPhase::rollback_intent, operation));
        if (now().monotonic_ms < next_effect) { return result(Phase::waiting_backend, Reason::rate_limited); }
        value = inspect();
        if (receipt(value) || pending(value)) { return status; }
        if (!same(value) || value.current_boot != value.binding.boot || !value.rollback_permitted ||
            (value.phase != BackendPhase::trial && value.phase != BackendPhase::confirmed)) { fail(Reason::context_mismatch); }
        const auto budget = window();
        action_time(); ++rollback_calls;
        (void)backend.request_rollback(record->trial->binding, operation, budget);
        action_time();
        value = inspect();
        if (receipt(value) || pending(value)) { return status; }
        if ((value.phase != BackendPhase::trial && value.phase != BackendPhase::confirmed) || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        return result(Phase::waiting_backend, Reason::backend_unavailable);
    }
    ConfirmationReport drive(bool force = false, bool force_rollback = false) {
        if (!loaded || !record) { return result(Phase::needs_reconcile, Reason::not_open); }
        if (!record->trial) { return result(Phase::idle, Reason::not_initialized); }
        const auto current = now();
        if (!force && current.monotonic_ms < next_poll) {
            if (no_effect_operation && status.phase == Phase::not_applied) { return result(Phase::not_applied, Reason::not_applied); }
            if (status.phase == Phase::waiting_backend || status.phase == Phase::rollback_requested || status.phase == Phase::needs_reconcile) {
                return result(status.phase, Reason::rate_limited);
            }
            if (gate && health.decision != TrialDecision::eligible) { return result(Phase::waiting_health, Reason::health_wait); }
            return result(status.phase, Reason::rate_limited);
        }
        auto value = inspect();
        if (!same(value)) { fail(Reason::context_mismatch); }
        if (force_rollback) {
            if (receipt(value) && (record->trial->phase == TrialPhase::rolled_back || status.phase == Phase::not_applied)) { return status; }
            return rollback(std::move(value));
        }
        if (receipt(value) || pending(value)) { return status; }
        if (record->trial->phase == TrialPhase::rollback_intent) {
            if (current.monotonic_ms < next_effect) { return result(Phase::waiting_backend, Reason::rate_limited); }
            return rollback(std::move(value));
        }
        if (value.phase != BackendPhase::trial || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        if (!gate) { make_gate(); }
        health = gate->evaluate(now());
        if (health.decision == TrialDecision::rejected) { return rollback(std::move(value)); }
        if (health.decision != TrialDecision::eligible) { return result(Phase::waiting_health, Reason::health_wait); }
        if (current.monotonic_ms < next_effect) { return result(Phase::waiting_backend, Reason::rate_limited); }
        return confirm(std::move(value));
    }
    ConfirmationReport resume() { return guarded([&] { load(); return drive(true); }); }
    ConfirmationReport enroll(bool provision_empty) { return guarded([&] {
        loaded = false; gate.reset(); health = {};
        auto opened = journal.open(); last_storage = opened.outcome;
        if (opened.outcome == Outcome::empty && !provision_empty) { fail(Reason::not_initialized); }
        if (opened.outcome != Outcome::empty && opened.outcome != Outcome::loaded) { fail(Reason::storage_failed); }
        const auto value = inspect();
        if (value.phase != BackendPhase::trial || value.current_boot != value.binding.boot) { fail(Reason::context_mismatch); }
        TrialHealthGate admission(value.binding, value.policy, value.begin);
        if (admission.evaluate(now()).decision == TrialDecision::rejected) { fail(Reason::health_rejected); }
        if (opened.outcome == Outcome::empty) { accept(journal.initialize()); }
        else { adopt(opened.snapshot, true); }
        accept(journal.begin(*record, value.binding, value.policy, value.begin));
        make_gate();
        return result(Phase::waiting_health, Reason::health_wait);
    }); }
    ConfirmationReport next_attempt() { return guarded([&] {
        load();
        if (!record->trial) { fail(Reason::context_mismatch); }
        const auto value = inspect();
        if (value.phase != BackendPhase::trial || value.current_boot != value.binding.boot || value.policy != record->trial->policy) { fail(Reason::context_mismatch); }
        TrialHealthGate admission(value.binding, value.policy, value.begin);
        if (admission.evaluate(now()).decision == TrialDecision::rejected) { fail(Reason::health_rejected); }
        accept(journal.next_attempt(*record, value.binding, value.begin));
        make_gate();
        return result(Phase::waiting_health, Reason::health_wait);
    }); }
    ConfirmationReport observe(const TrialHealthProof& proof) { return guarded([&] {
        if (!loaded || !record || !record->trial) { return result(Phase::needs_reconcile, Reason::not_open); }
        if (!no_effect_operation && (record->trial->phase == TrialPhase::trial || record->trial->phase == TrialPhase::confirm_intent)) {
            if (!gate) { make_gate(); }
            health = gate->observe(proof, now());
        }
        return drive();
    }); }
    ConfirmationReport tick() { return guarded([&] {
        if (gate) { health = gate->evaluate(now()); }
        return drive();
    }); }
    ConfirmationReport request_rollback() { return guarded([&] { return drive(true, true); }); }
    TrialJournal& journal;
    UpdateBackend& backend;
    const UpdateClock& clock;
    UpdateOperationIds& operations;
    ConfirmationOptions options;
    std::stop_token stop;
    std::shared_ptr<const TrialJournalSnapshot> record;
    std::unique_ptr<TrialHealthGate> gate;
    std::optional<Identity> no_effect_operation;
    bool loaded{};
    TrialAssessment health;
    ConfirmationReport status;
    Outcome last_storage{Outcome::not_open};
    std::uint32_t confirm_calls{}, rollback_calls{};
    std::int64_t next_poll{}, next_effect{};
    mutable std::optional<ClockPair> previous_clock;
    mutable bool clock_failed{};
};
ConfirmationOwner::ConfirmationOwner(TrialJournal& journal, UpdateBackend& backend, const UpdateClock& clock, UpdateOperationIds& ids,
    ConfirmationOptions options, std::stop_token stop) : impl_(std::make_unique<Impl>(journal, backend, clock, ids, options, stop)) {}
ConfirmationOwner::~ConfirmationOwner() = default;
ConfirmationReport ConfirmationOwner::enroll(bool provision_empty) { return impl_->enroll(provision_empty); }
ConfirmationReport ConfirmationOwner::resume() { return impl_->resume(); }
ConfirmationReport ConfirmationOwner::admit_next_attempt() { return impl_->next_attempt(); }
ConfirmationReport ConfirmationOwner::observe(const TrialHealthProof& proof) { return impl_->observe(proof); }
ConfirmationReport ConfirmationOwner::tick() { return impl_->tick(); }
ConfirmationReport ConfirmationOwner::request_rollback() { return impl_->request_rollback(); }
ConfirmationReport ConfirmationOwner::report() const { return impl_->status; }
}
