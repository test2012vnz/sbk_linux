#include <sbk_edge/update/ota_update_coordinator.hpp>

namespace sbk::edge::update {
namespace {
bool fatal_health(const TrialHealthGateInput& gate) { return gate.health_deadline_exceeded || gate.required_capability_missing; }
}  // namespace

OtaUpdateCoordinator::OtaUpdateCoordinator(OtaJobService& job_service, ConfirmationOwner* confirmation_owner)
    : jobs_(job_service), owner_(confirmation_owner) {}

void OtaUpdateCoordinator::set_confirmation_owner(ConfirmationOwner* confirmation_owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    owner_ = confirmation_owner;
}

#define SBK_FORWARD(call) \
    std::lock_guard<std::mutex> lock(mutex_); \
    return jobs_.call

JobApiResponse OtaUpdateCoordinator::submit_job(const OtaJobOffer& offer, std::int64_t now_ms) { SBK_FORWARD(submit_job(offer, now_ms)); }
JobApiResponse OtaUpdateCoordinator::begin_download(std::string_view job_id, std::int64_t now_ms) { SBK_FORWARD(begin_download(job_id, now_ms)); }
JobApiResponse OtaUpdateCoordinator::update_download_progress(std::string_view job_id, std::uint64_t bytes_received, std::int64_t now_ms) {
    SBK_FORWARD(update_download_progress(job_id, bytes_received, now_ms));
}
JobApiResponse OtaUpdateCoordinator::complete_download_and_verify(std::string_view job_id, std::string_view verified_sha256,
    std::uint64_t verified_bytes, bool signature_valid, std::int64_t now_ms) {
    SBK_FORWARD(complete_download_and_verify(job_id, verified_sha256, verified_bytes, signature_valid, now_ms));
}
JobApiResponse OtaUpdateCoordinator::fail_download(std::string_view job_id, std::string_view error_code, std::string_view detail,
    std::int64_t now_ms) {
    SBK_FORWARD(fail_download(job_id, error_code, detail, now_ms));
}
JobApiResponse OtaUpdateCoordinator::record_preflight(std::string_view job_id, const PreflightVerdict& verdict, std::int64_t now_ms) {
    SBK_FORWARD(record_preflight(job_id, verdict, now_ms));
}
JobApiResponse OtaUpdateCoordinator::trigger_maintenance(std::string_view job_id, std::int64_t deadline_ms, std::int64_t now_ms) {
    SBK_FORWARD(trigger_maintenance(job_id, deadline_ms, now_ms));
}
JobApiResponse OtaUpdateCoordinator::record_install_result(std::string_view job_id, bool success, std::string_view error_code,
    std::string_view detail, std::int64_t now_ms) {
    SBK_FORWARD(record_install_result(job_id, success, error_code, detail, now_ms));
}
JobApiResponse OtaUpdateCoordinator::enter_boot_trial(std::string_view job_id, std::string_view booted_slot,
    std::string_view booted_version, std::int64_t now_ms) {
    SBK_FORWARD(enter_boot_trial(job_id, booted_slot, booted_version, now_ms));
}
JobApiResponse OtaUpdateCoordinator::mark_reported(std::string_view job_id, std::int64_t now_ms) { SBK_FORWARD(mark_reported(job_id, now_ms)); }
JobApiResponse OtaUpdateCoordinator::cancel_job(std::string_view job_id, std::string_view reason, std::int64_t now_ms) {
    SBK_FORWARD(cancel_job(job_id, reason, now_ms));
}
JobApiResponse OtaUpdateCoordinator::reset_to_idle() { SBK_FORWARD(reset_to_idle()); }
#undef SBK_FORWARD

CoordinatorActionResult OtaUpdateCoordinator::reject(int status, std::string_view reason, std::string_view detail) const {
    CoordinatorActionResult out;
    out.job_response.status = status;
    out.job_response.accepted = false;
    out.job_response.reason = std::string(reason);
    out.job_response.snapshot = jobs_.current_job();
    out.job_response.slots = jobs_.current_slots();
    out.coordinator_detail = std::string(detail);
    return out;
}

std::optional<CoordinatorActionResult> OtaUpdateCoordinator::precheck(std::string_view job_id) const {
    const auto current = jobs_.current_job();
    if (current.job_id != job_id) { return reject(404, "not_found", "job_not_found"); }
    if (current.stage != JobStage::boot_trial) { return reject(409, "not_in_boot_trial", "not_in_boot_trial"); }
    if (owner_ == nullptr) { return reject(503, "confirmation_owner_unavailable", "confirmation_owner_unavailable"); }
    return std::nullopt;
}

CoordinatorActionResult OtaUpdateCoordinator::map_report(std::string_view job_id, const ConfirmationReport& report,
    const TrialHealthGateInput& gate_input, std::int64_t now_ms, bool allow_rollback_request) {
    CoordinatorActionResult out;
    out.confirmation = report;
    const auto record_rollback = [&](const TrialHealthGateInput& gate) {
        // Máy trạng thái RL02 ghi rollback bền khi health_deadline_exceeded / required_capability_missing.
        out.job_response = jobs_.evaluate_trial_health(job_id, gate, now_ms);
    };
    const auto waiting = [&](std::string_view detail) {
        out.job_response.status = 200;
        out.job_response.accepted = true;
        out.job_response.reason = std::string(detail);
        out.job_response.snapshot = jobs_.current_job();
        out.job_response.slots = jobs_.current_slots();
        out.coordinator_detail = std::string(detail);
    };
    switch (report.phase) {
    case ConfirmationPhase::confirmed:
        // B2: backend đã confirmed (không đảo được). Gate xấu/binding lệch tuyệt đối không được chuyển thành
        // rollback của job vì sẽ split-brain (backend confirmed, job rollback): fail-closed, giữ nguyên job.
        if (fatal_health(gate_input) || !gate_input.binding_matches_job) {
            out = reject(409, "backend_already_confirmed", "backend_already_confirmed_gate_conflict");
            out.confirmation = report;
            out.backend_confirmed = true;
            break;
        }
        out.job_response = jobs_.evaluate_trial_health(job_id, gate_input, now_ms);
        out.backend_confirmed = out.job_response.snapshot.stage == JobStage::confirmed;
        out.coordinator_detail = out.backend_confirmed ? "confirmed_with_receipt" : "confirmed_by_backend_gate_pending";
        break;
    case ConfirmationPhase::rolled_back: {
        auto gate = gate_input;
        gate.health_deadline_exceeded = true;
        record_rollback(gate);
        out.backend_rolled_back = true;
        out.coordinator_detail = "rollback_recorded";
        break;
    }
    case ConfirmationPhase::rollback_requested:
        // B1: yêu cầu/ACK rollback không phải receipt (AGENTS.md §6, §9). Slot dự phòng chưa boot nên job giữ
        // boot_trial; chỉ phase rolled_back (receipt thật sau khi slot dự phòng boot) mới ghi rollback.
        waiting("rollback_pending_backend_receipt");
        break;
    case ConfirmationPhase::waiting_health:
    case ConfirmationPhase::waiting_backend:
        if (fatal_health(gate_input) && allow_rollback_request && owner_ != nullptr) {
            // Không bao giờ confirmed ở đây; chỉ chuyển sang đường rollback của owner.
            return map_report(job_id, owner_->request_rollback(), gate_input, now_ms, false);
        }
        waiting(report.phase == ConfirmationPhase::waiting_health ? "waiting_health" : "waiting_backend_receipt");
        break;
    case ConfirmationPhase::not_applied:
        out = reject(409, "confirmation_not_applied", "confirmation_not_applied");
        out.confirmation = report;
        break;
    case ConfirmationPhase::needs_reconcile:
        out = reject(503, "confirmation_needs_reconcile", "confirmation_needs_reconcile");
        out.confirmation = report;
        break;
    case ConfirmationPhase::cancelled:
        out = reject(409, "confirmation_cancelled", "confirmation_cancelled");
        out.confirmation = report;
        break;
    case ConfirmationPhase::idle:
    default:
        out = reject(409, "confirmation_idle", "confirmation_idle");
        out.confirmation = report;
        break;
    }
    return out;
}

CoordinatorActionResult OtaUpdateCoordinator::reconcile_boot_trial(std::string_view job_id, const TrialHealthProof* proof,
    const TrialHealthGateInput& gate_input, std::int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto rejected = precheck(job_id)) { return std::move(*rejected); }
    if (!gate_input.binding_matches_job) {
        // B2: binding lệch job thì không nạp proof và không tick owner (owner có thể sang confirmed ở backend).
        const auto current = owner_->report();
        if (current.phase == ConfirmationPhase::confirmed) { return map_report(job_id, current, gate_input, now_ms, false); }
        auto out = reject(409, "trial_binding_mismatch", "trial_binding_mismatch");
        out.confirmation = current;
        return out;
    }
    if (proof != nullptr) { (void)owner_->observe(*proof); }
    return map_report(job_id, owner_->tick(), gate_input, now_ms, true);
}

CoordinatorActionResult OtaUpdateCoordinator::request_trial_rollback(std::string_view job_id, std::int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto rejected = precheck(job_id)) { return std::move(*rejected); }
    if (const auto current = owner_->report(); current.phase == ConfirmationPhase::confirmed) {
        // B2: backend đã confirmed thì không yêu cầu/ghi rollback.
        auto out = reject(409, "backend_already_confirmed", "backend_already_confirmed_gate_conflict");
        out.confirmation = current;
        out.backend_confirmed = true;
        return out;
    }
    // rolled_back: ghi rollback vào job; rollback_requested: chờ receipt, job giữ boot_trial; pha khác: fail-closed.
    return map_report(job_id, owner_->request_rollback(), TrialHealthGateInput{}, now_ms, false);
}

CoordinatorSnapshot OtaUpdateCoordinator::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    CoordinatorSnapshot out;
    out.current_job = jobs_.current_job();
    out.slots = jobs_.current_slots();
    if (owner_ != nullptr) {
        const auto report = owner_->report();
        out.confirmation_phase = report.phase;
        out.confirmation_reason = report.reason;
    }
    return out;
}

std::string OtaUpdateCoordinator::format_status_json() const { return jobs_.format_status_json(); }

}  // namespace sbk::edge::update
